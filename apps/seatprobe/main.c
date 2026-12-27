/*
 * seatprobe: the minimal seat0 client of WT2.6.
 *
 *  1. Takes the seat lease.
 *  2. On every display: allocates a dumb buffer, maps it, draws a test
 *     pattern, presents it waiting for the flip's vblank and reads the vblank
 *     event; presents again and takes the event with a blocking read, then
 *     with poll; waits for the next vblank and finds nothing pending.
 *  3. A forked child, which does not hold the lease, must be refused the
 *     lease, presenting, the parent's buffer, and see POLLERR.
 *  4. Poll for a press on each keyboard and motion on each relative pointer
 *     until --input-wait-ms. With --blocking-virtio-keyboard the guest test
 *     first drives a blocking read on virtio-input0.
 *  5. Unless --no-revoke: presents once more and blocks reading the first
 *     display until the kernel's rescue chord revokes the lease; the read
 *     returns OK_DISPLAY_EVENT_LEASE_REVOKED and presenting is then refused.
 *     With --no-revoke it releases the lease instead.
 *
 * Markers (scripts/test_display_input.py reads them):
 *   OK_SEAT_CLIENT lease=pass generation=G
 *   OK_DISPLAY_CLIENT scope=hardware display=N device=NAME mode=WxH present=pass vblank=pass event=pass
 *       blocking_read=pass poll=pass sequence=S
 *   OK_DISPLAY_CLIENT scope=hardware display=N device=NAME mode_set=pass modes=M mode=WxH  (several modes)
 *   OK_SEAT_CLIENT isolation=pass lease_busy=pass present_refused=pass map_refused=pass poll_refused=pass
 *   OK_INPUT_CLIENT device=NAME node=PATH capabilities=0xC     (one per device)
 *   OK_INPUT_CLIENT ready devices=N
 *   OK_INPUT_CLIENT scope=hardware device=NAME type=1 code=C value=1 input=pass blocking=1|0   (keyboards)
 *   OK_INPUT_CLIENT scope=hardware device=NAME type=2 code=C value=V input=pass blocking=0      (pointers)
 *   OK_INPUT_CLIENT device=NAME input=timeout                  (a device that delivered nothing)
 *   OK_SEAT_CLIENT waiting_revoke
 *
 * --input-burst=N (scripts/test_input_burst.py) replaces steps 2-5: with the
 * lease held it reads N letter transitions from the keyboards, spinning
 * --input-busy-us=U microseconds of CPU after each read (a client busy
 * rendering), and reports them in arrival order with each device's drop
 * counter and the most records one read returned, then releases the lease.
 * Each read asks for --input-read-events=R records (1-512, default 16):
 *   OK_INPUT_BURST ready devices=N
 *   OK_INPUT_BURST keys=N device=NAME sequence=... dropped=D driver_dropped=L queued=Q
 *                  elapsed_ms=T max_read=M recovery=R
 *   OK_SEAT_CLIENT revoked=pass event=lease_revoked present_refused=pass   (or release=pass)
 */
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include "../../drivers/input/loss.h"
#include "../seat/display_retry.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DISPLAYS OK_DISPLAY_MAX_DEVICES
#define MAX_INPUTS OK_INPUT_MAX_DEVICES

/* The pattern: four quadrants framed by a white border. The harness compares
 * the quadrant centres of a QEMU screendump with these colours. */
static uint32_t pattern(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    if (x < 4 || y < 4 || x + 4 >= width || y + 4 >= height)
    {
        return 0x00ffffffu;
    }
    if (y < height / 2)
    {
        return x < width / 2 ? 0x00ff0000u : 0x0000ff00u;
    }
    return x < width / 2 ? 0x000000ffu : 0x00ffff00u;
}

static int fail(const char* what)
{
    printf("OK_SEAT_CLIENT fail=%s errno=%d\n", what, errno);
    return 1;
}

struct display
{
    int fd;  /* blocking */
    int nfd; /* O_NONBLOCK */
    struct ok_display_info info;
    struct ok_display_buffer_request buffer;
    uint32_t* pixels;
};

