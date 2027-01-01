#define _GNU_SOURCE
#include "../../../lib/gui/encoding.h"
#include "../../../lib/image/image.h"
#include "../../../lib/media/media.h"
#include "files.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Only a failed UTF-8 probe needs a second pass. Stay on the same
 * regular file and apply the control-character check after conversion. */
static int encoded_text(int fd, off_t size)
{
    if (size <= 0 || size > (10 << 20))
    {
        return size > 0 ? EFBIG : ENOTSUP;
    }
    char* raw = malloc(size);
    if (!raw)
    {
        return ENOMEM;
    }
    size_t used = 0;
    while (used < (size_t)size)
    {
        ssize_t n = pread(fd, raw + used, size - used, used);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            int error = n ? errno : ENOTSUP;
            free(raw);
            return error;
        }
        used += n;
    }
    enum gui_encoding encoding = GUI_UTF8;
    int error = gui_decode_document(&raw, &used, 10u << 20, &encoding, 0);
    for (size_t i = 0; !error && i < used; ++i)
    {
        unsigned char c = raw[i];
        if ((c < 32 && c != '\t' && c != '\r' && c != '\n' && c != '\f') || c == 127)
        {
            error = ENOTSUP;
        }
    }
    free(raw);
    return error == EILSEQ ? ENOTSUP : error;
}

/* Check the complete UTF-8 document, including a sequence split by a read. */
int files_probe(const char* path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0)
    {
        return errno;
    }
    struct stat st = {0};
    int result = fstat(fd, &st) ? errno : !S_ISREG(st.st_mode) ? ENOTSUP : 0;
    gui_utf8 state;
    gui_utf8_reset(&state);
    unsigned char bytes[4096];
    size_t used = 0, total = 0;
    while (!result)
    {
        ssize_t n = read(fd, bytes + used, sizeof(bytes) - used);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0)
        {
            result = errno;
            break;
        }
        used += n;
        if (!total && used < 1024 && n)
        {
            continue;
        }
        if (!total && arc_probe(bytes, used))
        {
            result = FILES_ARCHIVE;
            break;
        }
        if (!total && image_probe(bytes, used))
        {
            result = FILES_PICTURE;
            break;
        }
        if (!total && media_probe(fd))
        {
            result = FILES_MUSIC;
            break;
        }
        total += used;
        if (total > (10u << 20))
        {
            result = EFBIG;
            break;
        }
        for (size_t i = 0; i < used; i++)
        {
            unsigned char b = bytes[i];
            uint32_t out[2];
            if ((state.need && (b < state.lower || b > state.upper))
                || (!state.need && b >= 128 && (b < 194 || b > 244))
                || (b < 32 && b != '\t' && b != '\r' && b != '\n' && b != '\f') || b == 127)
            {
                result = ENOTSUP;
                break;
            }
            gui_utf8_feed(&state, b, out);
        }
        if (!n)
        {
            if (state.need)
            {
                result = ENOTSUP;
            }
            break;
        }
        used = 0;
    }
    if (result == ENOTSUP && S_ISREG(st.st_mode))
    {
        result = encoded_text(fd, st.st_size);
    }
    close(fd);
    return result;
}

static int progress(void* data, uint64_t done, uint64_t total)
{
    files_request* r = data;
    unsigned percent = total ? done / (total / 100 + 1) : 0;
    if (total && total <= UINT64_MAX / 100)
    {
        percent = done * 100 / total;
    }
    if (r->batch.count && r->operation != FILES_PACK)
    {
        percent = (r->next * 100 + percent) / r->batch.count;
    }
    atomic_store(&r->percent, percent);
    return atomic_load(&r->cancel);
}

static int pack(files_request* r, file_task* task)
{
    file_path* paths = calloc(r->batch.count, sizeof(*paths));
    if (!paths)
    {
        return ENOMEM;
    }
    for (size_t i = 0; i < r->batch.count; i++)
    {
        paths[i] = r->batch.steps[i].source;
    }
    int error = files_pack(task, paths, r->batch.count, r->to, r->format);
    free(paths);
    return error;
}

/* Names of a folder come and go below its real path. Leave a path that cannot be resolved. */
int files_resolve(char* path)
{
    char* real = *path == '/' ? realpath(path, NULL) : NULL;
    int change = real && strcmp(real, path) && strlen(real) < FILES_PATH_MAX;
    if (change)
    {
        strcpy(path, real);
    }
    free(real);
    return change;
}

