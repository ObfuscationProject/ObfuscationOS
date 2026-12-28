#ifndef OK_SERVER_WAIT_H
#define OK_SERVER_WAIT_H

#include "poll_deadline.h"

#include <errno.h>
#include <poll.h>
#include <time.h>

/* Another poll would need the same exhausted pool. */
static inline int server_backoff(int timeout)
{
    int delay = timeout < 0 || timeout > 50 ? 50 : timeout;
    struct timespec pause = {.tv_nsec = delay * 1000000L};
    return delay && nanosleep(&pause, 0) < 0 && errno != EINTR ? -1 : 0;
}

/* A complete buffered request needs no further input after an interrupted peek.
 * A full descriptor table leaves the listener readable until accept can retry. */
enum
{
    SERVER_RETRY = 1,
    SERVER_FULL
};

static inline int server_wait(
    int step,
    int listener,
    int client,
    int replying,
    uint64_t* deadline,
    int (*clock_ms)(uint64_t*)
)
{
    if (step < 0 || step == SERVER_RETRY)
    {
        return step;
    }
    struct pollfd fd = {.fd = client < 0 ? listener : client, .events = client >= 0 && replying ? POLLOUT : POLLIN};
    int timeout = -1;
    if (client >= 0)
    {
        /* Accept and the last receive share the admission budget. */
        uint64_t now;
        if (clock_ms(&now) < 0)
        {
            return -1;
        }
        timeout = poll_until(-1, now, *deadline);
        if (!timeout)
        {
            return 0;
        }
    }
    int result = step == SERVER_FULL ? poll(&fd, 0, 50) : poll(&fd, 1, timeout);
    if (result < 0 && (errno == ENOMEM || errno == EAGAIN))
    {
        if (client >= 0)
        {
            uint64_t now;
            if (clock_ms(&now) < 0)
            {
                return -1;
            }
            timeout = poll_until(timeout, now, *deadline);
        }
        return server_backoff(timeout);
    }
    if (result > 0 && client >= 0 && (fd.revents & POLLERR))
    {
        /* A peer that shut down reads can leave receive at EAGAIN forever. */
        *deadline = 0;
    }
    return result < 0 && errno != EINTR ? -1 : 0;
}

#endif
