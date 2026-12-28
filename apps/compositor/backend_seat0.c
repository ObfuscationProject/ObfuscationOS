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
#include "../seat/scanout.h"
#include "compositor.h"
#include "input_dispatch.h"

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
    struct scanout scanout;
    uint64_t pending_sequence;
    int input_fds[OK_INPUT_MAX_DEVICES];
    struct input_losses lost[OK_INPUT_MAX_DEVICES];
    uint32_t capabilities[OK_INPUT_MAX_DEVICES];
    char nodes[OK_INPUT_MAX_DEVICES][24];
    /* On the loop only while the lease is held: without it the nodes poll as
     * errors, which a level-triggered loop would spin on. */
    struct wl_event_source* sources[1 + OK_INPUT_MAX_DEVICES];
    unsigned inputs, source_count;
    int leased, revoked, unmapped;
} seat0 = {.seat_fd = -1, .display_fd = -1};

static int fail(const char* step)
{
    comp_log("OK_COMPOSITOR fail=%s errno=%d\n", step, errno);
    return -1;
}

static int install(struct comp_server* server, const struct ok_display_info* info, uint32_t index)
{
    int fd = seat0.display_fd;
    seat0.unmapped = 0;
    if (seat0.scanout.pixels && seat0.scanout.index == index)
    {
        seat0.scanout.retry_restore = 0;
        return 0;
    }
    struct scanout next;
    if (scanout_map(fd, info, index, &next) != 0)
    {
        return -1;
    }
    if (comp_output_resize(
            server,
            next.buffer.width,
            next.buffer.height,
            next.buffer.pitch,
            info->modes[index].refresh_mhz,
            next.pixels
        )
        != 0)
    {
        scanout_drop(fd, &next);
        errno = ENOMEM;
        return -1;
    }
    scanout_drop(fd, &seat0.scanout);
    seat0.scanout = next;
    server->modes.active = index;
    return 0;
}

static int sync_mode(struct comp_server* server)
{
    struct ok_display_info info;
    if (scanout_info(seat0.display_fd, &info) != 0)
    {
        return -1;
    }
    if (!seat0.scanout.retry_restore && !install(server, &info, info.active_mode))
    {
        return 0;
    }
    if (seat0.scanout.pixels && (!scanout_restore(seat0.display_fd, &seat0.scanout) || seat0.scanout.retry_restore))
    {
        server->present_pending = 0;
        comp_damage_all(server);
        return 0;
    }
    for (uint32_t i = info.active_mode; i; --i)
    {
        if (!scanout_set(seat0.display_fd, i - 1) && !install(server, &info, i - 1))
        {
            comp_log("OK_COMPOSITOR fallback=%ux%u\n", server->width, server->height);
            return 0;
        }
    }
    return fail("display-buffer");
}

int backend_mode(struct comp_server* server, unsigned index)
{
    struct ok_display_info info;
    int fd = seat0.display_fd;
    if (!seat0.leased || scanout_info(fd, &info) != 0 || index >= info.mode_count)
    {
        return -1;
    }
    if (seat0.scanout.retry_restore && server->modes.trial.phase == display_trying)
    {
        errno = EAGAIN;
        return -1;
    }
    /* A refused SET_MODE leaves the pending presentation intact. */
    if (index != info.active_mode && scanout_set(fd, index) != 0)
    {
        return -1;
    }
    if (!install(server, &info, index))
    {
        return 0;
    }
    /* A trial owns the return. Never start a second rollback to the trial size. */
    if (server->modes.trial.phase != display_idle)
    {
        seat0.unmapped = 1;
        server->present_pending = 0;
        comp_damage_all(server);
        errno = ENOMEM;
        return display_unmapped;
    }
    /* A larger buffer can only be created after SET_MODE. */
    if (!scanout_restore(fd, &seat0.scanout) || seat0.scanout.retry_restore)
    {
        server->present_pending = 0;
        comp_damage_all(server);
    }
    else if (sync_mode(server) != 0)
    {
        server->quit = 1;
    }
    /* A mapping failure must not repeat this visible round trip on a timer. */
    errno = ENOMEM;
    return display_unmapped;
}

