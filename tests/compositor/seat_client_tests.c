/* The real seat backend and client, with a scripted device and event loop. */
#define _GNU_SOURCE
#include <ok/uapi/input.h>
#include "../../apps/compositor/backend.h"
#include "../../apps/seat/seat_broker.h"
#include "../seat_session_model.h"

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

/* One real compositor and a second, cooperative client for handoffs. */
static struct sb_broker broker;
static struct sb_actions actions;
static int slot, other, held, startup;
static uint64_t disabling;

static void exchange(uint64_t now)
{
    for (unsigned i = 0; i < count; ++i)
    {
        const struct sp_message* m = &reports[i];
        if (m->kind == SP_DISABLED)
        {
            assert(m->grant == disabling && !server.lease_held);
            disabling = 0;
            assert(!sb_disabled(&broker, slot, m->grant, now, &actions));
        }
        else if (m->kind == SP_REVOKED)
        {
            assert(held && !server.lease_held);
            assert(!sb_revoked(&broker, slot, m->grant));
        }
        else
        {
            assert(m->kind == SP_ACQUIRE_FAILED || m->kind == SP_ACQUIRED);
            int result = sb_acquired(&broker, slot, m->grant, m->generation, (int)m->error);
            if (disabling)
            {
                assert(result < 0);
            }
            else
            {
                assert(!result);
                if (m->kind == SP_ACQUIRED)
                {
                    startup = 0;
                }
            }
        }
    }
    count = 0;
    for (unsigned i = 0; i < actions.count; ++i)
    {
        struct sb_action a = actions.items[i];
        if (a.kind == SB_SEND_ENABLE)
        {
            assert(!held && !server.lease_held && !disabling);
            if (a.slot == other)
            {
                assert(!sb_acquired(&broker, other, a.grant, ++generation, 0));
            }
            else
            {
                assert(a.slot == slot && seat.fd >= 0 && !seat.grant);
                handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = a.grant});
            }
        }
        else if (a.kind == SB_SEND_DISABLE)
        {
            assert(!disabling && a.slot == broker.active);
            disabling = a.grant;
        }
        else if (a.kind == SB_KILL)
        {
            disabling = 0;
            if (a.slot == slot)
            {
                lose(&server, "killed");
                slot = -1;
                startup = 0;
            }
            else
            {
                assert(a.slot == other);
                other = -1;
            }
        }
    }
    actions.count = 0;
    if (count)
    {
        exchange(now);
    }
}

static void check_seat(uint64_t now)
{
    assert(held == broker.hold && !server.quit && seat0.leased == server.lease_held);
    int active = broker.active;
    assert(active < 0 || broker.clients[active].state >= SB_ACTIVE);
    assert(!held || (broker.target < 0 && !broker.retry_at));
    if (server.lease_held)
    {
        assert(slot >= 0 && slot == active && seat.grant == broker.clients[slot].grant);
    }
    if (seat.grant)
    {
        assert(slot >= 0 && slot == active && broker.clients[slot].grant == seat.grant);
        assert(server.lease_held || held || disabling);
    }
    if (slot < 0)
    {
        assert(!server.lease_held && seat.fd < 0 && reconnect.delay == RECONNECT_MS);
    }
    else if (!server.lease_held && server.ready_fd >= 0 && (!seat.grant || held))
    {
        assert(waiting.delay == WAIT_MS || disabling);
    }
    if (broker.target >= 0)
    {
        assert(!held && active >= 0 && broker.clients[broker.target].state == SB_IDLE);
    }
    for (int i = 0; i < SB_CLIENTS; ++i)
    {
        const struct sb_client* c = &broker.clients[i];
        if (c->state == SB_FREE || c->state == SB_IDLE)
        {
            assert(i != active && !c->generation && !c->deadline);
            continue;
        }
        assert(i == active && c->grant);
        if (c->state == SB_ACTIVE && c->generation)
        {
            assert(
                !held
                && (i == other || (server.lease_held && seat.confirmed && c->generation == server.lease_generation))
            );
        }
        else if (c->state == SB_ACTIVE && held)
        {
            assert(c->acquire_error == EACCES && !server.lease_held);
        }
        else
        {
            unsigned bound = c->state == SB_DISABLING ? SB_DISABLE_MS
                             : c->state == SB_KILLING ? SB_EXIT_MS
                                                      : SB_SWITCH_MS;
            assert(c->deadline > now && c->deadline <= now + bound);
            assert((c->state == SB_DISABLING) == !!disabling);
        }
    }
    if (broker.retry_at)
    {
        assert(startup && !held && active < 0 && broker.target < 0 && slot >= 0);
        assert(sb_find(&broker, broker.startup) == slot && broker.clients[slot].state == SB_IDLE);
        assert(broker.retry_at > now && broker.retry_at <= now + SB_RETRY_CAP_MS);
    }
    /* Only explicit or contested failures may wait for an administrator. */
    if (active < 0 && !held && !broker.retry_at)
    {
        assert(!startup);
        assert(other < 0 || broker.clients[other].acquire_error);
        assert(slot < 0 || broker.clients[slot].acquire_error);
    }
}