static int present(struct display* display, uint32_t flags, uint64_t* sequence)
{
    struct ok_display_present request = {sizeof(request), display->buffer.handle, flags, 0, 0};
    if (display_present(display->fd, &request) != 0)
    {
        return -1;
    }
    *sequence = request.sequence;
    return 0;
}

static int vblank_event(int fd, uint64_t sequence, uint32_t handle)
{
    struct ok_display_event event;
    memset(&event, 0, sizeof(event));
    return read(fd, &event, sizeof(event)) == (ssize_t)sizeof(event) && event.type == OK_DISPLAY_EVENT_VBLANK
           && event.sequence == sequence && event.data == handle;
}

static int show(int index, struct display* display)
{
    struct ok_display_info* info = &display->info;
    memset(info, 0, sizeof(*info));
    info->size = sizeof(*info);
    if (ioctl(display->fd, OK_DISPLAY_IOC_GET_INFO, info) != 0)
    {
        return fail("get-info");
    }
    if (info->version != OK_DISPLAY_UAPI_VERSION || info->mode_count < 1)
    {
        return fail("info-version");
    }
    const uint32_t width = info->modes[info->active_mode].width;
    const uint32_t height = info->modes[info->active_mode].height;

    struct ok_display_buffer_request* buffer = &display->buffer;
    memset(buffer, 0, sizeof(*buffer));
    buffer->size = sizeof(*buffer);
    buffer->width = width;
    buffer->height = height;
    buffer->format = OK_DISPLAY_FORMAT_XRGB8888;
    if (ioctl(display->fd, OK_DISPLAY_IOC_CREATE_BUFFER, buffer) != 0)
    {
        return fail("create-buffer");
    }
    void* mapped =
        mmap(0, (size_t)buffer->length, PROT_READ | PROT_WRITE, MAP_SHARED, display->fd, (off_t)buffer->offset);
    if (mapped == MAP_FAILED)
    {
        return fail("mmap");
    }
    display->pixels = mapped;
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            display->pixels[(size_t)y * (buffer->pitch / 4) + x] = pattern(x, y, width, height);
        }
    }

    /* Waiting present: its event is due when the call returns. */
    uint64_t sequence = 0;
    if (present(display, OK_DISPLAY_PRESENT_WAIT_VBLANK | OK_DISPLAY_PRESENT_EVENT, &sequence) != 0)
    {
        return fail("present");
    }
    if (!vblank_event(display->nfd, sequence, buffer->handle))
    {
        return fail("vblank-event");
    }
    const uint64_t first = sequence;
    /* A blocking read sleeps until the next flip's vblank. */
    if (present(display, OK_DISPLAY_PRESENT_EVENT, &sequence) != 0
        || !vblank_event(display->fd, sequence, buffer->handle))
    {
        return fail("blocking-read");
    }
    /* poll reports the flip event once its vblank has started. */
    struct pollfd watch = {display->fd, POLLIN, 0};
    if (present(display, OK_DISPLAY_PRESENT_EVENT, &sequence) != 0 || poll(&watch, 1, 2000) != 1
        || !(watch.revents & POLLIN) || !vblank_event(display->nfd, sequence, buffer->handle))
    {
        return fail("poll");
    }
    /* An explicit wait for the following vblank, then nothing is pending. */
    struct ok_display_vblank wait = {sizeof(wait), 0, 0, 0};
    if (ioctl(display->fd, OK_DISPLAY_IOC_WAIT_VBLANK, &wait) != 0 || wait.sequence <= sequence)
    {
        return fail("wait-vblank");
    }
    watch.revents = 0;
    struct ok_display_event event;
    if (poll(&watch, 1, 0) != 0 || read(display->nfd, &event, sizeof(event)) != -1 || errno != EAGAIN)
    {
        return fail("event-drained");
    }
    printf(
        "OK_DISPLAY_CLIENT scope=hardware display=%d device=%s mode=%ux%u present=pass vblank=pass event=pass "
        "blocking_read=pass poll=pass sequence=%lu\n",
        index,
        info->name,
        (unsigned)width,
        (unsigned)height,
        (unsigned long)first
    );
    return 0;
}

