#pragma once
#include "../disks/device.h"

#include <fcntl.h>
#include <unistd.h>

#include <string.h>

/* Read a complete passive snapshot. A busy bridge is not a removal. */
static inline int media_read(struct media_snapshot* snapshot)
{
    int fd = open("/media/.changes", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
    {
        return 0;
    }
    ssize_t n = read(fd, snapshot, sizeof(*snapshot));
    close(fd);
    if (n != sizeof(*snapshot))
    {
        return 0;
    }
    for (unsigned i = 0; i < DISK_MAX; ++i)
    {
        const char* name = snapshot->slots[i].name;
        if (name[0] && (name[27] || strncmp(name, "usb", 3) || !name[3] || name[3 + strspn(name + 3, "0123456789")]))
        {
            return 0;
        }
    }
    return 1;
}

static inline int media_arrived(const struct media_state* old, const struct media_state* now)
{
    return now->sectors && old->arrival != now->arrival;
}

static inline int media_pulled(const struct media_state* old, const struct media_state* now)
{
    return old->sectors && old->arrival != now->safe && (!now->sectors || old->arrival != now->arrival);
}

static inline int media_directory(const struct media_snapshot* snapshot, const char* path, uint64_t* arrival)
{
    if (!strncmp(path, "/media/", 7))
    {
        for (unsigned i = 0; i < DISK_MAX; ++i)
        {
            const struct media_state* item = &snapshot->slots[i];
            size_t n = strlen(item->name);
            if (n && !strncmp(path + 7, item->name, n) && (!path[7 + n] || path[7 + n] == '/'))
            {
                if (!item->mounted || (*arrival && *arrival != item->arrival))
                {
                    return 0;
                }
                *arrival = item->arrival;
                break;
            }
        }
    }
    return 1;
}
