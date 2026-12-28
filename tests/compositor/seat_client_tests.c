/* The real seat backend and client, with a scripted device and event loop. */
#define _GNU_SOURCE
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include "../../apps/compositor/backend.h"
#include "../../apps/seat/seat_protocol.h"
#include "../seat_session_model.h"

#include <errno.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <string.h>

#define OK_COMPOSITOR_H
#define COMP_MAX_DEVICES OK_INPUT_MAX_DEVICES
#define WL_EVENT_READABLE 1
#define WL_EVENT_ERROR 2
#define WL_EVENT_HANGUP 4

struct wl_event_source
{
    int delay, fd;
    uint64_t due;
    int (*expired)(void*);
    int (*ready)(int, uint32_t, void*);
};

#include "../../apps/seat/display_size.h"
#include "../../apps/seat/present.h"

struct comp_server
{
    void* loop;

    struct
    {
        struct display_size sizes[8];
        uint32_t count, active;
        struct display_trial trial;
        const char* path;
    } modes;

    struct wl_event_source* present_watchdog;
    int present_failed;
    struct activation activation;
    int lease_held, lease_presented, quit, revoked, ready_fd;
    int cursor_drawn, cursor_changed, present_pending, repaint_needed, retry_waiting, retry_ms;
    uint64_t lease_generation;
    uint32_t width, height, pitch, refresh_mhz, device_count, presents, *frame_pixels;
    char output_name[32], device_names[COMP_MAX_DEVICES][32];
    const char *requested_display, *seatd_path;
    uid_t control_uid;

    struct
    {
        int minimum, maximum;
    } device_axes[COMP_MAX_DEVICES][2];
};

static struct wl_event_source sources[2], waiting, reconnect, watchdog;
static struct comp_server server;
static int modelled, refuse, release_error;
int model_no_source;
static uint64_t generation;
static unsigned count;
static struct sp_message reports[4];

static void comp_log(const char* format, ...)
{
    (void)format;
}

void comp_seat_client_presented(struct comp_server* server);

/* As render.c and output.c do it, without the picture. */
static void comp_frame_presented(struct comp_server* shown, uint64_t sequence, uint32_t time)
{
    (void)sequence;
    (void)time;
    shown->lease_presented = 1;
    shown->present_pending = 0;
    comp_seat_client_presented(shown);
}

static void comp_new_picture(struct comp_server* shown)
{
    shown->lease_presented = 0;
    shown->repaint_needed = 1;
}

static void comp_modes_resume(struct comp_server* shown)
{
    (void)shown;
}

static void comp_modes_cancel(struct comp_server* shown)
{
    assert(!shown->lease_held); /* no mode change on the way out */
}

#define comp_revoked(s) comp_seat_client_revoked(s)
#define comp_session_update_shown(s) ((void)(s))
#define comp_control_suspended(s) ((void)(s))
#define comp_seat_reset_input(s) ((void)(s))

static struct wl_event_source* wl_event_loop_add_timer(void* loop, int (*expired)(void*), void* data)
{
    (void)loop;
    (void)data;
    struct wl_event_source* timer = reconnect.expired ? &waiting : &reconnect;
    timer->expired = expired;
    return timer;
}

static struct wl_event_source* wl_event_loop_add_fd(
    void* loop,
    int fd,
    int mask,
    int (*ready)(int, uint32_t, void*),
    void* data
)
{
    (void)loop;
    (void)mask;
    (void)data;
    for (unsigned i = 0; !model_no_source && i < 2; ++i)
    {
        if (!sources[i].ready)
        {
            sources[i] = (struct wl_event_source){.fd = fd, .ready = ready};
            return &sources[i];
        }
    }
    errno = ENOMEM;
    return NULL;
}

static void wl_event_source_remove(struct wl_event_source* source)
{
    if (source)
    {
        *source = (struct wl_event_source){0};
    }
}

static void wl_event_source_timer_update(struct wl_event_source* timer, int delay)
{
    timer->delay = delay;
    timer->due = delay ? model_now() + (unsigned)delay : 0;
}

