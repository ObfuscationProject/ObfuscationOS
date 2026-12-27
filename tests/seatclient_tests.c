#include <assert.h>
#include <stdarg.h>
#define main seatclient_main
#include "../apps/seatclient/main.c"
#undef main

static int present_error, release_error, releases;
static unsigned sent;
static struct sp_message messages[2];

int st_clock(uint64_t* now)
{
    *now = 5;
    return 0;
}

int st_send_message(int fd, const struct sp_message* report, uint64_t deadline)
{
    assert(fd == 12 && deadline == 2005 && report->grant == 9 && sent < 2);
    messages[sent++] = *report;
    return 0;
}

/* One notice of an earlier chord is still unread. */
ssize_t __wrap_read(int fd, void* event, size_t size)
{
    static int notices = 1;
    assert(fd == 11 && size == sizeof(struct ok_display_event));
    memset(event, 0, size);
    errno = EACCES;
    return notices-- > 0 ? (ssize_t)size : -1;
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list args;
    va_start(args, request);
    if (request == OK_SEAT_IOC_ACQUIRE)
    {
        assert(fd == 10);
        va_arg(args, struct ok_seat_lease*)->generation = 42;
        va_end(args);
        return 0;
    }
    va_end(args);
    if (request == OK_DISPLAY_IOC_PRESENT)
    {
        assert(fd == 11);
        errno = present_error;
        return present_error ? -1 : 0;
    }
    assert(fd == 10 && request == OK_SEAT_IOC_RELEASE);
    ++releases;
    errno = release_error;
    return release_error ? -1 : 0;
}

static int attempt(int present, int released)
{
    sent = releases = 0;
    present_error = present;
    release_error = released;
    return enable(12, 10, 11, 1, 9);
}

int main(void)
{
    assert(attempt(0, 0) == 1 && !releases);
    assert(sent == 1 && messages[0].kind == SP_ACQUIRED && messages[0].generation == 42);
    assert(!attempt(EIO, 0) && releases == 1);
    assert(sent == 1 && messages[0].kind == SP_ACQUIRE_FAILED && messages[0].error == EIO && !messages[0].generation);
    /* The chord is the whole answer; a lease that may still be held is none. */
    assert(!attempt(EACCES, EACCES) && sent == 1 && messages[0].kind == SP_REVOKED);
    assert(attempt(EIO, EBUSY) < 0 && !sent);
    assert(release(12, 10, 9) < 0 && !sent);
}