/* With more than one mode: switch to the second, take MODE_CHANGED, draw the
 * pattern into a buffer of the new size and present it. */
static int switch_mode(int index, struct display* display)
{
    if (display->info.mode_count < 2)
    {
        return 0;
    }
    int delay = 25;
    while (ioctl(display->fd, OK_DISPLAY_IOC_SET_MODE, 1UL) != 0)
    {
        if (!display_retry(&delay))
        {
            return fail("set-mode");
        }
    }
    struct ok_display_event event;
    memset(&event, 0, sizeof(event));
    if (read(display->nfd, &event, sizeof(event)) != (ssize_t)sizeof(event)
        || event.type != OK_DISPLAY_EVENT_MODE_CHANGED || event.data != 1)
    {
        return fail("mode-changed-event");
    }
    struct ok_display_info info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (ioctl(display->fd, OK_DISPLAY_IOC_GET_INFO, &info) != 0 || info.active_mode != 1)
    {
        return fail("mode-info");
    }
    const uint32_t width = info.modes[1].width, height = info.modes[1].height;
    struct ok_display_buffer_request buffer;
    memset(&buffer, 0, sizeof(buffer));
    buffer.size = sizeof(buffer);
    buffer.width = width;
    buffer.height = height;
    buffer.format = OK_DISPLAY_FORMAT_XRGB8888;
    if (ioctl(display->fd, OK_DISPLAY_IOC_CREATE_BUFFER, &buffer) != 0)
    {
        return fail("mode-buffer");
    }
    uint32_t* pixels =
        mmap(0, (size_t)buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED, display->fd, (off_t)buffer.offset);
    if (pixels == MAP_FAILED)
    {
        return fail("mode-mmap");
    }
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            pixels[(size_t)y * (buffer.pitch / 4) + x] = pattern(x, y, width, height);
        }
    }
    struct ok_display_present request = {sizeof(request), buffer.handle, OK_DISPLAY_PRESENT_WAIT_VBLANK, 0, 0};
    if (display_present(display->fd, &request) != 0)
    {
        return fail("mode-present");
    }
    display->buffer = buffer; /* Later presents (the revocation wait) use it. */
    printf(
        "OK_DISPLAY_CLIENT scope=hardware display=%d device=%s mode_set=pass modes=%u mode=%ux%u\n",
        index,
        info.name,
        (unsigned)info.mode_count,
        (unsigned)width,
        (unsigned)height
    );
    return 0;
}

/* The child holds no lease: every privileged request must be refused. */
static int isolation(int seat, struct display* display)
{
    pid_t child = fork();
    if (child < 0)
    {
        return fail("fork");
    }
    if (child == 0)
    {
        struct ok_seat_lease lease = {sizeof(lease), OK_SEAT_UAPI_VERSION, 0, 0, 0};
        int code = 0;
        if (ioctl(seat, OK_SEAT_IOC_ACQUIRE, &lease) != -1 || errno != EBUSY)
        {
            code |= 1;
        }
        struct ok_display_present request = {sizeof(request), display->buffer.handle, 0, 0, 0};
        if (ioctl(display->fd, OK_DISPLAY_IOC_PRESENT, &request) != -1 || errno != EACCES)
        {
            code |= 2;
        }
        void* stolen =
            mmap(0, (size_t)display->buffer.length, PROT_READ, MAP_SHARED, display->fd, (off_t)display->buffer.offset);
        if (stolen != MAP_FAILED || errno != EACCES)
        {
            code |= 4;
        }
        struct pollfd watch = {display->fd, POLLIN, 0};
        if (poll(&watch, 1, 0) != 1 || !(watch.revents & POLLERR))
        {
            code |= 8;
        }
        _Exit(code);
    }
    int status = 0;
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status))
    {
        return fail("isolation-child");
    }
    const int code = WEXITSTATUS(status);
    printf(
        "OK_SEAT_CLIENT isolation=%s lease_busy=%s present_refused=%s map_refused=%s poll_refused=%s\n",
        code ? "fail" : "pass",
        code & 1 ? "fail" : "pass",
        code & 2 ? "fail" : "pass",
        code & 4 ? "fail" : "pass",
        code & 8 ? "fail" : "pass"
    );
    return code ? 1 : 0;
}