static int device_ioctl(int fd, unsigned long request, void* data)
{
    if (modelled)
    {
        return model_ioctl(fd, request, data);
    }
    if (request == OK_SEAT_IOC_ACQUIRE)
    {
        if (refuse)
        {
            errno = refuse;
            return -1;
        }
        ((struct ok_seat_lease*)data)->generation = ++generation;
        return 0;
    }
    assert(request == OK_SEAT_IOC_RELEASE);
    errno = release_error;
    return release_error ? -1 : 0;
}

static ssize_t capture(int fd, const void* bytes, size_t size, int flags)
{
    (void)flags;
    if (modelled)
    {
        return model_write(fd, bytes, size);
    }
    assert(fd >= 0 && count < 4);
    assert(!sp_parse(bytes, size, &reports[count++]));
    return (ssize_t)size;
}

static unsigned heartbeats;

static ssize_t notify(int fd, const void* bytes, size_t size)
{
    if (modelled)
    {
        return model_write(fd, bytes, size);
    }
    assert(fd == 11 && size == 1 && *(const char*)bytes == 'W');
    ++heartbeats;
    return 1;
}

static ssize_t device_read(int fd, void* data, size_t size)
{
    errno = EACCES;
    return modelled ? model_read(fd, data, size) : -1;
}

static int seatd_connect(void)
{
    return model_connect();
}

#define write notify
#define ioctl device_ioctl
#define send capture
#define read device_read
#define recv(fd, data, size, flags) model_read(fd, data, size)
#define socket(...) seatd_connect()
#define connect(...) 0
#define getsockopt(fd, level, name, credentials, length) ((credentials)->uid = 0, (void)(length), 0)
#define close(fd) (modelled ? model_close(fd) : (void)(fd))
#define OK_COMPOSITOR_INPUT_DISPATCH_H
#define OS_SEAT_SCANOUT_H

/* The mode never changes here: scanout_tests.c covers the buffers. */
struct scanout
{
    struct ok_display_buffer_request buffer;
    uint32_t* pixels;
    uint32_t index;
    int retry_restore;
};

static uint32_t picture;

static int scanout_info(int fd, struct ok_display_info* info)
{
    (void)fd;
    memset(info, 0, sizeof(*info));
    info->mode_count = 1;
    return 0;
}

#define scanout_set(...) (assert(0), -1)
#define scanout_map(fd, info, index, next) ((void)(fd), (void)(next), assert(0), -1)
#define scanout_restore(...) (assert(0), -1)
#define scanout_hint(...) 0u
#define scanout_drop(fd, frame) ((void)(fd), (void)(frame))
#define comp_output_resize(...) (assert(0), -1)
#define comp_damage_all(s) assert(0)
#define comp_modes_changed(s) assert(0)

struct input_losses
{
    uint32_t seat;
};

#define dispatch_input(...) ((void)0)
#define input_baseline(...) ((void)0)
#include "../../apps/compositor/seat_client.c"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "../../apps/compositor/backend_seat0.c"
#pragma GCC diagnostic pop

static void mapped(void)
{
    seat0.scanout.pixels = &picture;
}

static void opened(void)
{
    memset(&seat, 0, sizeof(seat));
    memset(sources, 0, sizeof(sources));
    seat.fd = 10;
    seat.waiting = &waiting;
    seat.reconnect = &reconnect;
    server = (struct comp_server){.ready_fd = -1, .present_watchdog = &watchdog};
    count = refuse = release_error = model_no_source = 0;
    mapped();
    handle(&server, &(struct sp_message){.kind = SP_OPENED, .id = 1});
}

static void retirement(int error)
{
    opened();
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 2});
    assert(server.lease_held && !count);
    release_error = error;
    handle(&server, &(struct sp_message){.kind = SP_DISABLE, .grant = 2});
    assert(!server.lease_held && !seat0.source_count);
    if (error == EIO)
    {
        assert(server.quit && !count);
        return;
    }
    assert(!server.quit && !seat.grant && count == (error == EACCES ? 2u : 1u));
    assert(error != EACCES || (reports[0].kind == SP_REVOKED && reports[0].grant == 2));
    assert(reports[count - 1].kind == SP_DISABLED && reports[count - 1].grant == 2);
}

