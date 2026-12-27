#include <assert.h>
#include <stdarg.h>
#define main seatclient_main
#include "../apps/seatclient/main.c"
#undef main

static int present_error, release_error, releases;
static unsigned sent;
static enum sp_kind messages[2];

int st_clock(uint64_t* now)
{
    *now = 5;
    return 0;
}

int st_send_message(int fd, const struct sp_message* report, uint64_t deadline)
{
    assert(fd == 12 && deadline == 2005 && report->grant == 9 && sent < 2);
    messages[sent++] = report->kind;
    return 0;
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

int main(void)
{
    struct sp_message report;
    present_error = EIO;
    assert(!enable(10, 11, 1, 7, &report));
    assert(
        releases == 1 && report.kind == SP_ACQUIRE_FAILED && report.error == EIO && !report.generation
        && report.grant == 7
    );
    release_error = EBUSY;
    assert(enable(10, 11, 1, 8, &report) < 0);
    release_error = EACCES;
    assert(!enable(10, 11, 1, 8, &report));
    assert(report.kind == SP_REVOKED && report.grant == 8);
    present_error = 0;
    assert(enable(10, 11, 1, 9, &report) == 1);
    assert(releases == 3 && report.kind == SP_ACQUIRED && report.generation == 42 && report.grant == 9);
    assert(!disable(12, 10, 1, 9));
    assert(sent == 2 && messages[0] == SP_REVOKED && messages[1] == SP_DISABLED);
    sent = 0;
    assert(!disable(12, 10, 0, 9));
    assert(sent == 1 && messages[0] == SP_DISABLED && releases == 4);
    release_error = EIO;
    sent = 0;
    assert(disable(12, 10, 1, 9) && !sent);
}
