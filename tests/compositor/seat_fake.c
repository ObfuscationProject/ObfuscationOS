/*
 * Hosted model of the seat for seatbridge (scope=model): an in-memory display
 * and one scripted input device, linked instead of apps/seatbridge/seat_native.c
 * so the real bridge loop, compositor and client run on the host.
 *
 * Environment:
 *   SEATBRIDGE_FAKE_MODE=WxH   display size (default 640x480)
 *   SEATBRIDGE_FAKE_INPUT=PATH a FIFO of commands, one per line:
 *                              key CODE VALUE | button CODE VALUE | rel DX DY | wheel N | revoke
 *   SEATBRIDGE_FAKE_DUMP=DIR   write DIR/frame-N.ppm after each present
 * A present completes at once: its vblank event is queued on a pipe the
 * bridge polls, with sequence = present count.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "bridge.h"

struct fake_event {
    uint32_t type;
    uint64_t sequence;
    uint64_t timestamp_ns;
};

static const char *failed_step = "none";
static int events[2] = {-1, -1};
static uint64_t sequence;
static char line[256];
static size_t line_used;
static struct seat_input_event queued[64];
static unsigned queued_count;

const char *seat_failure(void)
{
    return failed_step;
}

static int fail(const char *step)
{
    failed_step = step;
    return errno ? -errno : -EIO;
}

static uint64_t now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

int seat_open(struct seat *seat, const struct bridge_options *options)
{
    (void)options;
    memset(seat, 0, sizeof(*seat));
    errno = 0;
    unsigned width = 640, height = 480;
    const char *mode = getenv("SEATBRIDGE_FAKE_MODE");
    if (mode && sscanf(mode, "%ux%u", &width, &height) != 2)
        return fail("fake-mode");
    if (pipe2(events, O_CLOEXEC | O_NONBLOCK) != 0)
        return fail("fake-pipe");
    struct seat_display *display = &seat->display;
    display->fd = events[0];
    strcpy(display->name, "fake-display0");
    strcpy(display->node, "/fake/display0");
    display->width = width;
    display->height = height;
    display->pitch = width * 4;
    display->refresh_mhz = 60000;
    display->generation = 1;
    display->pixels = calloc((size_t)width * height, 4);
    if (!display->pixels)
        return fail("fake-buffer");
    const char *input = getenv("SEATBRIDGE_FAKE_INPUT");
    if (input) {
        int fd = open(input, O_RDWR | O_NONBLOCK | O_CLOEXEC); /* RDWR: no EOF when writers come and go */
        if (fd < 0)
            return fail("fake-input");
        struct seat_input *device = &seat->inputs[seat->input_count++];
        device->fd = fd;
        strcpy(device->name, "fake-input0");
        snprintf(device->node, sizeof(device->node), "fifo");
        device->capabilities = (1u << OKSB_EV_SYN) | (1u << OKSB_EV_KEY) | (1u << OKSB_EV_REL);
    }
    return 0;
}

static void dump(const struct seat_display *display)
{
    const char *directory = getenv("SEATBRIDGE_FAKE_DUMP");
    if (!directory)
        return;
    char path[512];
    snprintf(path, sizeof(path), "%s/frame-%llu.ppm", directory, (unsigned long long)sequence);
    FILE *file = fopen(path, "wb");
    if (!file)
        return;
    fprintf(file, "P6\n%u %u\n255\n", display->width, display->height);
    for (uint32_t y = 0; y < display->height; ++y)
        for (uint32_t x = 0; x < display->width; ++x) {
            uint32_t pixel = display->pixels[(size_t)y * (display->pitch / 4) + x];
            unsigned char rgb[3] = {(unsigned char)(pixel >> 16), (unsigned char)(pixel >> 8), (unsigned char)pixel};
            fwrite(rgb, 1, 3, file);
        }
    fclose(file);
}

int seat_present(struct seat *seat, uint64_t *presented)
{
    ++sequence;
    dump(&seat->display);
    struct fake_event event = {SEAT_EVENT_VBLANK, sequence, now_ns()};
    if (write(events[1], &event, sizeof(event)) != (ssize_t)sizeof(event))
        return -EIO;
    *presented = sequence;
    return 0;
}

