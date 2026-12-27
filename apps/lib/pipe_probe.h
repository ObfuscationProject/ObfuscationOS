#ifndef OK_PIPE_PROBE_H
#define OK_PIPE_PROBE_H

#include <errno.h>
#include <unistd.h>

/* PIPE_BUF bounds atomic writes. The backing ring can span several pages. */
static inline size_t probe_fill_pipe(int fd, const char* bytes)
{
    size_t used = 0;
    while (used <= 65536)
    {
        ssize_t n = write(fd, bytes, 4096);
        if (n == -1 && errno == EAGAIN)
        {
            return used;
        }
        if (n != 4096)
        {
            break;
        }
        used += (size_t)n;
    }
    return 0;
}

static inline int probe_drain_pipe(int fd, char* bytes, size_t used)
{
    while (used)
    {
        if (read(fd, bytes, 4096) != 4096 || bytes[0] != 'p' || bytes[4095] != 'p')
        {
            return -1;
        }
        used -= 4096;
    }
    return 0;
}

#endif
