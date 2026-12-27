/*
 * The compositor's seat backend on the kernel seat0 UAPI (ok/uapi/display.h,
 * ok/uapi/input.h; kernel docs/modules/display-input.md), from the Linux
 * personality: the lease on /dev/seat0, one /dev/displayN with a dumb buffer
 * the compositor composes into, and every /dev/input/eventN. Presents carry a
 * vblank event; the display descriptor's events (vblank, lease revoked) and
 * the input descriptors are sources of the compositor's wl_event_loop.
 */
#define _GNU_SOURCE
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include "compositor.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static struct
{
    int seat_fd, display_fd;
    char display_node[24];
    struct ok_display_buffer_request scanout;
    uint64_t pending_sequence;
    int input_fds[OK_INPUT_MAX_DEVICES];
    uint32_t capabilities[OK_INPUT_MAX_DEVICES];
    uint32_t dropped[OK_INPUT_MAX_DEVICES];
    char nodes[OK_INPUT_MAX_DEVICES][24];
    /* On the loop only while the lease is held: without it the nodes poll as
     * errors, which a level-triggered loop would spin on. */
    struct wl_event_source* sources[1 + OK_INPUT_MAX_DEVICES];
    unsigned inputs, source_count;
    int leased, revoked;
} seat0 = {.seat_fd = -1, .display_fd = -1};

static int fail(const char* step)
{
    comp_log("OK_COMPOSITOR fail=%s errno=%d\n", step, errno);
    return -1;
}

static int display_event(int fd, uint32_t mask, void* data)
{
    struct comp_server* server = data;
    (void)mask;
    for (;;)
    {
        struct ok_display_event event;
        memset(&event, 0, sizeof(event));
        ssize_t count = read(fd, &event, sizeof(event));
        if (count < 0)
        {
            if (errno == EAGAIN || errno == EINTR)
            {
                return 0;
            }
            if (errno == EACCES && seat0.revoked)
            {
                return 0;
            }
            fail("display-read");
            server->quit = 1;
            return 0;
        }
        if (count != (ssize_t)sizeof(event))
        {
            return 0;
        }
        if (event.type == OK_DISPLAY_EVENT_LEASE_REVOKED)
        {
            seat0.revoked = 1;
            comp_revoked(server);
            return 0;
        }
        if (event.type == OK_DISPLAY_EVENT_VBLANK && server->present_pending
            && event.sequence >= seat0.pending_sequence)
        {
            comp_frame_presented(server, event.sequence, (uint32_t)(event.timestamp_ns / 1000000u));
        }
    }
}

static int check_drops(struct comp_server* server, unsigned device, int fd)
{
    struct ok_input_device_info info = {.size = sizeof(info)};
    if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0)
    {
        comp_seat_input_lost(server, device);
        return -1;
    }
    if (seat0.dropped[device] == info.dropped)
    {
        return 0;
    }
    seat0.dropped[device] = info.dropped;
    comp_seat_input_lost(server, device);
    return 1;
}

static int input_event(int fd, uint32_t mask, void* data)
{
    struct comp_server* server = data;
    (void)mask;
    unsigned device = 0;
    while (device < seat0.inputs && seat0.input_fds[device] != fd)
    {
        ++device;
    }
    if (device == seat0.inputs || check_drops(server, device, fd) < 0)
    {
        return 0;
    }
    for (;;)
    {
        struct ok_input_event events[16];
        ssize_t count = read(fd, events, sizeof(events));
        if (count <= 0)
        {
            return 0;
        }
        /* A loss racing read can fall on either side of this batch. */
        int lost = check_drops(server, device, fd);
        if (lost < 0)
        {
            return 0;
        }
        if (lost)
        {
            continue;
        }
        for (size_t index = 0; index < (size_t)count / sizeof(events[0]); ++index)
        {
            comp_seat_input(
                server,
                device,
                events[index].type,
                events[index].code,
                events[index].value,
                events[index].timestamp_ns
            );
        }
    }
}

