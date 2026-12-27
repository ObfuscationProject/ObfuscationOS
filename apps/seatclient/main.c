/*
 * seatclient: a minimal seatd client (docs/SEAT_SESSION.md), the pattern a
 * compositor follows, and the guest test's session stand-in.
 *
 *   seatclient NAME RRGGBB [--ignore-disable]
 *
 * Allocates a dumb buffer on /dev/display0 filled with the colour, registers
 * with seatd and then follows its events: on ENABLE it acquires the kernel
 * seat0 lease, presents the buffer and then reports the generation; on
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

static int say(int fd, enum sp_kind kind, uint64_t grant, uint64_t generation, int error)
{
    struct sp_message report = {.kind = kind, .grant = grant, .generation = generation, .error = (uint64_t)error};
    uint64_t now;
    return st_clock(&now) < 0 ? -1 : st_send_message(fd, &report, now + 2000);
}

/* Every lease ends here, so a chord is reported before anything else is said
 * about its grant, whoever noticed it. Returns 1 if there was one. */
static int release(int fd, int seat, uint64_t grant)
{
    if (!ioctl(seat, OK_SEAT_IOC_RELEASE, 0))
    {
        return 0;
    }
    return errno != EACCES || say(fd, SP_REVOKED, grant, 0, 0) < 0 ? -1 : 1;
}

/* This client has no redraw loop. A blank scanout cannot confirm a grant. */
static int enable(int fd, int seat, int display, uint32_t handle, uint64_t grant)
{
    struct ok_seat_lease lease = {sizeof(lease), OK_SEAT_UAPI_VERSION, 0, 0, 0};
    struct ok_display_event stale;
    /* The notice of a chord outlives its lease when RELEASE told us first. */
    while (read(display, &stale, sizeof(stale)) > 0)
    {
    }
    if (ioctl(seat, OK_SEAT_IOC_ACQUIRE, &lease) != 0)
    {
        int error = errno;
        record("enabled", "grant", grant, " lease=fail");
        return say(fd, SP_ACQUIRE_FAILED, grant, 0, error);
    }
    struct ok_display_present present = {sizeof(present), handle, OK_DISPLAY_PRESENT_WAIT_VBLANK, 0, 0};
    int error = ioctl(display, OK_DISPLAY_IOC_PRESENT, &present) == 0 ? 0 : errno;
    struct text_line t;
    text_reset(&t);
    text_add(&t, " lease=pass");
    text_kv(&t, "generation", lease.generation);
    text_add(&t, error ? " present=fail" : " present=pass");
    char tail[96];
    size_t size = t.size < sizeof(tail) - 1 ? t.size : sizeof(tail) - 1;
    memcpy(tail, t.bytes, size);
    tail[size] = 0;
    record("enabled", "grant", grant, tail);
    if (!error)
    {
        return say(fd, SP_ACQUIRED, grant, lease.generation, 0) < 0 ? -1 : 1;
    }
    int revoked = release(fd, seat, grant);
    return revoked < 0 || (!revoked && say(fd, SP_ACQUIRE_FAILED, grant, 0, error) < 0) ? -1 : 0;
}

/* Waits for a line or, while we hold the lease, for the chord that ends it. */
static int next_line(int fd, int seat, int display, int* holding, uint64_t grant, char* input, size_t* used, char* line)
{
    for (;;)
    {
        int length = st_read_line(fd, input, used, line, 0);
        if (length >= 0 || errno != ETIMEDOUT)
        {
            return length;
        }
        struct pollfd wait[] = {
            {.fd = fd, .events = POLLIN},
            {.fd = *holding ? display : -1, .events = POLLIN},
        };
        if (poll(wait, 2, -1) < 0 && errno != EINTR)
        {
            return -1;
        }
        struct ok_display_event event;
        if (wait[1].revents
            && (read(display, &event, sizeof(event)) < 0 ? errno == EACCES
                                                         : event.type == OK_DISPLAY_EVENT_LEASE_REVOKED))
        {
            *holding = 0;
            if (release(fd, seat, grant) < 0)
            {
                return -1;
            }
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
    int seat = open("/dev/seat0", O_RDWR | O_CLOEXEC);
    int display = open("/dev/display0", O_RDWR | O_CLOEXEC);
    if (seat < 0 || display < 0)
    {
        return fail("open-seat");
    }
    struct ok_display_info info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (ioctl(display, OK_DISPLAY_IOC_GET_INFO, &info) != 0 || info.mode_count < 1)
    {
        return fail("display-info");
    }
    struct ok_display_buffer_request buffer;
    memset(&buffer, 0, sizeof(buffer));
    buffer.size = sizeof(buffer);
    buffer.width = info.modes[info.active_mode].width;
    buffer.height = info.modes[info.active_mode].height;
    buffer.format = OK_DISPLAY_FORMAT_XRGB8888;
    if (ioctl(display, OK_DISPLAY_IOC_CREATE_BUFFER, &buffer) != 0)
    {
        return fail("create-buffer");
    }
    uint32_t* pixels =
        mmap(0, (size_t)buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED, display, (off_t)buffer.offset);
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

    int fd = st_connect();
    if (fd < 0 || say(fd, SP_OPEN, 0, 0, 0) < 0)
    {
        return fail("connect");
    }
    char input[2 * SP_LINE], line[SP_LINE + 1];
    size_t used = 0;
    uint64_t grant = 0;
    int holding = 0, length;
    while ((length = next_line(fd, seat, display, &holding, grant, input, &used, line)) != 0)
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
            grant = event.grant;
            holding = enable(fd, seat, display, buffer.handle, grant);
            if (holding < 0)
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
            if (holding && release(fd, seat, grant) < 0)
            {
                return fail("release");
            }
            holding = 0;
            record("released", "grant", event.grant, 0);
            if (say(fd, SP_DISABLED, event.grant, 0, 0) < 0)
            {
                return fail("report");
            }
        }
        else
        {
            return fail("unexpected");
        }
    }
    if (holding)
    {
        ioctl(seat, OK_SEAT_IOC_RELEASE, 0);
    }
    record("closed", 0, 0, 0);
    return 0;
}