struct input
{
    int fd;
    int done;
    struct ok_input_device_info info;
};

/* Returns 1 when `events` completed the device (a key press for a keyboard,
 * a motion for a pointing device). */
static int consume(struct input* device, const struct ok_input_event* events, size_t count, int blocking)
{
    const int pointer = (device->info.capabilities >> OK_INPUT_TYPE_REL) & 1;
    for (size_t at = 0; at < count; ++at)
    {
        const struct ok_input_event* event = &events[at];
        if ((!pointer && event->type == OK_INPUT_TYPE_KEY && event->value == OK_INPUT_KEY_PRESSED)
            || (pointer && event->type == OK_INPUT_TYPE_REL))
        {
            printf(
                "OK_INPUT_CLIENT scope=hardware device=%s type=%u code=%u value=%d input=pass blocking=%d\n",
                device->info.name,
                (unsigned)event->type,
                (unsigned)event->code,
                (int)event->value,
                blocking
            );
            device->done = 1;
            return 1;
        }
    }
    return 0;
}

static int read_input(long wait_ms, int blocking_keyboard)
{
    if (wait_ms < 0)
    {
        wait_ms = 0;
    }
    char paths[MAX_INPUTS][24];
    for (int index = 0; index < MAX_INPUTS; ++index)
    {
        memcpy(paths[index], "/dev/input/event", 16);
        paths[index][16] = (char)('0' + index);
        paths[index][17] = '\0';
    }
    struct input inputs[MAX_INPUTS];
    int count = 0, keyboard = -1;
    for (int index = 0; index < MAX_INPUTS; ++index)
    {
        inputs[index].fd = open(paths[index], O_RDONLY);
        inputs[index].done = 0;
        if (inputs[index].fd < 0)
        {
            continue;
        }
        memset(&inputs[index].info, 0, sizeof(inputs[index].info));
        inputs[index].info.size = sizeof(inputs[index].info);
        if (ioctl(inputs[index].fd, OK_INPUT_IOC_GET_INFO, &inputs[index].info) != 0)
        {
            return fail("input-info");
        }
        /* This probe drives only keyboards and relative pointers. A tablet
         * node may be reserved for a later hotplug. */
        if (inputs[index].info.capabilities & (1u << OK_INPUT_TYPE_ABS))
        {
            close(inputs[index].fd);
            inputs[index].fd = -1;
            continue;
        }
        printf(
            "OK_INPUT_CLIENT device=%s node=%s capabilities=0x%x\n",
            inputs[index].info.name,
            paths[index],
            (unsigned)inputs[index].info.capabilities
        );
        if (blocking_keyboard && strcmp(inputs[index].info.name, "virtio-input0") == 0
            && (inputs[index].info.capabilities & (1u << OK_INPUT_TYPE_KEY))
            && !(inputs[index].info.capabilities & (1u << OK_INPUT_TYPE_REL)))
        {
            keyboard = index;
        }
        ++count;
    }
    printf("OK_INPUT_CLIENT ready devices=%d\n", count);
    if (!count)
    {
        return 0;
    }
    struct ok_input_event events[16];
    while (keyboard >= 0 && !inputs[keyboard].done)
    {
        ssize_t got = read(inputs[keyboard].fd, events, sizeof(events));
        if (got < 0)
        {
            return fail("input-blocking-read");
        }
        consume(&inputs[keyboard], events, (size_t)got / sizeof(events[0]), 1);
    }
    int remaining = count - (keyboard >= 0);
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    long left = wait_ms;
    while (remaining)
    {
        struct pollfd watch[MAX_INPUTS];
        int map[MAX_INPUTS], watched = 0;
        for (int index = 0; index < MAX_INPUTS; ++index)
        {
            if (inputs[index].fd >= 0 && !inputs[index].done)
            {
                watch[watched] = (struct pollfd){inputs[index].fd, POLLIN, 0};
                map[watched++] = index;
            }
        }
        int ready = poll(watch, (nfds_t)watched, left < 200 ? (int)left : 200);
        if (ready < 0)
        {
            return fail("input-poll");
        }
        for (int at = 0; at < watched && ready > 0; ++at)
        {
            if (!(watch[at].revents & POLLIN))
            {
                continue;
            }
            ssize_t got = read(inputs[map[at]].fd, events, sizeof(events));
            if (got < 0)
            {
                return fail("input-read");
            }
            remaining -= consume(&inputs[map[at]], events, (size_t)got / sizeof(events[0]), 0);
        }
        clock_gettime(CLOCK_MONOTONIC, &now);
        left = wait_ms - ((now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000);
        if (remaining && left <= 0)
        {
            for (int index = 0; index < MAX_INPUTS; ++index)
            {
                if (inputs[index].fd >= 0 && !inputs[index].done)
                {
                    printf("OK_INPUT_CLIENT device=%s input=timeout\n", inputs[index].info.name);
                }
            }
            return 0;
        }
    }
    return 0;
}

static long elapsed_ms(const struct timespec* start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long)(now.tv_sec - start->tv_sec) * 1000 + (now.tv_nsec - start->tv_nsec) / 1000000;
}

