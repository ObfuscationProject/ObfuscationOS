#ifndef OK_SEAT_DISPLAY_RETRY_H
#define OK_SEAT_DISPLAY_RETRY_H

#include <ok/uapi/display.h>

#include <errno.h>
#include <poll.h>
#include <sys/ioctl.h>

/* Leave time for the seat client's two-second reply deadline. */
static inline int display_retry(int* delay)
{
    if (errno != EAGAIN || *delay > 400 || poll(0, 0, *delay) < 0)
    {
        return 0;
    }
    *delay *= 2;
    return 1;
}

static inline int display_present(int fd, struct ok_display_present* request)
{
    int delay = 25;
    while (ioctl(fd, OK_DISPLAY_IOC_PRESENT, request) != 0)
    {
        if (!display_retry(&delay))
        {
            return -1;
        }
    }
    return 0;
}

#endif
