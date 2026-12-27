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

/* What the display has to tell; at first an unread notice of an earlier chord. */
static struct ok_display_event events[2] = {{.type = OK_DISPLAY_EVENT_LEASE_REVOKED}};
static unsigned due = 1;

ssize_t __wrap_read(int fd, void* event, size_t size)
{
    assert(fd == 11 && size == sizeof(events[0]));
    errno = EACCES;
    if (!due)
    {
        return -1;
    }
    memcpy(event, &events[--due], size);
    return (ssize_t)size;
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
    if (request == OK_DISPLAY_IOC_PRESENT)
    {
        struct ok_display_present* present = va_arg(args, struct ok_display_present*);
        assert(fd == 11 && present->flags == OK_DISPLAY_PRESENT_EVENT);
        present->sequence = 70;
        va_end(args);
        errno = present_error;
        return present_error ? -1 : 0;
    }
    va_end(args);
    assert(fd == 10 && request == OK_SEAT_IOC_RELEASE);
    ++releases;
    errno = release_error;
    return release_error ? -1 : 0;
}

static struct client client;

static int attempt(int present, int released)
{
    sent = releases = 0;
    present_error = present;
    release_error = released;
    client.fd = 12;
    client.seat = 10;
    client.display = 11;
    client.grant = 9;
    return enable(&client, 1);
}

/* The display tells one thing. */
static int told(uint32_t type, uint64_t sequence)
{
    events[0] = (struct ok_display_event){.type = type, .sequence = sequence};
    due = 1;
    return display_event(&client);
}

int main(void)
{
    /* Presenting is no picture yet, and an older vblank does not show it. */
    assert(!attempt(0, 0) && !due && !sent && client.holding);
    assert(!told(OK_DISPLAY_EVENT_VBLANK, 69) && !sent);
    assert(!told(OK_DISPLAY_EVENT_VBLANK, 70) && !releases);
    assert(sent == 1 && messages[0].kind == SP_ACQUIRED && messages[0].generation == 42);
    assert(!told(OK_DISPLAY_EVENT_VBLANK, 71) && sent == 1);
    assert(!release(&client) && releases == 1 && !release(&client) && releases == 1);
    assert(!attempt(EIO, 0) && releases == 1);
    assert(sent == 1 && messages[0].kind == SP_ACQUIRE_FAILED && messages[0].error == EIO && !messages[0].generation);
    /* The chord is the whole answer; a lease that may still be held is none. */
    assert(attempt(EACCES, EACCES) == 0 && sent == 1 && messages[0].kind == SP_REVOKED);
    assert(attempt(EIO, EBUSY) < 0 && !sent);
    assert(!attempt(0, EACCES) && told(OK_DISPLAY_EVENT_LEASE_REVOKED, 0) == 1 && !client.holding);
    assert(sent == 1 && messages[0].kind == SP_REVOKED);
    assert(!attempt(0, EACCES) && display_event(&client) == 1 && sent == 1 && messages[0].kind == SP_REVOKED);
}