static size_t append_number(char* out, size_t used, unsigned value)
{
    char digits[12];
    int count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
    } while ((value /= 10) != 0);
    while (count)
    {
        out[used++] = digits[--count];
    }
    return used;
}

static void spin_us(long microseconds)
{
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    do
    {
        clock_gettime(CLOCK_MONOTONIC, &now);
    } while ((now.tv_sec - start.tv_sec) * 1000000L + (now.tv_nsec - start.tv_nsec) / 1000 < microseconds);
}

#define BURST_READ_MAX 512

static int input_burst(int wanted, long busy_us, long wait_ms, int read_events)
{
    char path[24];
    struct input inputs[MAX_INPUTS];
    int count = 0;
    for (int index = 0; index < MAX_INPUTS; ++index)
    {
        memcpy(path, "/dev/input/event", 16);
        path[16] = (char)('0' + index);
        path[17] = '\0';
        inputs[index].fd = open(path, O_RDONLY | O_NONBLOCK);
        if (inputs[index].fd < 0)
        {
            continue;
        }
        memset(&inputs[index].info, 0, sizeof(inputs[index].info));
        inputs[index].info.size = sizeof(inputs[index].info);
        if (ioctl(inputs[index].fd, OK_INPUT_IOC_GET_INFO, &inputs[index].info) != 0)
        {
            return fail("input-info");
        }
        if (!((inputs[index].info.capabilities >> OK_INPUT_TYPE_KEY) & 1)
            || ((inputs[index].info.capabilities >> OK_INPUT_TYPE_REL) & 1))
        {
            close(inputs[index].fd);
            inputs[index].fd = -1;
            continue;
        }
        ++count;
    }
    printf("OK_INPUT_BURST ready devices=%d\n", count);
    static char sequence[8192];
    size_t used = 0;
    int keys = 0, source = -1, loss_source = -1;
    unsigned recovery[MAX_INPUTS] = {0};
    uint32_t lost[MAX_INPUTS] = {0};
    long max_read = 0;
    static struct ok_input_event events[BURST_READ_MAX];
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    while (keys < wanted && elapsed_ms(&start) < wait_ms)
    {
        struct pollfd watch[MAX_INPUTS];
        int map[MAX_INPUTS], watched = 0;
        for (int index = 0; index < MAX_INPUTS; ++index)
        {
            if (inputs[index].fd >= 0)
            {
                watch[watched] = (struct pollfd){inputs[index].fd, POLLIN, 0};
                map[watched++] = index;
            }
        }
        if (poll(watch, (nfds_t)watched, 200) < 0)
        {
            return fail("burst-poll");
        }
        for (int at = 0; at < watched; ++at)
        {
            if (!(watch[at].revents & POLLIN))
            {
                continue;
            }
            ssize_t got = read(inputs[map[at]].fd, events, (size_t)read_events * sizeof(events[0]));
            if (got < 0 && errno != EAGAIN)
            {
                return fail("burst-read");
            }
            if (got / (ssize_t)sizeof(events[0]) > max_read)
            {
                max_read = (long)(got / (ssize_t)sizeof(events[0]));
            }
            for (ssize_t item = 0; item < got / (ssize_t)sizeof(events[0]); ++item)
            {
                if (events[item].type == OK_INPUT_TYPE_SYN && events[item].code == OS_INPUT_SYN_DROPPED)
                {
                    loss_source = map[at];
                    lost[map[at]] = (uint32_t)events[item].value;
                }
                if (events[item].type != OK_INPUT_TYPE_KEY)
                {
                    continue;
                }
                const unsigned code = events[item].code;
                const int value = events[item].value;
                if (!value && (code == 29 || code == 97 || code == 56 || code == 100))
                {
                    loss_source = map[at];
                    ++recovery[map[at]];
                    continue;
                }
                /* Only QWERTY letter rows belong to this workload. */
                if (!((code >= 16 && code <= 25) || (code >= 30 && code <= 38) || (code >= 44 && code <= 50))
                    || (value != 0 && value != 1))
                {
                    continue;
                }
                if (source < 0)
                {
                    source = map[at];
                }
                if (map[at] != source || keys >= wanted)
                {
                    continue;
                }
                char record[20];
                size_t length = 0;
                if (keys)
                {
                    record[length++] = ',';
                }
                length = append_number(record, length, events[item].code);
                record[length++] = ':';
                length = append_number(record, length, (unsigned)events[item].value);
                if (length >= sizeof(sequence) - used)
                {
                    return fail("burst-truncated");
                }
                memcpy(sequence + used, record, length);
                used += length;
                sequence[used] = '\0';
                ++keys;
            }
            if (got > 0 && busy_us > 0)
            {
                spin_us(busy_us);
            }
        }
    }
    struct ok_input_device_info info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (source < 0)
    {
        source = loss_source;
    }
    if (source >= 0 && ioctl(inputs[source].fd, OK_INPUT_IOC_GET_INFO, &info) != 0)
    {
        return fail("burst-info");
    }
    printf(
        "OK_INPUT_BURST keys=%d device=%s sequence=%s dropped=%u driver_dropped=%u queued=%u elapsed_ms=%ld "
        "max_read=%ld recovery=%u\n",
        keys,
        source >= 0 ? info.name : "-",
        used ? sequence : "-",
        (unsigned)info.dropped,
        source >= 0 ? (unsigned)lost[source] : 0,
        (unsigned)info.queued,
        elapsed_ms(&start),
        max_read,
        source >= 0 ? recovery[source] : 0
    );
    for (int index = 0; index < MAX_INPUTS; ++index)
    {
        if (inputs[index].fd >= 0)
        {
            close(inputs[index].fd);
        }
    }
    return 0;
}

