/* Read only the active generation. Image decoding belongs to the desktop user. */
#include "../../../lib/image/image.h"
#include "desktop.h"

#include <sys/stat.h>
#include <unistd.h>

#include <dirent.h>
#include <netproto/netproto.h>
#include <okpkg/okpkg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int current(const char* root, const char* owner, char version[24])
{
    char path[512];
    if (snprintf(path, sizeof(path), "%s/var/pkg/store/%s/cur", root, owner) >= (int)sizeof(path))
    {
        return 0;
    }
    ssize_t n = readlink(path, version, 24);
    if (n <= 0 || n >= 24)
    {
        return 0;
    }
    version[n] = 0;
    return !okpkg_check_version(version);
}

static int active_export(const char* root, const dk_entry* entry)
{
    char path[512], target[256], link[256];
    if (snprintf(path, sizeof(path), "%s/usr/pkg/bin/%s", root, entry->command) >= (int)sizeof(path))
    {
        return 0;
    }
    int length =
        snprintf(target, sizeof(target), "../../../var/pkg/store/%s/cur/files/bin/%s", entry->owner, entry->command);
    struct stat st;
    return length > 0 && length < (int)sizeof(target) && readlink(path, link, sizeof(link)) == length
           && !memcmp(link, target, (size_t)length) && !stat(path, &st) && S_ISREG(st.st_mode) && (st.st_mode & 1)
           && st.st_dev == entry->device && st.st_ino == entry->inode;
}

int dk_entry_active(const char* root, const dk_entry* entry)
{
    if (!*entry->owner)
    {
        return 1;
    }
    char version[24], path[512];
    struct stat st;
    return current(root, entry->owner, version) && !strcmp(version, entry->version)
           && snprintf(path, sizeof(path), "%s/var/pkg/store/%s/%s/info", root, entry->owner, version)
                  < (int)sizeof(path)
           && !lstat(path, &st) && S_ISREG(st.st_mode) && st.st_dev == entry->info_device
           && st.st_ino == entry->info_inode && active_export(root, entry);
}

/* Only the links declared by the manifest may lead to the program. */
static int regular_file(const char* base, const struct okpkg_entry* file, char path[512], struct stat* st)
{
    if (file->kind != OKPKG_FILE || snprintf(path, 512, "%s/files/%s", base, file->path) >= 512)
    {
        return 0;
    }
    for (char* slash = path + strlen(base) + 1; (slash = strchr(slash, '/')); ++slash)
    {
        *slash = 0;
        if (lstat(path, st) || !S_ISDIR(st->st_mode))
        {
            return 0;
        }
        *slash = '/';
    }
    return !lstat(path, st) && S_ISREG(st->st_mode);
}

static char* checked_file(const char* base, const struct okpkg_entry* file, size_t limit)
{
    char path[512], *data = NULL;
    size_t size;
    struct stat st;
    if (!file->size || file->size > limit || !regular_file(base, file, path, &st)
        || gui_read_file(path, limit, &data, &size))
    {
        return NULL;
    }
    struct np_sha256 hash;
    uint8_t digest[32];
    np_sha256_init(&hash);
    np_sha256_update(&hash, (const uint8_t*)data, size);
    np_sha256_final(&hash, digest);
    if (size != file->size || memcmp(digest, file->sha256, sizeof(digest)))
    {
        free(data);
        return NULL;
    }
    return data;
}

static int contains(const dk_entry* entries, int count, const char* id)
{
    for (int i = 0; i < count; ++i)
    {
        if (!strcmp(entries[i].id, id))
        {
            return 1;
        }
    }
    return 0;
}

static int already_loaded(const dk_entry* entries, int count, const char* file)
{
    for (int i = 0; i < count; ++i)
    {
        size_t n = strlen(entries[i].id);
        if (!strncmp(file, entries[i].id, n) && !strcmp(file + n, ".desktop"))
        {
            return 1;
        }
    }
    return 0;
}

