/*
 * seatprobe: the minimal seat0 client of WT2.6. It takes the seat lease, and
 * on every display allocates a dumb buffer, maps it, draws a test pattern,
 * presents it, waits for the flip's vblank and reads the vblank event. A
 * forked child, which does not hold the lease, must be refused the lease,
 * presenting and the parent's buffer. It then reads every input device until
 * each has delivered a key press (or --input-wait-ms passes) and releases the
 * lease.
 *
 * Markers (scripts/test_display_input.py reads them):
 *   OK_SEAT_CLIENT lease=pass generation=G
 *   OK_DISPLAY_CLIENT scope=hardware display=N device=NAME mode=WxH present=pass vblank=pass event=pass sequence=S
 *   OK_SEAT_CLIENT isolation=pass lease_busy=pass present_refused=pass map_refused=pass
 *   OK_INPUT_CLIENT ready devices=N
 *   OK_INPUT_CLIENT scope=hardware device=NAME type=1 code=C value=1 input=pass   (per device; or
 *   OK_INPUT_CLIENT device=NAME input=timeout)
 *   OK_SEAT_CLIENT release=pass
 */
#include <errno.h>
#include <fcntl.h>
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_DISPLAYS OK_DISPLAY_MAX_DEVICES
#define MAX_INPUTS OK_INPUT_MAX_DEVICES

/* The pattern: four quadrants framed by a white border. The harness compares
 * the quadrant centres of a QEMU screendump with these colours. */
static uint32_t pattern(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    if (x < 4 || y < 4 || x + 4 >= width || y + 4 >= height)
        return 0x00ffffffu;
    if (y < height / 2)
        return x < width / 2 ? 0x00ff0000u : 0x0000ff00u;
    return x < width / 2 ? 0x000000ffu : 0x00ffff00u;
}

static int fail(const char *what)
{
    printf("OK_SEAT_CLIENT fail=%s errno=%d\n", what, errno);
    return 1;
}

struct display {
    int fd;
    struct ok_display_info info;
    struct ok_display_buffer_request buffer;
    uint32_t *pixels;
};

static int show(int index, struct display *display)
{
    struct ok_display_info *info = &display->info;
    memset(info, 0, sizeof(*info));
    info->size = sizeof(*info);
    if (ioctl(display->fd, OK_DISPLAY_IOC_GET_INFO, info) != 0)
        return fail("get-info");
    if (info->version != OK_DISPLAY_UAPI_VERSION || info->mode_count < 1)
        return fail("info-version");
    const uint32_t width = info->modes[info->active_mode].width;
    const uint32_t height = info->modes[info->active_mode].height;

    struct ok_display_buffer_request *buffer = &display->buffer;
    memset(buffer, 0, sizeof(*buffer));
    buffer->size = sizeof(*buffer);
    buffer->width = width;
    buffer->height = height;
    buffer->format = OK_DISPLAY_FORMAT_XRGB8888;
    if (ioctl(display->fd, OK_DISPLAY_IOC_CREATE_BUFFER, buffer) != 0)
        return fail("create-buffer");
    void *mapped = mmap(0, (size_t)buffer->length, PROT_READ | PROT_WRITE, MAP_SHARED, display->fd,
                        (off_t)buffer->offset);
    if (mapped == MAP_FAILED)
        return fail("mmap");
    display->pixels = mapped;
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
            display->pixels[(size_t)y * (buffer->pitch / 4) + x] = pattern(x, y, width, height);

    struct ok_display_present present = {sizeof(present), buffer->handle,
                                         OK_DISPLAY_PRESENT_WAIT_VBLANK | OK_DISPLAY_PRESENT_EVENT, 0, 0};
    if (ioctl(display->fd, OK_DISPLAY_IOC_PRESENT, &present) != 0)
        return fail("present");
    /* The present blocked until the flip's vblank: its event is due now. */
    struct ok_display_event event;
    memset(&event, 0, sizeof(event));
    ssize_t got = read(display->fd, &event, sizeof(event));
    if (got != (ssize_t)sizeof(event) || event.type != OK_DISPLAY_EVENT_VBLANK || event.sequence != present.sequence ||
        event.data != buffer->handle)
        return fail("vblank-event");
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    /* An explicit wait for the following vblank, then no event is pending. */
    struct ok_display_vblank wait = {sizeof(wait), 0, 0, 0};
    if (ioctl(display->fd, OK_DISPLAY_IOC_WAIT_VBLANK, &wait) != 0 || wait.sequence <= present.sequence)
        return fail("wait-vblank");
    if (read(display->fd, &event, sizeof(event)) != -1 || errno != EAGAIN)
        return fail("event-drained");
    printf("OK_DISPLAY_CLIENT scope=hardware display=%d device=%s mode=%ux%u present=pass vblank=pass event=pass "
           "sequence=%lu\n",
           index, info->name, (unsigned)width, (unsigned)height, (unsigned long)present.sequence);
    return 0;
}