void files_execute(files_request* r)
{
    file_task task = {.progress = progress, .user = r};
    files_step* steps = r->batch.steps;
    switch (r->operation)
    {
        case FILES_OPEN:
            r->error = files_unpack(&task, &steps->source, NULL, &r->preview);
            return;
        case FILES_PACK:
            r->error = pack(r, &task);
            return;
        case FILES_EXTRACT:
            r->error = files_unpack(&task, &steps->source, r->to, NULL);
            return;
        case FILES_INFO:
            r->error = files_properties(&task, &steps->source);
            r->info = task.info;
            r->bytes = task.size;
            return;
        case FILES_EMPTY:
            r->error = files_empty(&task);
            r->left = task.size;
            snprintf(r->name, sizeof(r->name), "%.*s", FILES_NAME_MAX - 1, task.result.path);
            return;
        default:
            break;
    }
    int missed = 0;
    r->error = 0;
    for (; r->next < r->batch.count; r->next++)
    {
        if (atomic_load(&r->cancel))
        {
            r->error = ECANCELED;
            return;
        }
        files_step* step = steps + r->next;
        struct stat st;
        task.replace = r->choice == FILES_REPLACE;
        task.keep = r->choice == FILES_KEEP;
        int error = r->operation == FILES_REMOVE  ? files_trash(&task, &step->source)
                    : r->operation == FILES_PURGE ? files_purge(&task, &step->source)
                    : r->operation == FILES_RESTORE
                        ? files_restore(&task, &step->source)
                        : files_transfer(&task, &step->source, step->target, r->operation != FILES_COPY);
        if (error == ECANCELED)
        {
            r->error = error;
            return;
        }
        if (error && r->undo)
        {
            /* One step must not hold up the others. Drop what no later attempt can undo. */
            if (error == ENOENT || error == ESTALE || error == EOPNOTSUPP)
            {
                missed = missed ? missed : error;
            }
            else
            {
                steps[r->kept++] = *step;
                r->error = r->error ? r->error : error;
            }
        }
        else if (
            error == ENOENT && r->pasting && r->operation == FILES_MOVE && !files_on_media(step->source.path)
            && lstat(step->source.path, &st) && errno == ENOENT
        )
        {
            r->gone++;
        }
        else if (error && !(error == EEXIST && r->choice == FILES_SKIP))
        {
            r->error = error;
            return;
        }
        else if (!error)
        {
            if ((r->operation == FILES_COPY || r->operation == FILES_MOVE) && r->batch.count == 1)
            {
                const char* name = strrchr(task.result.path, '/');
                if (name && strlen(name + 1) < sizeof(r->name))
                {
                    strcpy(r->name, name + 1);
                }
            }
            /* Compact successful inverses over the consumed part of the batch. */
            if (!r->undo)
            {
                files_step* inverse = steps + r->completed;
                strcpy(inverse->target, step->source.path);
                inverse->source = task.result;
            }
            r->completed++;
        }
        if (!r->all)
        {
            r->choice = FILES_ASK;
        }
    }
    if (!r->error && !r->completed)
    {
        r->error = missed ? missed : r->gone == r->batch.count ? ENOENT : 0;
    }
}

static void add_place(files_places* places, const char* path)
{
    struct stat st;
    if (places->count >= FILES_PLACES || strlen(path) >= FILES_PATH_MAX || stat(path, &st) || !S_ISDIR(st.st_mode))
    {
        return;
    }
    for (int i = 0; i < places->count; i++)
    {
        if (!strcmp(path, places->paths[i]))
        {
            return;
        }
    }
    strcpy(places->paths[places->count++], path);
}

void files_get_places(files_places* places)
{
    const char* home = getenv("HOME");
    if (!home || *home != '/' || strlen(home) >= FILES_PATH_MAX)
    {
        home = geteuid() ? "/" : "/root";
    }
    strcpy(places->paths[0], home);
    files_resolve(places->paths[0]);
    strcpy(places->paths[1], FILES_TRASH);
    strcpy(places->paths[2], "/");
    places->count = 3;
    static const char* const names[] = {"Desktop", "Documents", "Downloads", "Pictures", "Music", "Videos"};
    char path[FILES_PATH_MAX];
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
    {
        if (!files_join(path, sizeof(path), home, names[i]))
        {
            add_place(places, path);
        }
    }
    add_place(places, "/mnt");
    add_place(places, "/media");
    FILE* mounts = fopen("/proc/mounts", "r");
    if (!mounts)
    {
        return;
    }
    char line[2048], type[64];
    while (fgets(line, sizeof(line), mounts))
    {
        if (sscanf(line, "%*s %1023s %63s", path, type) == 2 && *path == '/'
            && (!strcmp(type, "ext4") || !strcmp(type, "ext2") || !strcmp(type, "vfat") || !strcmp(type, "exfat")
                || !strcmp(type, "ntfs") || !strcmp(type, "simplefs") || !strcmp(type, "iso9660")))
        {
            add_place(places, path);
        }
    }
    fclose(mounts);
}

void files_thumbnail(void* data)
{
    files_thumb* thumb = data;
    char* bytes = NULL;
    size_t size = 0;
    if (gui_read_regular(thumb->path, IMAGE_FILE_LIMIT, &bytes, &size))
    {
        return;
    }
    image im;
    if (image_probe(bytes, size) && !image_decode(&im, bytes, size))
    {
        unsigned scale = im.cols > im.rows ? im.cols : im.rows;
        thumb->width = 1 + (im.cols * FILES_SIDE - 1) / scale;
        thumb->height = 1 + (im.rows * FILES_SIDE - 1) / scale;
        for (unsigned y = 0; y < thumb->height; y++)
        {
            for (unsigned x = 0; x < thumb->width; x++)
            {
                thumb->pixels[y * FILES_SIDE + x] =
                    im.pixels[(y * im.rows / thumb->height) * im.cols + x * im.cols / thumb->width];
            }
        }
        image_free(&im);
    }
    free(bytes);
}