static int await_revocation(int seat, struct display* display)
{
    uint64_t sequence = 0;
    if (present(display, 0, &sequence) != 0)
    {
        return fail("present-before-revoke");
    }
    printf("OK_SEAT_CLIENT waiting_revoke\n");
    struct ok_display_event event;
    for (;;)
    {
        memset(&event, 0, sizeof(event));
        if (read(display->fd, &event, sizeof(event)) != (ssize_t)sizeof(event))
        {
            return fail("revoke-read");
        }
        if (event.type == OK_DISPLAY_EVENT_LEASE_REVOKED)
        {
            break;
        }
    }
    struct ok_display_present request = {sizeof(request), display->buffer.handle, 0, 0, 0};
    const int refused = ioctl(display->fd, OK_DISPLAY_IOC_PRESENT, &request) == -1 && errno == EACCES;
    const int released = ioctl(seat, OK_SEAT_IOC_RELEASE, 0) == -1 && errno == EACCES;
    printf(
        "OK_SEAT_CLIENT revoked=%s event=lease_revoked present_refused=%s\n",
        refused && released ? "pass" : "fail",
        refused ? "pass" : "fail"
    );
    return refused && released ? 0 : 1;
}

int main(int argc, char** argv)
{
    long wait_ms = 15000, busy_us = 0;
    int revoke = 1, burst = 0, read_events = 16, blocking_keyboard = 0;
    for (int index = 1; index < argc; ++index)
    {
        if (strncmp(argv[index], "--input-burst=", 14) == 0)
        {
            burst = atoi(argv[index] + 14);
        }
        if (strncmp(argv[index], "--input-busy-us=", 16) == 0)
        {
            busy_us = atoi(argv[index] + 16);
        }
        if (strncmp(argv[index], "--input-wait-ms=", 16) == 0)
        {
            wait_ms = atoi(argv[index] + 16);
        }
        if (strncmp(argv[index], "--input-read-events=", 20) == 0)
        {
            read_events = atoi(argv[index] + 20);
        }
        if (strcmp(argv[index], "--blocking-virtio-keyboard") == 0)
        {
            blocking_keyboard = 1;
        }
        if (strcmp(argv[index], "--no-revoke") == 0)
        {
            revoke = 0;
        }
    }

    int seat = open("/dev/seat0", O_RDWR);
    if (seat < 0)
    {
        printf("OK_SEAT_CLIENT seat=absent errno=%d\n", errno);
        return 1;
    }
    struct ok_seat_lease lease = {sizeof(lease), OK_SEAT_UAPI_VERSION, 0, 0, 0};
    if (ioctl(seat, OK_SEAT_IOC_ACQUIRE, &lease) != 0)
    {
        return fail("acquire");
    }
    printf("OK_SEAT_CLIENT lease=pass generation=%lu\n", (unsigned long)lease.generation);
    if (burst > 0)
    {
        if (read_events < 1 || read_events > BURST_READ_MAX)
        {
            return fail("input-read-events");
        }
        if (input_burst(burst, busy_us, wait_ms, read_events) != 0)
        {
            return 1;
        }
        if (ioctl(seat, OK_SEAT_IOC_RELEASE, 0) != 0)
        {
            return fail("release");
        }
        printf("OK_SEAT_CLIENT release=pass\n");
        return 0;
    }

    static const char* paths[MAX_DISPLAYS] = {"/dev/display0", "/dev/display1", "/dev/display2", "/dev/display3"};
    struct display displays[MAX_DISPLAYS];
    int shown = 0, first = -1;
    for (int index = 0; index < MAX_DISPLAYS; ++index)
    {
        displays[index].fd = open(paths[index], O_RDWR);
        if (displays[index].fd < 0)
        {
            continue;
        }
        displays[index].nfd = open(paths[index], O_RDWR | O_NONBLOCK);
        if (displays[index].nfd < 0)
        {
            return fail("open-nonblocking");
        }
        if (show(index, &displays[index]) != 0)
        {
            return 1;
        }
        if (first < 0)
        {
            first = index;
            if (isolation(seat, &displays[index]) != 0)
            {
                return 1;
            }
        }
        if (switch_mode(index, &displays[index]) != 0)
        {
            return 1;
        }
        ++shown;
    }
    printf("OK_SEAT_CLIENT displays=%d\n", shown);
    if (read_input(wait_ms, blocking_keyboard) != 0)
    {
        return 1;
    }
    if (revoke && first >= 0)
    {
        return await_revocation(seat, &displays[first]);
    }
    if (ioctl(seat, OK_SEAT_IOC_RELEASE, 0) != 0)
    {
        return fail("release");
    }
    printf("OK_SEAT_CLIENT release=pass\n");
    return 0;
}
