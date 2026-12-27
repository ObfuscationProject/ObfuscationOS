/*
 * seatclient: a minimal seatd client (docs/SEAT_SESSION.md), the pattern a
 * compositor follows, and the guest test's session stand-in.
 *
 *   seatclient NAME RRGGBB [--ignore-disable]
 *
 * Allocates a dumb buffer on /dev/display0 filled with the colour, registers
 * with seatd and then follows its events: on ENABLE it acquires the kernel
 * seat0 lease, presents the buffer and reports the generation once the
 * display says that the picture is shown; on
 * DISABLE it releases the lease and acknowledges. --ignore-disable makes it a
 * misbehaving client that keeps the lease (seatd must kill it). It exits when
 * seatd closes the connection.
 *
 * Records:
 *   OK_SEAT_SESSION name=N opened id=I
 *   OK_SEAT_SESSION name=N enabled grant=G lease=pass generation=L present=pass
 *   OK_SEAT_SESSION name=N enabled grant=G lease=fail errno=E
 *   OK_SEAT_SESSION name=N released grant=G
 *   OK_SEAT_SESSION name=N ignoring_disable grant=G
 *   OK_SEAT_SESSION name=N closed
 *   OK_SEAT_SESSION name=N fail=WHAT errno=E
 */
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include "../seat/display_retry.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static const char* name = "client";

static void record(const char* what, const char* key1, uint64_t value1, const char* tail)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SEAT_SESSION");
    text_ks(&t, "name", name);
    text_add(&t, " ");
    text_add(&t, what);
    if (key1)
    {
        text_kv(&t, key1, value1);
    }
    if (tail)
    {
        text_add(&t, tail);
    }
    text_add(&t, "\n");
    text_emit(STDOUT_FILENO, &t);
}

static int fail(const char* what)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SEAT_SESSION");
    text_ks(&t, "name", name);
    text_ks(&t, "fail", what);
    text_kv(&t, "errno", (uint64_t)errno);
    text_add(&t, "\n");
    text_emit(STDOUT_FILENO, &t);
    return 1;
}

static int colour(const char* text, uint32_t* value)
{
    uint32_t result = 0;
    if (strlen(text) != 6)
    {
        return -1;
    }
    for (int i = 0; i < 6; ++i)
    {
        char c = text[i];
        unsigned digit = c >= '0' && c <= '9'   ? (unsigned)(c - '0')
                         : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10)
                         : c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10)
                                                : 16u;
        if (digit > 15)
        {
            return -1;
        }
        result = result << 4 | digit;
    }
    *value = result;
    return 0;
}

/* The grant under way and the kernel lease taken for it. */
struct client
{
    int fd, seat, display;
    uint64_t grant, generation;
    int holding;
    uint64_t awaited; /* the vblank that shows our picture, 0 once it has been reported */
};

static int say(const struct client* c, enum sp_kind kind, uint64_t grant, uint64_t generation, int error)
{
    struct sp_message report = {.kind = kind, .grant = grant, .generation = generation, .error = (uint64_t)error};
    uint64_t now;
    return st_clock(&now) < 0 ? -1 : st_send_message(c->fd, &report, now + 2000);
}

/* Every lease ends here, so a chord is reported before anything else is said
 * about its grant, whoever noticed it. Returns 1 if there was one. */
static int release(struct client* c)
{
    if (!c->holding)
    {
        return 0;
    }
    c->holding = 0;
    if (!ioctl(c->seat, OK_SEAT_IOC_RELEASE, 0))
    {
        return 0;
    }
    return errno != EACCES || say(c, SP_REVOKED, c->grant, 0, 0) < 0 ? -1 : 1;
}

static void record_picture(const struct client* c, int shown)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, " lease=pass");
    text_kv(&t, "generation", c->generation);
    text_add(&t, shown ? " present=pass" : " present=fail");
    char tail[96];
    size_t size = t.size < sizeof(tail) - 1 ? t.size : sizeof(tail) - 1;
    memcpy(tail, t.bytes, size);
    tail[size] = 0;
    record("enabled", "grant", c->grant, tail);
}

static int enable(struct client* c, uint32_t handle)
{
    struct ok_seat_lease lease = {sizeof(lease), OK_SEAT_UAPI_VERSION, 0, 0, 0};
    struct ok_display_event stale;
    /* Some kernels keep the notice of a chord for the next lease. */
    while (read(c->display, &stale, sizeof(stale)) > 0)
    {
    }
    if (ioctl(c->seat, OK_SEAT_IOC_ACQUIRE, &lease) != 0)
    {
        int error = errno;
        record("enabled", "grant", c->grant, " lease=fail");
        return say(c, SP_ACQUIRE_FAILED, c->grant, 0, error);
    }
    c->holding = 1;
    c->generation = lease.generation;
    struct ok_display_present present = {sizeof(present), handle, OK_DISPLAY_PRESENT_EVENT, 0, 0};
    if (!display_present(c->display, &present))
    {
        c->awaited = present.sequence;
        return 0;
    }
    int error = errno;
    record_picture(c, 0);
    int revoked = release(c);
    return revoked < 0 || (!revoked && say(c, SP_ACQUIRE_FAILED, c->grant, 0, error) < 0) ? -1 : 0;
}

