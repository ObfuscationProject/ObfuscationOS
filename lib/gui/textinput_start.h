/* Manager and engine use a private, nonblocking stream until the listener is ready. */
#ifndef OK_GUI_TEXTINPUT_START_H
#define OK_GUI_TEXTINPUT_START_H
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <stdint.h>
#include <stdio.h>

#ifndef TI_START_MS
#define TI_START_MS 10000
#endif

static inline int ti_lock(const char* dir, const char* name)
{
    char path[560];
    if (!dir || dir[0] != '/' || snprintf(path, sizeof(path), "%s/%s", dir, name) >= (int)sizeof(path))
    {
        errno = EINVAL;
        return -1;
    }
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB))
    {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

static inline int64_t ti_start_time(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
    {
        return -1;
    }
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static inline int ti_start_byte(int fd, int sending, char expected, int64_t deadline)
{
    struct pollfd p = {.fd = fd, .events = sending ? POLLOUT : POLLIN};
    for (;;)
    {
        int64_t now = ti_start_time();
        if (now < 0 || now >= deadline)
        {
            return 0;
        }
        int result = poll(&p, 1, (int)(deadline - now));
        if (result < 0 && errno == EINTR)
        {
            continue;
        }
        if (result <= 0 || !(p.revents & p.events))
        {
            return 0;
        }
        char byte = expected;
        ssize_t n = sending ? send(fd, &byte, 1, MSG_NOSIGNAL) : read(fd, &byte, 1);
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
        {
            continue;
        }
        return n == 1 && byte == expected;
    }
}
#endif
