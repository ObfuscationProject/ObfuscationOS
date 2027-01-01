#define _XOPEN_SOURCE 700
#include "music.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void music_clear(queue* q)
{
    for (int i = 0; i < q->count; i++)
    {
        free(q->tracks[i].cover);
    }
    memset(q, 0, sizeof *q);
    q->volume = 80;
}

void music_move(queue* q, int from, int to)
{
    if (from < 0 || to < 0 || from >= q->count || to >= q->count || from == to)
    {
        return;
    }
    track tmp = q->tracks[from];
    int step = to > from ? 1 : -1;
    for (int i = from; i != to; i += step)
    {
        q->tracks[i] = q->tracks[i + step];
    }
    q->tracks[to] = tmp;
    if (q->current == from)
    {
        q->current = to;
    }
    else if ((q->current - from) * step > 0 && (q->current - to) * step <= 0)
    {
        q->current -= step;
    }
}

void music_shuffle(queue* q, unsigned seed)
{
    music_move(q, q->current, 0);
    for (int i = q->count - 1; i > 1; i--)
    {
        seed = 1664525u * seed + 1013904223u;
        unsigned j = 1 + (seed >> 8) % i;
        track t = q->tracks[i];
        q->tracks[i] = q->tracks[j];
        q->tracks[j] = t;
    }
}

static void thumbnail(track* t, const image* cover)
{
    if (!cover->pixels)
    {
        return;
    }
    t->cover = malloc(ART * ART * sizeof *t->cover);
    if (!t->cover)
    {
        return;
    }
    for (unsigned y = 0; y < ART; y++)
    {
        for (unsigned x = 0; x < ART; x++)
        {
            unsigned sx = (2 * x + 1) * cover->cols / (ART * 2), sy = (2 * y + 1) * cover->rows / (ART * 2);
            uint32_t pixel = cover->pixels[sy * cover->cols + sx];
            unsigned alpha = 255 - (pixel >> 24);
            for (unsigned k = 0; k < 24; k += 8)
            {
                pixel += (((OK_THEME_INK >> k) & 255) * alpha / 255) << k;
            }
            t->cover[y * ART + x] = pixel & (UINT32_MAX >> 8);
        }
    }
}

static int add(queue* q, const char* path)
{
    if (q->count >= MUSIC_LIMIT || strlen(path) >= MUSIC_PATH || strpbrk(path, "\r\n"))
    {
        return 0;
    }
    media* m = media_open(path);
    if (!m)
    {
        return 0;
    }
    const media_info* info = media_get(m);
    track* t = &q->tracks[q->count++];
    strcpy(t->path, path);
    const char* base = strrchr(path, '/');
    media_title(t->title, info->title[0] ? info->title : base ? base + 1 : path);
    if (!*t->title)
    {
        strcpy(t->title, "?");
    }
    strcpy(t->artist, info->artist);
    strcpy(t->album, info->album);
    t->length = info->frames * 1000 / info->rate;
    thumbnail(t, &info->cover);
    media_close(m);
    return 1;
}

static int compare(const void* a, const void* b)
{
    return strcmp(((const track*)a)->path, ((const track*)b)->path);
}

static void restore(queue* q, const char* path)
{
    char* data = NULL;
    size_t n;
    if (gui_read_regular(path, MUSIC_LIMIT * MUSIC_PATH + 128, &data, &n))
    {
        return;
    }
    char* end = data + n;
    unsigned current, volume, repeat;
    unsigned long long pos;
    if (!memchr(data, 0, n) && sscanf(data, "Music1 %3u %16llu %3u %1u", &current, &pos, &volume, &repeat) == 4
        && current < MUSIC_LIMIT && volume <= 100 && repeat <= 1)
    {
        q->volume = volume;
        q->repeat = repeat;
        char* line = memchr(data, '\n', n);
        for (unsigned i = 0; line && i < MUSIC_LIMIT; i++)
        {
            char* name = line + 1;
            line = memchr(name, '\n', end - name);
            if (!line)
            {
                break;
            }
            *line = 0;
            if (*name == '/' && add(q, name) && i == current)
            {
                q->current = q->count - 1;
                q->position = pos < q->tracks[q->current].length ? pos : 0;
            }
        }
    }
    free(data);
}

/* ~/.config and ~/.config/okgui, which a new account lacks. */
static int make_directories(const char* path)
{
    char directory[MUSIC_PATH];
    snprintf(directory, sizeof directory, "%s", path);
    char* cut = strrchr(directory, '/');
    if (!cut || cut == directory)
    {
        return 0;
    }
    *cut = 0;
    char* parent = strrchr(directory, '/');
    if (parent && parent != directory)
    {
        *parent = 0;
        if (mkdir(directory, 0700) && errno != EEXIST)
        {
            return errno;
        }
        *parent = '/';
    }
    return mkdir(directory, 0700) && errno != EEXIST ? errno : 0;
}

int music_save(const queue* q, const char* path)
{
    if (!*path)
    {
        return 0;
    }
    char* data = malloc(MUSIC_LIMIT * MUSIC_PATH + 128);
    if (!data)
    {
        return ENOMEM;
    }
    size_t n =
        sprintf(data, "Music1 %d %llu %d %d\n", q->current, (unsigned long long)q->position, q->volume, q->repeat);
    for (int i = 0; i < q->count; i++)
    {
        size_t len = strlen(q->tracks[i].path);
        memcpy(data + n, q->tracks[i].path, len);
        n += len;
        data[n++] = '\n';
    }
    int made = make_directories(path);
    if (made)
    {
        free(data);
        return made;
    }
    gui_document* doc = NULL;
    int error = gui_document_open_private(&doc, path, 0, NULL, NULL);
    if (!error || error == ENOENT)
    {
        error = gui_document_save(doc, path, data, n);
    }
    gui_document_close(doc);
    free(data);
    return error;
}

void music_import(void* data)
{
    music_import_job* job = data;
    queue* q = &job->items;
    music_clear(q);
    job->full = 0;
    if (job->restore)
    {
        restore(q, job->path);
        return;
    }
    char path[MUSIC_PATH];
    char* absolute = realpath(job->path, NULL);
    if (!absolute)
    {
        return;
    }
    if (strlen(absolute) >= sizeof path)
    {
        free(absolute);
        return;
    }
    strcpy(path, absolute);
    free(absolute);
    struct stat st;
    if (stat(path, &st))
    {
        return;
    }
    if (S_ISREG(st.st_mode))
    {
        add(q, path);
        return;
    }
    if (!S_ISDIR(st.st_mode))
    {
        return;
    }
    DIR* dir = opendir(path);
    if (!dir)
    {
        return;
    }
    struct dirent* e;
    unsigned scanned = 0;
    while ((e = readdir(dir)))
    {
        if (++scanned > 8192 || q->count == MUSIC_LIMIT)
        {
            job->full = 1;
            break;
        }
        if (fstatat(dirfd(dir), e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
        {
            continue;
        }
        char full[MUSIC_PATH];
        if (snprintf(full, sizeof full, "%s/%s", path, e->d_name) < MUSIC_PATH)
        {
            add(q, full);
        }
    }
    closedir(dir);
    qsort(q->tracks, q->count, sizeof(track), compare);
}