/* A transient failure must not hide a sibling on the next refresh. */
static int read_entry(
    const char* root,
    const char* base,
    const struct stat* info,
    const struct okpkg_manifest* m,
    const struct okpkg_entry* file,
    dk_entry* entries,
    int count
)
{
    char* text = checked_file(base, file, OKPKG_LAUNCHER_MAX);
    if (!text)
    {
        return -1;
    }
    struct okpkg_launcher app;
    int bad = okpkg_parse_launcher(m, file, (const uint8_t*)text, &app);
    free(text);
    if (bad)
    {
        return 0;
    }
    if (contains(entries, count, app.id))
    {
        return -1;
    }
    dk_entry* e = &entries[count];
    memset(e, 0, sizeof(*e));
    strcpy(e->owner, m->name);
    strcpy(e->version, m->version);
    strcpy(e->command, app.command);
    strcpy(e->id, app.id);
    strcpy(e->exec, app.exec);
    strcpy(e->en, app.en);
    strcpy(e->zh, app.zh);
    strcpy(e->app_id, app.app_id);
    e->order = app.order;
    e->info_device = info->st_dev;
    e->info_inode = info->st_ino;
    char path[512];
    struct stat program;
    if (!regular_file(base, app.program, path, &program))
    {
        return -1;
    }
    e->device = program.st_dev;
    e->inode = program.st_ino;
    if (!dk_entry_active(root, e))
    {
        return -1;
    }
    if (!app.picture)
    {
        if (strlen(app.icon) >= sizeof(e->icon) || gui_icon_find(app.icon) < 0)
        {
            return -1;
        }
        strcpy(e->icon, app.icon);
        return 1;
    }
    char* data = checked_file(base, app.picture, OKPKG_ICON_MAX);
    image icon;
    bad = !data || image_icon(&icon, data, (size_t)app.picture->size, OKPKG_ICON_SIDE);
    free(data);
    if (bad)
    {
        return -1;
    }
    e->pixels = icon.pixels;
    e->width = icon.cols;
    e->height = icon.rows;
    strcpy(e->icon, "app");
    return 1;
}

int dk_store_load(
    const char* root,
    dk_entry* entries,
    int count,
    int capacity,
    const dk_entry* previous,
    int previous_count
)
{
    char store[512];
    if (snprintf(store, sizeof(store), "%s/var/pkg/store", root) >= (int)sizeof(store))
    {
        return count;
    }
    DIR* dir = opendir(store);
    if (!dir)
    {
        return count;
    }
    struct okpkg_manifest* m = NULL;
    struct dirent* item;
    while (count < capacity && (item = readdir(dir)))
    {
        char version[24], base[512], path[512], *text;
        size_t size;
        struct stat st;
        const char* owner = item->d_name;
        if (okpkg_check_name(owner) || snprintf(path, sizeof(path), "%s/%s", store, owner) >= (int)sizeof(path)
            || lstat(path, &st) || !S_ISDIR(st.st_mode) || !current(root, owner, version)
            || snprintf(base, sizeof(base), "%s/%s", path, version) >= (int)sizeof(base) || lstat(base, &st)
            || !S_ISDIR(st.st_mode)
            || snprintf(path, sizeof(path), "%s/files/share/applications", base) >= (int)sizeof(path)
            || lstat(path, &st) || !S_ISDIR(st.st_mode)
            || snprintf(path, sizeof(path), "%s/info", base) >= (int)sizeof(path) || lstat(path, &st)
            || !S_ISREG(st.st_mode))
        {
            continue;
        }

        int start = count, complete = 1;
        for (int i = 0; i < previous_count; ++i)
        {
            const dk_entry* e = &previous[i];
            if (e->info_device != st.st_dev || e->info_inode != st.st_ino || strcmp(e->owner, owner)
                || strcmp(e->version, version))
            {
                continue;
            }
            if (count == capacity || !active_export(root, e) || contains(entries, count, e->id))
            {
                complete = 0;
                continue;
            }
            entries[count++] = *e;
            complete &= e->complete;
        }
        if (count > start && complete)
        {
            continue;
        }
        /* Retry missing siblings without decoding the pictures we kept. */
        int kept = count - start;
        for (int i = start; i < count; ++i)
        {
            entries[i].complete = 0;
        }
        if (count == capacity)
        {
            break;
        }
        if (!m)
        {
            m = malloc(sizeof(*m));
        }
        if (!m || gui_read_file(path, OKPKG_MANIFEST_MAX, &text, &size))
        {
            continue;
        }
        int bad = okpkg_parse_manifest(text, size, m, NULL, 0);
        free(text);
        if (bad || m->layout != OKPKG_LAYOUT_STORE || strcmp(m->name, owner) || strcmp(m->version, version))
        {
            continue;
        }
        complete = 1;
        for (size_t i = 0; i < m->count && count < capacity; ++i)
        {
            const char* file = okpkg_launcher_file(m->entries[i].path);
            if (file && !already_loaded(entries + start, kept, file))
            {
                int result = read_entry(root, base, &st, m, &m->entries[i], entries, count);
                complete &= result >= 0;
                count += result > 0;
            }
        }
        if (complete && count < capacity)
        {
            for (int i = start; i < count; ++i)
            {
                entries[i].complete = 1;
            }
        }
    }
    free(m);
    closedir(dir);
    qsort(entries, (size_t)count, sizeof(*entries), dk_entry_order);
    return count;
}