void model_seat_start(void)
{
    if (server.lease_held)
    {
        lose(&server, "reset");
    }
    sb_init(&broker);
    actions.count = 0;
    slot = other = -1;
    held = startup = 0;
    disabling = 0;
    opened();
    lose(&server, "initial");
}

int model_seat_step(enum model_event event, uint64_t now)
{
    int error;
    if (event == DENY || event == GRANT)
    {
        refuse = event == DENY ? EBUSY : 0;
    }
    sb_tick(&broker, now, &actions);
    exchange(now);
    if (event == SEAT_BACK && slot < 0)
    {
        int conflict = refuse;
        opened();
        refuse = conflict;
        server.ready_fd = 11;
        slot = sb_open(&broker, 101, 71, 71, now, &actions);
        assert(slot >= 0);
        startup = !held && other < 0;
    }
    if (event == SEAT_LOST && slot >= 0)
    {
        lose(&server, "eof");
        if (broker.active == slot)
        {
            disabling = 0;
        }
        sb_closed(&broker, slot, 0, now, &actions);
        startup = 0;
        slot = -1;
    }
    if (event == HOLD && !sb_revoke(&broker, now, &actions, &error))
    {
        held = 1;
        startup = 0;
    }
    if (event == SWITCH && slot >= 0)
    {
        if (broker.active == slot && other < 0)
        {
            other = sb_open(&broker, 102, 71, 71, now, &actions);
            assert(other >= 0);
            startup = 0;
        }
        int target = broker.active == slot ? other : slot;
        if (!sb_switch(&broker, broker.clients[target].id, now, &actions, &error))
        {
            held = startup = 0;
        }
    }
    if ((event == CHORD || event == REVOKE) && server.lease_held)
    {
        held = 1;
        startup = 0;
        if (event == CHORD && disabling)
        {
            release_error = EACCES;
            handle(&server, &(struct sp_message){.kind = SP_DISABLE, .grant = disabling});
            release_error = 0;
        }
        else
        {
            seat0.revoked = 1;
            comp_seat_client_revoked(&server);
        }
    }
    if (event == DISABLE && disabling)
    {
        if (broker.active == other)
        {
            assert(!sb_disabled(&broker, other, disabling, now, &actions));
            disabling = 0;
        }
        else
        {
            handle(&server, &(struct sp_message){.kind = SP_DISABLE, .grant = disabling});
        }
    }
    if (event == FRAME && server.lease_held)
    {
        server.lease_presented = 1;
        comp_seat_client_presented(&server);
        server.ready_fd = -1;
    }
    if (event == TIMEOUT && waiting.delay)
    {
        waiting.delay = 0;
        waiting_for_grant(&server);
    }
    exchange(now);
    sb_tick(&broker, now, &actions);
    exchange(now);
    check_seat(now);
    return server.lease_held && server.lease_presented;
}

void model_seat_finish(uint64_t now)
{
    /* Stop conflicts and deliver every outstanding reply. */
    model_seat_step(GRANT, now);
    for (int i = 0; i < 4; ++i)
    {
        model_seat_step(DISABLE, now);
        model_seat_step(FRAME, now);
        now += SB_RETRY_CAP_MS;
        model_seat_step(TIMEOUT, now);
    }
    assert(!broker.retry_at && !disabling && broker.target < 0);
    assert(
        broker.active < 0
        || (broker.clients[broker.active].state == SB_ACTIVE && (held || broker.clients[broker.active].generation))
    );
}