static void suspended_startup(void)
{
    opened();
    server.ready_fd = 11;
    heartbeats = 0;
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 1});
    assert(server.lease_held && !waiting.delay && !count);
    release_error = EACCES;
    comp_seat_client_revoked(&server);
    assert(count == 1 && reports[0].kind == SP_REVOKED && !server.lease_held && !server.quit);
    /* Outwait PID1's startup interval without retiring the grant. */
    for (unsigned i = 0; i < 8; ++i)
    {
        assert(waiting.delay == 5000);
        waiting.delay = 0;
        waiting_for_grant(&server);
        assert(heartbeats == i + 1 && count == 1);
    }
    handle(&server, &(struct sp_message){.kind = SP_DISABLE, .grant = 1});
    assert(count == 2 && reports[1].kind == SP_DISABLED);
    assert(heartbeats == 9 && waiting.delay == 5000);
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 2});
    assert(!waiting.delay && server.lease_held && !server.lease_presented);
    server.lease_presented = 1;
    comp_seat_client_presented(&server);
    assert(count == 3 && reports[2].kind == SP_ACQUIRED && reports[2].grant == 2);
    server.ready_fd = -1;
    comp_seat_client_revoked(&server);
    waiting_for_grant(&server);
    assert(heartbeats == 9);
    lose(&server, "eof");
    assert(!waiting.delay && reconnect.delay == RECONNECT_MS);
}

void seat_client_tests(void)
{
    suspended_startup();
    retirement(0);
    retirement(EIO);
    retirement(EACCES);
    /* RELEASE can discover a rescue chord while the first frame times out. */
    opened();
    server.seatd_path = "model";
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 5});
    server.activation.busy = 1;
    release_error = EACCES;
    comp_seat_client_failed(&server, EBUSY);
    assert(!server.quit && !server.lease_held && !server.activation.busy);
    assert(count == 1 && reports[0].kind == SP_REVOKED && reports[0].grant == 5);
    opened();
    refuse = EACCES;
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 3});
    assert(count == 1 && reports[0].kind == SP_ACQUIRE_FAILED && reports[0].error == EACCES);
    opened();
    model_no_source = 1;
    release_error = EACCES;
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 4});
    assert(count == 1 && reports[0].kind == SP_REVOKED && reports[0].grant == 4 && !server.quit);
}

/* The compositor's event loop, one callback at a time (tests/seat_loop_model.c). */
void model_compositor_start(void)
{
    modelled = 1;
    memset(&seat, 0, sizeof(seat));
    memset(&seat0, 0, sizeof(seat0));
    memset(sources, 0, sizeof(sources));
    reconnect = waiting = (struct wl_event_source){0};
    seat.fd = -1;
    seat0.seat_fd = MODEL_SEAT;
    seat0.display_fd = MODEL_DISPLAY;
    mapped();
    server =
        (struct comp_server){.ready_fd = MODEL_READY, .present_watchdog = &watchdog, .seatd_path = "/run/seatd.sock"};
    assert(!comp_seat_client_init(&server));
}

int model_compositor_presented(void)
{
    return server.lease_held && server.lease_presented;
}

int model_compositor_step(void)
{
    struct wl_event_source* timers[] = {&waiting, &reconnect};
    assert(!server.quit);
    if (server.ready_fd >= 0 && model_compositor_presented())
    {
        assert(seat.confirmed && server.lease_generation);
        assert(model_write(server.ready_fd, "R", 1) == 1);
        server.ready_fd = -1;
        return 1;
    }
    if (server.lease_held && server.repaint_needed && !server.present_pending)
    {
        server.repaint_needed = 0;
        server.present_pending = !backend_present(&server);
        assert(server.present_pending || errno == EACCES); /* as comp_repaint: a revocation has its own event */
        return 1;
    }
    for (unsigned i = 0, first = model_random(4); i < 4; ++i)
    {
        unsigned at = (first + i) % 4;
        struct wl_event_source* source = at < 2 ? &sources[at] : timers[at - 2];
        if (at < 2 && source->ready && model_readable(source->fd))
        {
            source->ready(source->fd, WL_EVENT_READABLE, &server);
            return 1;
        }
        if (at >= 2 && source->due && source->due <= model_now())
        {
            source->due = 0;
            source->expired(&server);
            return 1;
        }
    }
    return 0;
}
