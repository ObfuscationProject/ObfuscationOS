#ifndef OS_SEAT_DISPLAY_SIZE_H
#define OS_SEAT_DISPLAY_SIZE_H

#include "../../lib/gui/gui.h"

#include <errno.h>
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

enum display_phase
{
    display_idle,
    display_reading,
    display_trying,
    display_returning
};

struct display_trial
{
    enum display_phase phase;
    unsigned previous, retry_ms;
    uint32_t deadline;
};

enum
{
    size_missing = -1,
    size_invalid = -2,
    size_error = -3
};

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
    int error = path ? gui_read_file(path, 32, &saved, &length) : ENOENT;
    if (error)
    {
        return error == ENOENT ? size_missing : error == EFBIG ? size_invalid : size_error;
    }
    int found = size_invalid;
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
    char tmp[608];
    int n = snprintf(tmp, sizeof(tmp), "%s.new", path);
    if (n < 0 || (size_t)n >= sizeof(tmp))
    {
        return -1;
    }
    /* Only the seat lease holder writes this session directory. */
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return -1;
    }
    ssize_t written = write(fd, line, length);
    if (close(fd) || written != (ssize_t)length || rename(tmp, path))
    {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* Both seat front ends use the same record, deadline and recovery rules. */
static inline int display_begin(
    struct display_trial* trial,
    const char* path,
    const struct display_size* sizes,
    unsigned count,
    unsigned active
)
{
    if (trial->phase != display_idle || active >= count || read_size(path, sizes, count) != size_missing
        || remember_size(path, sizes[active]))
    {
        return -1;
    }
    trial->previous = active;
    trial->phase = display_trying;
    return 0;
}

static inline int display_end(struct display_trial* trial, const char* path)
{
    if (unlink(path) && errno != ENOENT)
    {
        return -1;
    }
    trial->phase = display_idle;
    trial->retry_ms = trial->deadline = 0;
    return 0;
}

static inline void display_retry(struct display_trial* trial, uint32_t now, int busy)
{
    unsigned delay = trial->retry_ms;
    trial->retry_ms = busy ? 1000 : delay < 10000 ? 10000 : delay >= 30000 ? 60000 : 2 * delay;
    trial->deadline = now + trial->retry_ms;
}

static inline void display_recover(struct display_trial* trial, int previous)
{
    if (previous == size_missing)
    {
        trial->phase = display_idle;
    }
    else if (previous < 0)
    {
        trial->phase = display_reading;
    }
    else
    {
        trial->previous = (unsigned)previous;
        trial->phase = display_returning;
    }
}

static inline int32_t display_left(const struct display_trial* trial, uint32_t now)
{
    return (int32_t)(trial->deadline - now);
}

static inline unsigned display_seconds(const struct display_trial* trial, uint32_t now)
{
    int32_t left = display_left(trial, now);
    return left > 0 ? 1u + (unsigned)(left - 1) / 1000 : 0;
}

/* Wake at the next countdown change or at the recovery deadline. */
static inline int display_wait(const struct display_trial* trial, uint32_t now)
{
    int32_t left = display_left(trial, now);
    if (left <= 0)
    {
        return 0;
    }
    return trial->phase == display_trying ? 1 + (left - 1) % 1000 : left;
}

static inline int save_size(const char* path, struct display_size size)
{
    char line[32];
    size_t length = size_line(size, line);
    return !path || gui_durable_write(path, line, length);
}
#endif