/* The X and Y ranges of an absolute device; an axis without one is ignored. */
static void read_axes(struct comp_server* server, unsigned device, int fd)
{
    for (uint32_t code = 0; code < 2; ++code)
    {
        struct ok_input_axis_info axis;
        memset(&axis, 0, sizeof(axis));
        axis.size = sizeof(axis);
        axis.axis = code == 0 ? OK_INPUT_ABS_X : OK_INPUT_ABS_Y;
        if (ioctl(fd, OK_INPUT_IOC_GET_AXIS, &axis) != 0)
        {
            comp_log(
                "OK_COMPOSITOR axis device=%s code=%u state=unknown errno=%d\n",
                server->device_names[device],
                code,
                errno
            );
            continue;
        }
        server->device_axes[device][code].minimum = axis.minimum;
        server->device_axes[device][code].maximum = axis.maximum;
        comp_log(
            "OK_COMPOSITOR axis device=%s code=%u minimum=%d maximum=%d\n",
            server->device_names[device],
            code,
            axis.minimum,
            axis.maximum
        );
    }
}

static int open_display(struct comp_server* server)
{
    for (unsigned index = 0; index < OK_DISPLAY_MAX_DEVICES; ++index)
    {
        char node[24];
        snprintf(node, sizeof(node), "/dev/display%u", index);
        int fd = open(node, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
        {
            continue;
        }
        struct ok_display_info info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (ioctl(fd, OK_DISPLAY_IOC_GET_INFO, &info) != 0 || info.version != OK_DISPLAY_UAPI_VERSION
            || info.mode_count < 1)
        {
            close(fd);
            continue;
        }
        info.name[OK_DISPLAY_NAME_CAPACITY - 1] = '\0';
        if (server->requested_display && strcmp(server->requested_display, info.name))
        {
            close(fd);
            continue;
        }
        const struct ok_display_mode* mode = &info.modes[info.active_mode];
        memset(&seat0.scanout, 0, sizeof(seat0.scanout));
        seat0.scanout.size = sizeof(seat0.scanout);
        seat0.scanout.width = mode->width;
        seat0.scanout.height = mode->height;
        seat0.scanout.format = OK_DISPLAY_FORMAT_XRGB8888;
        if (ioctl(fd, OK_DISPLAY_IOC_CREATE_BUFFER, &seat0.scanout) != 0)
        {
            return fail("create-buffer");
        }
        void* pixels = mmap(
            NULL,
            (size_t)seat0.scanout.length,
            PROT_READ | PROT_WRITE,
            MAP_SHARED,
            fd,
            (off_t)seat0.scanout.offset
        );
        if (pixels == MAP_FAILED)
        {
            return fail("map-buffer");
        }
        seat0.display_fd = fd;
        snprintf(seat0.display_node, sizeof(seat0.display_node), "%s", node);
        snprintf(server->output_name, sizeof(server->output_name), "%s", info.name);
        server->width = mode->width;
        server->height = mode->height;
        server->refresh_mhz = mode->refresh_mhz;
        server->pitch = seat0.scanout.pitch;
        server->frame_pixels = pixels;
        return 0;
    }
    errno = ENODEV;
    return fail(server->requested_display ? "display-not-found" : "no-display");
}

int backend_open(struct comp_server* server)
{
    seat0.seat_fd = open("/dev/seat0", O_RDWR | O_CLOEXEC);
    if (seat0.seat_fd < 0)
    {
        return fail("open-seat");
    }
    if (open_display(server) != 0)
    {
        return -1;
    }
    for (unsigned index = 0; index < OK_INPUT_MAX_DEVICES && seat0.inputs < COMP_MAX_DEVICES; ++index)
    {
        char node[24];
        snprintf(node, sizeof(node), "/dev/input/event%u", index);
        int fd = open(node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
        {
            continue;
        }
        struct ok_input_device_info info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0 || info.version != OK_INPUT_UAPI_VERSION)
        {
            close(fd);
            continue;
        }
        info.name[OK_INPUT_DEVICE_NAME_CAPACITY - 1] = '\0';
        snprintf(server->device_names[seat0.inputs], sizeof(server->device_names[0]), "%s", info.name);
        if (info.capabilities & (1u << OK_INPUT_TYPE_ABS))
        {
            read_axes(server, seat0.inputs, fd);
        }
        memcpy(seat0.nodes[seat0.inputs], node, sizeof(node));
        seat0.capabilities[seat0.inputs] = info.capabilities;
        seat0.dropped[seat0.inputs] = info.dropped;
        seat0.input_fds[seat0.inputs++] = fd;
    }
    server->device_count = seat0.inputs;
    for (unsigned index = 0; index < seat0.inputs; ++index)
    {
        comp_log(
            "OK_COMPOSITOR input index=%u device=%s node=%s capabilities=0x%08x\n",
            index,
            server->device_names[index],
            seat0.nodes[index],
            seat0.capabilities[index]
        );
    }
    return 0;
}

int backend_acquire(struct comp_server* server)
{
    struct ok_seat_lease lease;
    memset(&lease, 0, sizeof(lease));
    lease.size = sizeof(lease);
    lease.version = OK_SEAT_UAPI_VERSION;
    if (ioctl(seat0.seat_fd, OK_SEAT_IOC_ACQUIRE, &lease) != 0)
    {
        return -1;
    }
    seat0.leased = 1;
    server->lease_generation = lease.generation;
    struct wl_event_source* source =
        wl_event_loop_add_fd(server->loop, seat0.display_fd, WL_EVENT_READABLE, display_event, server);
    if (source)
    {
        seat0.sources[seat0.source_count++] = source;
    }
    for (unsigned index = 0; source && index < seat0.inputs; ++index)
    {
        source = wl_event_loop_add_fd(server->loop, seat0.input_fds[index], WL_EVENT_READABLE, input_event, server);
        if (source)
        {
            seat0.sources[seat0.source_count++] = source;
        }
    }
    if (!source)
    {
        int error = errno;
        backend_release(server);
        errno = error;
        return -1;
    }
    comp_log(
        "OK_COMPOSITOR seat lease=pass generation=%llu display=%s node=%s mode=%ux%u pitch=%u refresh_mhz=%u "
        "inputs=%u\n",
        (unsigned long long)lease.generation,
        server->output_name,
        seat0.display_node,
        server->width,
        server->height,
        server->pitch,
        server->refresh_mhz,
        seat0.inputs
    );
    return 0;
}

int backend_present(struct comp_server* server)
{
    struct ok_display_present request;
    memset(&request, 0, sizeof(request));
    request.size = sizeof(request);
    request.handle = seat0.scanout.handle;
    request.flags = OK_DISPLAY_PRESENT_EVENT;
    if (ioctl(seat0.display_fd, OK_DISPLAY_IOC_PRESENT, &request) != 0)
    {
        if (errno == EACCES)
        {
            return 0; /* revoked: the event that says so is queued */
        }
        return -1;
    }
    seat0.pending_sequence = request.sequence;
    return 0;
}

void backend_release(struct comp_server* server)
{
    for (unsigned index = 0; index < seat0.source_count; ++index)
    {
        wl_event_source_remove(seat0.sources[index]);
    }
    seat0.source_count = 0;
    if (!seat0.leased)
    {
        return;
    }
    seat0.leased = 0;
    if (server->revoked || seat0.revoked)
    {
        seat0.revoked = 0;
        comp_log("OK_COMPOSITOR release=revoked presents=%u\n", server->presents);
        return;
    }
    const int released = ioctl(seat0.seat_fd, OK_SEAT_IOC_RELEASE, 0) == 0;
    comp_log("OK_COMPOSITOR release=%s presents=%u\n", released ? "pass" : "fail", server->presents);
}

void backend_close(struct comp_server* server)
{
    backend_release(server);
    close(seat0.display_fd);
    for (unsigned index = 0; index < seat0.inputs; ++index)
    {
        close(seat0.input_fds[index]);
    }
    close(seat0.seat_fd);
}
