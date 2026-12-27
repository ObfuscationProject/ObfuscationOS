/* The real seat backend and client, with a scripted device and event loop. */
#define _GNU_SOURCE
#include <ok/uapi/input.h>
#include "../../apps/compositor/backend.h"
#include "../../apps/seat/seat_broker.h"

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
    int delay;
};

struct comp_server
{
    void* loop;
    struct wl_event_source* present_watchdog;
    int lease_held, lease_presented, quit, revoked, ready_fd;
    int cursor_drawn, cursor_changed, present_pending;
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

static struct wl_event_source device, waiting, reconnect, watchdog;
static struct comp_server server;
static int refuse, release_error, no_source;
static uint64_t generation;
static unsigned count;
static struct sp_message reports[4];

static void comp_log(const char* format, ...)
{
    (void)format;
}

#define comp_frame_presented(...) ((void)0)
#define comp_revoked(s) comp_seat_client_revoked(s)
#define comp_session_update_shown(s) ((void)(s))
#define comp_control_suspended(s) ((void)(s))
#define comp_seat_reset_input(s) ((void)(s))
#define comp_new_picture(s) ((s)->lease_presented = 0)
#define wl_event_source_remove(s) ((void)(s))
#define wl_event_loop_add_timer(loop, callback, data) ((void)(callback), &waiting)

static struct wl_event_source* wl_event_loop_add_fd(
    void* loop,
    int fd,
    int mask,
    int (*callback)(int, uint32_t, void*),
    void* data
)
{
    (void)loop;
    (void)fd;
    (void)mask;
    (void)callback;
    (void)data;
    return no_source ? NULL : &device;
}

static void wl_event_source_timer_update(struct wl_event_source* timer, int delay)
{
    timer->delay = delay;
}

static int device_ioctl(int fd, unsigned long request, void* data)
{
    (void)fd;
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
    assert(fd >= 0 && count < 4);
    assert(!sp_parse(bytes, size, &reports[count++]));
    return (ssize_t)size;
}

static unsigned heartbeats;

static ssize_t notify(int fd, const void* bytes, size_t size)
{
    assert(fd == 11 && size == 1 && *(const char*)bytes == 'W');
    ++heartbeats;
    return 1;
}

#define write notify
#define ioctl device_ioctl
#define send capture
#define close(fd) ((void)(fd))
#define OK_COMPOSITOR_INPUT_DISPATCH_H

struct input_losses
{
    uint32_t seat, discard;
    int resnapshot;
};

#define dispatch_input(...) ((void)0)
#include "../../apps/compositor/seat_client.c"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "../../apps/compositor/backend_seat0.c"
#pragma GCC diagnostic pop

static void opened(void)
{
    memset(&seat, 0, sizeof(seat));
    seat.fd = 10;
    seat.waiting = &waiting;
    seat.reconnect = &reconnect;
    server = (struct comp_server){.ready_fd = -1, .present_watchdog = &watchdog};
    count = refuse = release_error = no_source = 0;
    handle(&server, &(struct sp_message){.kind = SP_OPENED, .id = 1});
}

static void retirement(int error)
{
    struct sb_broker b;
    struct sb_actions a = {0};
    int reason;
    sb_init(&b);
    int first = sb_open(&b, 101, 71, 71, 0, &a);
    assert(!sb_acquired(&b, first, 1, 1, 0));
    int second = sb_open(&b, 102, 71, 71, 1, &a);
    assert(!sb_switch(&b, b.clients[second].id, 2, &a, &reason));
    assert(!sb_disabled(&b, first, 1, 3, &a));
    opened();
    uint64_t grant = b.clients[second].grant;
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = grant});
    assert(server.lease_held && !count);
    sb_tick(&b, 2 + SB_SWITCH_MS, &a);
    assert(b.clients[second].state == SB_DISABLING);
    release_error = error;
    handle(&server, &(struct sp_message){.kind = SP_DISABLE, .grant = grant});
    assert(!server.lease_held && !seat0.source_count);
    if (error == EIO)
    {
        assert(server.quit && !count);
        return;
    }
    assert(!server.quit && !seat.grant);
    if (error == EACCES)
    {
        assert(count == 2 && reports[0].kind == SP_REVOKED);
        assert(!sb_revoked(&b, second, reports[0].grant));
    }
    else
    {
        assert(count == 1);
    }
    assert(reports[count - 1].kind == SP_DISABLED);
    assert(!sb_disabled(&b, second, reports[count - 1].grant, 3 + SB_SWITCH_MS, &a));
    assert(b.hold == (error == EACCES) && b.active == (b.hold ? -1 : first));
}

static void suspended_startup(void)
{
    opened();
    server.ready_fd = 11;
    heartbeats = 0;
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 1});
    assert(server.lease_held && !waiting.delay && !count);
    seat0.revoked = 1;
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
    seat0.revoked = 1;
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
    opened();
    refuse = EACCES;
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 3});
    assert(count == 1 && reports[0].kind == SP_ACQUIRE_FAILED && reports[0].error == EACCES);
    opened();
    no_source = 1;
    release_error = EACCES;
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 4});
    assert(count == 1 && reports[0].kind == SP_REVOKED && reports[0].grant == 4 && !server.quit);
}