/* The display tells of our picture only while the lease is ours, and of the
 * chord before that. A PRESENT that waits returns success after a chord too. */
static int display_event(struct client* c)
{
    struct ok_display_event event;
    if (read(c->display, &event, sizeof(event)) < 0)
    {
        return errno == EACCES ? release(c) : errno == EINTR ? 0 : -1;
    }
    if (event.type == OK_DISPLAY_EVENT_LEASE_REVOKED)
    {
        return release(c);
    }
    if (event.type == OK_DISPLAY_EVENT_VBLANK && c->awaited && event.sequence >= c->awaited)
    {
        c->awaited = 0;
        record_picture(c, 1);
        return say(c, SP_ACQUIRED, c->grant, c->generation, 0);
    }
    return 0;
}

/* Waits for a line and, while we hold the lease, for the display. */
static int next_line(struct client* c, char* input, size_t* used, char* line)
{
    for (;;)
    {
        int length = st_read_line(c->fd, input, used, line, 0);
        if (length >= 0 || errno != ETIMEDOUT)
        {
            return length;
        }
        struct pollfd wait[] = {
            {.fd = c->fd, .events = POLLIN},
            {.fd = c->holding ? c->display : -1, .events = POLLIN},
        };
        if (poll(wait, 2, -1) < 0)
        {
            if (errno != EINTR)
            {
                return -1;
            }
            continue;
        }
        if (wait[1].revents && display_event(c) < 0)
        {
            return -1;
        }
    }
}

int main(int argc, char** argv)
{
    uint32_t fill;
    int ignore_disable = argc == 4 && !strcmp(argv[3], "--ignore-disable");
    if ((argc != 3 && !ignore_disable) || colour(argv[2], &fill) < 0)
    {
        fputs("usage: seatclient NAME RRGGBB [--ignore-disable]\n", stderr);
        return 2;
    }
    name = argv[1];
    struct client client = {0};
    client.seat = open("/dev/seat0", O_RDWR | O_CLOEXEC);
    client.display = open("/dev/display0", O_RDWR | O_CLOEXEC);
    if (client.seat < 0 || client.display < 0)
    {
        return fail("open-seat");
    }
    struct ok_display_info info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (ioctl(client.display, OK_DISPLAY_IOC_GET_INFO, &info) != 0 || info.mode_count < 1)
    {
        return fail("display-info");
    }
    struct ok_display_buffer_request buffer;
    memset(&buffer, 0, sizeof(buffer));
    buffer.size = sizeof(buffer);
    buffer.width = info.modes[info.active_mode].width;
    buffer.height = info.modes[info.active_mode].height;
    buffer.format = OK_DISPLAY_FORMAT_XRGB8888;
    if (ioctl(client.display, OK_DISPLAY_IOC_CREATE_BUFFER, &buffer) != 0)
    {
        return fail("create-buffer");
    }
    uint32_t* pixels =
        mmap(0, (size_t)buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED, client.display, (off_t)buffer.offset);
    if (pixels == MAP_FAILED)
    {
        return fail("mmap");
    }
    for (uint32_t y = 0; y < buffer.height; ++y)
    {
        for (uint32_t x = 0; x < buffer.width; ++x)
        {
            pixels[(size_t)y * (buffer.pitch / 4) + x] = fill;
        }
    }

    client.fd = st_connect();
    if (client.fd < 0 || say(&client, SP_OPEN, 0, 0, 0) < 0)
    {
        return fail("connect");
    }
    char input[2 * SP_LINE], line[SP_LINE + 1];
    size_t used = 0;
    int length;
    while ((length = next_line(&client, input, &used, line)) != 0)
    {
        struct sp_message event;
        if (length < 0)
        {
            return fail("read");
        }
        if (sp_parse(line, (size_t)length, &event) < 0)
        {
            return fail("protocol");
        }
        if (event.kind == SP_OPENED)
        {
            record("opened", "id", event.id, 0);
        }
        else if (event.kind == SP_ENABLE)
        {
            client.grant = event.grant;
            if (enable(&client, buffer.handle) < 0)
            {
                return fail("enable");
            }
        }
        else if (event.kind == SP_DISABLE)
        {
            if (ignore_disable)
            {
                record("ignoring_disable", "grant", event.grant, 0);
                continue;
            }
            if (release(&client) < 0)
            {
                return fail("release");
            }
            record("released", "grant", event.grant, 0);
            if (say(&client, SP_DISABLED, event.grant, 0, 0) < 0)
            {
                return fail("report");
            }
        }
        else
        {
            return fail("unexpected");
        }
    }
    (void)release(&client); /* Nobody is left to tell. */
    record("closed", 0, 0, 0);
    return 0;
}