/* The child holds no lease: every privileged request must be refused. */
static int isolation(int seat, struct display *display)
{
    pid_t child = fork();
    if (child < 0)
        return fail("fork");
    if (child == 0) {
        struct ok_seat_lease lease = {sizeof(lease), OK_SEAT_UAPI_VERSION, 0, 0, 0};
        int code = 0;
        if (ioctl(seat, OK_SEAT_IOC_ACQUIRE, &lease) != -1 || errno != EBUSY)
            code |= 1;
        struct ok_display_present present = {sizeof(present), display->buffer.handle, 0, 0, 0};
        if (ioctl(display->fd, OK_DISPLAY_IOC_PRESENT, &present) != -1 || errno != EACCES)
            code |= 2;
        void *stolen = mmap(0, (size_t)display->buffer.length, PROT_READ, MAP_SHARED, display->fd,
                            (off_t)display->buffer.offset);
        if (stolen != MAP_FAILED || errno != EACCES)
            code |= 4;
        _Exit(code);
    }
    int status = 0;
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status))
        return fail("isolation-child");
    const int code = WEXITSTATUS(status);
    printf("OK_SEAT_CLIENT isolation=%s lease_busy=%s present_refused=%s map_refused=%s\n", code ? "fail" : "pass",
           code & 1 ? "fail" : "pass", code & 2 ? "fail" : "pass", code & 4 ? "fail" : "pass");
    return code ? 1 : 0;
}

static int read_input(long wait_ms)
{
    static const char *paths[MAX_INPUTS] = {"/dev/input/event0", "/dev/input/event1", "/dev/input/event2",
                                             "/dev/input/event3"};
    int fds[MAX_INPUTS];
    struct ok_input_device_info infos[MAX_INPUTS];
    int count = 0;
    for (int index = 0; index < MAX_INPUTS; ++index) {
        fds[index] = open(paths[index], O_RDONLY);
        if (fds[index] < 0)
            continue;
        memset(&infos[index], 0, sizeof(infos[index]));
        infos[index].size = sizeof(infos[index]);
        if (ioctl(fds[index], OK_INPUT_IOC_GET_INFO, &infos[index]) != 0)
            return fail("input-info");
        printf("OK_INPUT_CLIENT device=%s node=%s capabilities=0x%x\n", infos[index].name, paths[index],
               (unsigned)infos[index].capabilities);
        ++count;
    }
    printf("OK_INPUT_CLIENT ready devices=%d\n", count);
    if (!count)
        return 0;
    struct timespec start, now, pause = {0, 5000000};
    int pressed[MAX_INPUTS] = {0, 0, 0, 0};
    int remaining = count;
    clock_gettime(CLOCK_MONOTONIC, &start);
    while (remaining) {
        for (int index = 0; index < MAX_INPUTS; ++index) {
            if (fds[index] < 0 || pressed[index])
                continue;
            struct ok_input_event events[16];
            ssize_t got = read(fds[index], events, sizeof(events));
            if (got < 0 && errno != EAGAIN)
                return fail("input-read");
            for (ssize_t at = 0; got > 0 && at < got / (ssize_t)sizeof(events[0]) && !pressed[index]; ++at)
                if (events[at].type == OK_INPUT_TYPE_KEY && events[at].value == OK_INPUT_KEY_PRESSED) {
                    printf("OK_INPUT_CLIENT scope=hardware device=%s type=%u code=%u value=%d input=pass\n",
                           infos[index].name, (unsigned)events[at].type, (unsigned)events[at].code,
                           (int)events[at].value);
                    pressed[index] = 1;
                    --remaining;
                }
        }
        if (!remaining)
            break;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000 >= wait_ms) {
            for (int index = 0; index < MAX_INPUTS; ++index)
                if (fds[index] >= 0 && !pressed[index])
                    printf("OK_INPUT_CLIENT device=%s input=timeout\n", infos[index].name);
            return 0;
        }
        nanosleep(&pause, 0);
    }
    return 0;
}

int main(int argc, char **argv)
{
    long wait_ms = 15000;
    for (int index = 1; index < argc; ++index)
        if (strncmp(argv[index], "--input-wait-ms=", 16) == 0)
            wait_ms = atoi(argv[index] + 16);

    int seat = open("/dev/seat0", O_RDWR);
    if (seat < 0) {
        printf("OK_SEAT_CLIENT seat=absent errno=%d\n", errno);
        return 1;
    }
    struct ok_seat_lease lease = {sizeof(lease), OK_SEAT_UAPI_VERSION, 0, 0, 0};
    if (ioctl(seat, OK_SEAT_IOC_ACQUIRE, &lease) != 0)
        return fail("acquire");
    printf("OK_SEAT_CLIENT lease=pass generation=%lu\n", (unsigned long)lease.generation);

    static const char *paths[MAX_DISPLAYS] = {"/dev/display0", "/dev/display1", "/dev/display2", "/dev/display3"};
    struct display displays[MAX_DISPLAYS];
    int shown = 0;
    for (int index = 0; index < MAX_DISPLAYS; ++index) {
        displays[index].fd = open(paths[index], O_RDWR);
        if (displays[index].fd < 0)
            continue;
        if (show(index, &displays[index]) != 0)
            return 1;
        if (!shown && isolation(seat, &displays[index]) != 0)
            return 1;
        ++shown;
    }
    printf("OK_SEAT_CLIENT displays=%d\n", shown);
    if (read_input(wait_ms) != 0)
        return 1;
    if (ioctl(seat, OK_SEAT_IOC_RELEASE, 0) != 0)
        return fail("release");
    printf("OK_SEAT_CLIENT release=pass\n");
    return 0;
}