int backend_suggestion(struct comp_server* server)
{
    struct ok_display_info info;
    if (strcmp(server->output_name, "virtio-gpu0") || scanout_info(seat0.display_fd, &info) != 0)
    {
        return -1;
    }
    uint32_t index = scanout_hint(&info);
    return index ? (int)index : -1;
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
            if (errno == EACCES)
            {
                comp_revoked(server);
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
            comp_revoked(server);
            return 0;
        }
        if (event.type == OK_DISPLAY_EVENT_MODE_CHANGED)
        {
            if (seat0.unmapped)
            {
                continue;
            }
            unsigned previous = server->modes.active;
            if (sync_mode(server) != 0)
            {
                server->quit = 1;
                return 0;
            }
            if (previous != server->modes.active)
            {
                comp_modes_changed(server);
            }
        }
        if (event.type == OK_DISPLAY_EVENT_VBLANK && server->present_pending
            && event.sequence >= seat0.pending_sequence)
        {
            comp_frame_presented(server, event.sequence, (uint32_t)(event.timestamp_ns / 1000000u));
        }
    }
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
    if (device < seat0.inputs && server->lease_held)
    {
        dispatch_input(server, device, fd, &seat0.lost[device]);
    }
    return 0;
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
        if (scanout_info(fd, &info) != 0)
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
        seat0.display_fd = fd;
        snprintf(seat0.display_node, sizeof(seat0.display_node), "%s", node);
        snprintf(server->output_name, sizeof(server->output_name), "%s", info.name);
        server->modes.count = info.mode_count;
        server->modes.active = info.active_mode;
        server->modes.path = "/var/display/size";
        for (unsigned i = 0; i < info.mode_count; ++i)
        {
            server->modes.sizes[i].width = info.modes[i].width;
            server->modes.sizes[i].height = info.modes[i].height;
        }
        server->width = mode->width;
        server->height = mode->height;
        server->refresh_mhz = mode->refresh_mhz;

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
        seat0.lost[seat0.inputs].seat = info.dropped;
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
    /* The notice of a chord outlives its lease when RELEASE told us first. */
    struct ok_display_event stale;
    while (read(seat0.display_fd, &stale, sizeof(stale)) > 0)
    {
    }
    if (ioctl(seat0.seat_fd, OK_SEAT_IOC_ACQUIRE, &lease) != 0)
    {
        return -1;
    }
    /* ACQUIRE replaced the queues, including any snapshot being discarded. */
    for (unsigned i = 0; i < seat0.inputs; ++i)
    {
        input_baseline(seat0.input_fds[i], &seat0.lost[i]);
    }
    seat0.leased = 1;
    server->lease_generation = lease.generation;
    if (server->modes.trial.phase != display_returning && sync_mode(server) != 0)
    {
        backend_release(server);
        return -1;
    }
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
    if (seat0.unmapped)
    {
        errno = EAGAIN;
        return -1;
    }
    if (seat0.scanout.retry_restore && scanout_restore(seat0.display_fd, &seat0.scanout))
    {
        if (seat0.scanout.retry_restore || (errno != EACCES && !sync_mode(server)))
        {
            /* The fallback may have replaced the buffer we just drew. */
            errno = EAGAIN;
        }
        return -1;
    }
    struct ok_display_present request;
    memset(&request, 0, sizeof(request));
    request.size = sizeof(request);
    request.handle = seat0.scanout.buffer.handle;
    request.flags = OK_DISPLAY_PRESENT_EVENT;
    if (ioctl(seat0.display_fd, OK_DISPLAY_IOC_PRESENT, &request) != 0)
    {
        return -1;
    }
    seat0.pending_sequence = request.sequence;
    return 0;
}

int backend_release(struct comp_server* server)
{
    for (unsigned index = 0; index < seat0.source_count; ++index)
    {
        wl_event_source_remove(seat0.sources[index]);
    }
    seat0.source_count = 0;
    if (!seat0.leased)
    {
        return 0;
    }
    seat0.leased = 0;
    /* Always asked: the display's event may be unread, or have made us ask. */
    int revoked = ioctl(seat0.seat_fd, OK_SEAT_IOC_RELEASE, 0) != 0;
    if (revoked && errno != EACCES && errno != EAGAIN)
    {
        server->quit = 1;
        comp_log("OK_COMPOSITOR release=fail presents=%u\n", server->presents);
        return -1;
    }
    comp_log("OK_COMPOSITOR release=%s presents=%u\n", revoked ? "revoked" : "pass", server->presents);
    return revoked;
}

int backend_dark(struct comp_server* server)
{
    (void)server;
    return !seat0.leased && ioctl(seat0.seat_fd, OK_SEAT_IOC_RELEASE, 0) != 0 && errno == EACCES;
}

void backend_close(struct comp_server* server)
{
    backend_release(server);
    scanout_drop(seat0.display_fd, &seat0.scanout);
    close(seat0.display_fd);
    for (unsigned index = 0; index < seat0.inputs; ++index)
    {
        close(seat0.input_fds[index]);
    }
    close(seat0.seat_fd);
}
