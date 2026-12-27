/* A refused flip has no sequence or event to wait for. */
#include <ok/uapi/display.h>

#include <errno.h>
#include <poll.h>
#include <sys/ioctl.h>

#include <assert.h>

static int failures, error, attempts, delay;

static int display_ioctl(int fd, unsigned long command, struct ok_display_present* request)
{
    assert(fd == 7 && command == OK_DISPLAY_IOC_PRESENT);
    assert(!request->sequence && request->handle == 9 && request->flags == OK_DISPLAY_PRESENT_EVENT);
    if (attempts++ < failures)
    {
        errno = error;
        return -1;
    }
    request->sequence = 42;
    return 0;
}

static int wait_retry(struct pollfd* fds, nfds_t count, int timeout)
{
    assert(!fds && !count && timeout == delay && timeout <= 400);
    delay *= 2;
    return 0;
}

#define ioctl display_ioctl
#define poll wait_retry
#include "../apps/seat/display_retry.h"
#undef poll
#undef ioctl

int main(void)
{
    struct ok_display_present request = {sizeof(request), 9, OK_DISPLAY_PRESENT_EVENT, 0, 0};
    error = EIO;
    failures = 8;
    delay = 25;
    assert(display_present(7, &request) == -1 && errno == EIO && attempts == 1 && !request.sequence);
    attempts = 0;
    error = EAGAIN;
    assert(display_present(7, &request) == -1 && errno == EAGAIN && attempts == 6 && !request.sequence);
    attempts = 0;
    delay = 25;
    failures = 2;
    assert(!display_present(7, &request) && attempts == 3 && request.sequence == 42);
}
