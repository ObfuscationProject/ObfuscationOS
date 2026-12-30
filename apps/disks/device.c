#include "device.h"

#include "service.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static struct disk_row boot[DISK_MAX];
static unsigned disks;

int disk_boot(const char* text, struct disk_row* rows, unsigned* count)
{
    unsigned selected = 0;
    *count = 0;
    while (*text)
    {
        unsigned logical, system, part;
        uint64_t sectors;
        char name[28] = {0};
        int n;
        if (*count == DISK_MAX
            || sscanf(text, "%27[a-zA-Z0-9_-] %u %" SCNu64 " %u %u%n", name, &logical, &sectors, &system, &part, &n)
                   != 5
            || text[n] != '\n' || (logical != 512 && logical != 4096) || (!sectors && system)
            || sectors > UINT64_MAX / 512 || sectors % (logical / 512) || system > 1 || (!system && part)
            || part > PART_MAX)
        {
            return DISK_INVALID;
        }
        for (unsigned i = 0; i < *count; i++)
        {
            if (!strcmp(name, rows[i].name))
            {
                return DISK_INVALID;
            }
        }
        struct disk_row* r = rows + (*count)++;
        *r = (struct disk_row){
            .logical = logical,
            .bytes = sectors * 512,
            .length = sectors * 512,
            .part = part,
            .flags = DISK_SNAPSHOT | (system ? DISK_SYSTEM : 0),
            .free_bytes = DISK_UNKNOWN,
            .errors = DISK_UNKNOWN
        };
        strcpy(r->name, name);
        selected += system;
        text += n + 1;
    }
    return !*count || selected == 1 ? DISK_OK : DISK_INVALID;
}

static int trusted(const char* path, int mode)
{
    int fd = open(path, mode | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid || (st.st_mode & 0022)))
    {
        close(fd);
        errno = EACCES;
        return -1;
    }
    return fd;
}

static int load(const char* path, void* bytes, size_t max)
{
    int fd = trusted(path, O_RDONLY);
    if (fd < 0)
    {
        return -1;
    }
    size_t total = 0;
    while (total < max)
    {
        ssize_t n = read(fd, (char*)bytes + total, max - total);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0)
        {
            close(fd);
            return -1;
        }
        if (!n)
        {
            break;
        }
        total += n;
    }
    close(fd);
    return (int)total;
}

static int facts(unsigned index, int live, struct media_info* info)
{
    char path[32];
    strcpy(path, live ? "/media/.info00" : "/run/disk-info00");
    media_path(path, index);
    if (load(path, info, sizeof(*info)) != sizeof(*info))
    {
        return DISK_CHANGED;
    }
    /* A live reader can hold another card than at boot, or none. */
    if ((live ? !info->sectors || info->sectors > UINT64_MAX / 512 : info->sectors != boot[index].bytes / 512)
        || info->logical != boot[index].logical || info->count > PART_MAX
        || memcmp(info->name, boot[index].name, sizeof(info->name)) || info->model[sizeof(info->model) - 1])
    {
        return DISK_CHANGED;
    }
    return DISK_OK;
}

static void space(struct disk_row* r)
{
    struct statvfs fs;
    r->free_bytes = DISK_UNKNOWN;
    if (!statvfs(r->mount, &fs) && fs.f_frsize && fs.f_bavail <= r->length / fs.f_frsize)
    {
        r->free_bytes = (uint64_t)fs.f_bavail * fs.f_frsize;
    }
}