int seat_read_display(struct seat *seat, uint64_t *event_sequence, uint64_t *timestamp_ns)
{
    (void)seat;
    struct fake_event event;
    ssize_t count = read(events[0], &event, sizeof(event));
    if (count < 0)
        return errno == EAGAIN ? SEAT_EVENT_NONE : -errno;
    if (count != (ssize_t)sizeof(event))
        return -EIO;
    *event_sequence = event.sequence;
    *timestamp_ns = event.timestamp_ns;
    return (int)event.type;
}

static void queue(uint16_t type, uint16_t code, int32_t value)
{
    if (queued_count < sizeof(queued) / sizeof(queued[0]))
        queued[queued_count++] = (struct seat_input_event){now_ns(), type, code, value};
}

static void command(struct seat *seat, const char *text)
{
    int a = 0, b = 0;
    if (sscanf(text, "key %d %d", &a, &b) == 2 || sscanf(text, "button %d %d", &a, &b) == 2) {
        queue(OKSB_EV_KEY, (uint16_t)a, b);
        queue(OKSB_EV_SYN, OKSB_SYN_REPORT, 0);
    } else if (sscanf(text, "rel %d %d", &a, &b) == 2) {
        queue(OKSB_EV_REL, OKSB_REL_X, a);
        queue(OKSB_EV_REL, OKSB_REL_Y, b);
        queue(OKSB_EV_SYN, OKSB_SYN_REPORT, 0);
    } else if (sscanf(text, "wheel %d", &a) == 1) {
        queue(OKSB_EV_REL, OKSB_REL_WHEEL, a);
        queue(OKSB_EV_SYN, OKSB_SYN_REPORT, 0);
    } else if (!strncmp(text, "revoke", 6)) {
        (void)seat;
        struct fake_event event = {SEAT_EVENT_REVOKED, sequence, now_ns()};
        if (write(events[1], &event, sizeof(event)) != (ssize_t)sizeof(event))
            return;
    }
}

int seat_read_input(struct seat *seat, unsigned index, struct seat_input_event *out, unsigned capacity)
{
    if (!queued_count) {
        ssize_t count = read(seat->inputs[index].fd, line + line_used, sizeof(line) - 1 - line_used);
        if (count < 0)
            return errno == EAGAIN ? 0 : -errno;
        line_used += (size_t)count;
        line[line_used] = '\0';
        char *start = line, *end;
        while ((end = strchr(start, '\n'))) {
            *end = '\0';
            command(seat, start);
            start = end + 1;
        }
        line_used = strlen(start);
        memmove(line, start, line_used + 1);
    }
    unsigned count = queued_count < capacity ? queued_count : capacity;
    memcpy(out, queued, count * sizeof(*out));
    memmove(queued, queued + count, (queued_count - count) * sizeof(*out));
    queued_count -= count;
    return (int)count;
}

int seat_release(struct seat *seat)
{
    (void)seat;
    return 0;
}

int bridge_socketpair(int descriptors[2])
{
    return socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, descriptors) == 0 ? 0 : -errno;
}

int bridge_send(int fd, const struct oksb_record *record, int pass_fd)
{
    struct iovec vector = {(void *)record, sizeof(*record)};
    union {
        struct cmsghdr header;
        char bytes[CMSG_SPACE(sizeof(int))];
    } control;
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    memset(&control, 0, sizeof(control));
    message.msg_iov = &vector;
    message.msg_iovlen = 1;
    if (pass_fd >= 0) {
        message.msg_control = control.bytes;
        message.msg_controllen = sizeof(control.bytes);
        struct cmsghdr *header = CMSG_FIRSTHDR(&message);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(header), &pass_fd, sizeof(int));
    }
    ssize_t count;
    do {
        count = sendmsg(fd, &message, MSG_NOSIGNAL);
    } while (count < 0 && errno == EINTR);
    return count == (ssize_t)sizeof(*record) ? 0 : count < 0 ? -errno : -EIO;
}

int bridge_frame_memfd(size_t length)
{
    int fd = memfd_create("seatbridge-frame", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
        return -errno;
    /* The kernel sizes a shared file once, in whole pages, and maps it only
     * after it is sealed against shrinking and growing. */
    if (ftruncate(fd, (off_t)length) != 0 || fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) != 0) {
        int error = errno;
        close(fd);
        return -error;
    }
    return fd;
}
