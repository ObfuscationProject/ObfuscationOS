#ifndef OS_SEAT_DISPLAY_SIZE_H
#define OS_SEAT_DISPLAY_SIZE_H

#include "../../lib/gui/gui.h"

#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    display_trial_ms = 15000,
    display_unmapped = -2 /* SET_MODE succeeded but the new buffer did not. */
};

/* Retrying after a visible round trip would flash the screen. */
static inline unsigned display_restore_delay(unsigned previous, int result, int busy)
{
    if (!result || result == display_unmapped)
    {
        return 0;
    }
    if (busy)
    {
        return 1000;
    }
    return previous < 10000 ? 10000 : previous >= 30000 ? 60000 : 2 * previous;
}

struct display_size
{
    uint32_t width, height;
};

static inline size_t size_line(struct display_size size, char line[32])
{
    return (size_t)snprintf(line, 32, "%ux%u\n", size.width, size.height);
}

static inline int read_size(const char* path, const struct display_size* sizes, unsigned count)
{
    char* saved;
    size_t length;
    if (!path || gui_read_file(path, 32, &saved, &length))
    {
        return -1;
    }
    int found = -1;
    for (unsigned i = 0; i < count; ++i)
    {
        char line[32];
        if (size_line(sizes[i], line) == length && !memcmp(saved, line, length))
        {
            found = (int)i;
            break;
        }
    }
    free(saved);
    return found;
}

/* The trial lasts only until reboot. Close the record before SET_MODE. */
static inline int remember_size(const char* path, struct display_size size)
{
    char line[32];
    size_t length = size_line(size, line);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return -1;
    }
    ssize_t written = write(fd, line, length);
    if (close(fd) || written != (ssize_t)length)
    {
        unlink(path);
        return -1;
    }
    return 0;
}

/* A refused choice must not lose an earlier failed rollback. */
static inline void cancel_size_request(const char* path, const struct display_size* sizes, int pending)
{
    if (pending >= 0)
    {
        remember_size(path, sizes[pending]);
    }
    else
    {
        unlink(path);
    }
}

static inline int save_size(const char* path, struct display_size size)
{
    char line[32];
    size_t length = size_line(size, line);
    return !path || gui_durable_write(path, line, length);
}
#endif