static int scan(void* context, unsigned index, struct disk* d)
{
    d->count = 0;
    if (index >= disks)
    {
        return DISK_OK;
    }
    struct disk_row* root = d->rows;
    *root = boot[index];
    unsigned selected = root->part;
    root->part = 0;
    d->count = 1;
    char marker[] = "/run/removable00";
    media_path(marker, index);
    int fd = trusted(marker, O_RDONLY);
    int live = fd >= 0 && !(root->flags & DISK_SYSTEM);
    if (fd >= 0)
    {
        close(fd);
    }
    struct media_info info;
    if (facts(index, live, &info))
    {
        if (live || !root->bytes)
        {
            d->count = 0;
        }
        else if (root->flags & DISK_SYSTEM)
        {
            struct disk_row* r = root;
            if (selected)
            {
                r = &d->rows[d->count++];
                *r = *root;
                r->part = selected;
                r->length = DISK_UNKNOWN;
            }
            strcpy(r->mount, "/");
            space(r);
        }
        return DISK_OK;
    }
    if (!info.sectors)
    {
        d->count = 0;
        return DISK_OK;
    }
    root->bytes = root->length = info.sectors * 512;
    root->flags |= info.flags;
    root->errors = info.errors;
    strcpy(root->model, info.model);
    if (live)
    {
        if (!info.generation || !(info.flags & DISK_REMOVABLE) || (info.flags & (DISK_SYSTEM | DISK_SNAPSHOT)))
        {
            return DISK_PROTECTED;
        }
        root->flags = info.flags;
        root->review = info.generation;
        if (!info.owner)
        {
            char raw[] = "/media/.raw00";
            media_path(raw, index);
            fd = trusted(raw, O_RDONLY);
            if (fd < 0)
            {
                return disk_error(errno);
            }
            int error = disk_probe(fd, d);
            close(fd);
            if (error == DISK_IO || error == DISK_CHANGED)
            {
                d->count = 0;
                return DISK_OK;
            }
            return error;
        }
    }
    for (unsigned i = 0; i < info.count; i++)
    {
        if (info.start[i] > info.sectors || !info.length[i] || info.length[i] > info.sectors - info.start[i]
            || info.number[i] > PART_MAX || info.fs[i] > FS_ISO)
        {
            return DISK_INVALID;
        }
        struct disk_row* r = info.number[i] ? &d->rows[d->count++] : root;
        *r = *root;
        r->part = info.number[i];
        r->fs = info.fs[i];
        r->start = info.start[i] * 512;
        r->length = info.length[i] * 512;
        r->free_bytes = info.available[i];
        if (info.readonly[i])
        {
            r->flags |= DISK_READONLY;
        }
        if (live && info.mounted == r->part)
        {
            snprintf(r->mount, sizeof(r->mount), "/media/%s", boot[index].name);
            space(r);
        }
        else if ((r->flags & DISK_SYSTEM) && selected == r->part && r->fs)
        {
            strcpy(r->mount, r->fs == FS_EXT4 ? "/" : "/media");
            space(r);
        }
    }
    return DISK_OK;
}

static int locate(const struct disk_row* row, struct media_info* info, int* slot)
{
    for (unsigned i = 0; i < disks; i++)
    {
        if (strcmp(row->name, boot[i].name))
        {
            continue;
        }
        if (boot[i].flags & DISK_SYSTEM)
        {
            return DISK_PROTECTED;
        }
        if (facts(i, 1, info) || info->generation != row->review || !(info->flags & DISK_REMOVABLE)
            || (info->flags & (DISK_SYSTEM | DISK_SNAPSHOT)))
        {
            return DISK_CHANGED;
        }
        *slot = (int)i;
        return DISK_OK;
    }
    return DISK_CHANGED;
}

static int claim(void* context, const struct disk_row* row, int* fd)
{
    struct media_info info;
    int index;
    int error = locate(row, &info, &index);
    if (error)
    {
        return error;
    }
    if (info.owner || info.flags & DISK_IN_USE)
    {
        return DISK_BUSY;
    }
    if (info.flags & DISK_READONLY)
    {
        return DISK_RO;
    }
    char raw[] = "/media/.raw00";
    media_path(raw, index);
    *fd = trusted(raw, O_RDWR);
    if (*fd < 0)
    {
        return disk_error(errno);
    }
    /* The open file keeps out a new card, but one can have come just before. */
    if (locate(row, &info, &index))
    {
        close(*fd);
        *fd = -1;
        return DISK_CHANGED;
    }
    return DISK_OK;
}

static int control(void* context, const struct disk_row* row, unsigned action, unsigned uid)
{
    struct media_info info;
    int index;
    int error = locate(row, &info, &index);
    if (error)
    {
        return error;
    }
    if (info.owner && info.owner != uid)
    {
        return DISK_DENIED;
    }
    char path[] = "/media/.info00";
    media_path(path, index);
    int fd = trusted(path, O_WRONLY);
    if (fd < 0)
    {
        return disk_error(errno);
    }
    const struct media_command cmd = {info.generation, row->start, row->length, action, row->part, uid, row->fs};
    ssize_t n = write(fd, &cmd, sizeof(cmd));
    error = n < 0 ? disk_error(errno) : n == sizeof(cmd) ? DISK_OK : DISK_IO;
    if (n < 0 && (errno == ENXIO || errno == ENODEV) && action == DISK_UNMOUNT)
    {
        error = DISK_LOST;
    }
    close(fd);
    return error;
}

int disk_devices(struct disk_service* s)
{
    char text[2049];
    int n = load("/run/disks", text, sizeof(text));
    if (n < 0 && errno == ENOENT)
    {
        n = 0;
    }
    if (n < 0 || n > 2048 || memchr(text, 0, n))
    {
        return DISK_IO;
    }
    text[n] = 0;
    s->scan = scan;
    s->claim = claim;
    s->control = control;
    return disk_boot(text, boot, &disks);
}
