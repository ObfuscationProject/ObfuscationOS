/* Exercise compositor handlers without a display socket or a guest. */
#define _GNU_SOURCE
#include <time.h>

static unsigned model_ms;

static int model_clock(clockid_t clock, struct timespec* now)
{
    if (!model_ms)
    {
        return clock_gettime(clock, now);
    }
    *now = (struct timespec){model_ms / 1000, (model_ms % 1000) * 1000000L};
    return 0;
}

#define clock_gettime model_clock
#define main compositor_main
#include "../../apps/compositor/main.c"
#undef main
#undef clock_gettime
#include "../../apps/compositor/output.c"

#include <sys/socket.h>

#include <assert.h>

static unsigned confirmations, releases, failures, disabled;

static ssize_t report_grant(int fd, const void* bytes, size_t size, int flags)
{
    (void)flags;
    struct sp_message report;
    assert(fd == 1 && !sp_parse(bytes, size, &report));
    if (report.kind == SP_DISABLED)
    {
        assert(report.grant == 8 && releases == 3);
        ++disabled;
        return (ssize_t)size;
    }
    if (report.kind == SP_ACQUIRE_FAILED || report.kind == SP_REVOKED)
    {
        assert(releases == failures + 1 && report.grant == 6 + failures);
        assert(failures ? report.kind == SP_REVOKED : report.kind == SP_ACQUIRE_FAILED && report.error == EBUSY);
        ++failures;
        return (ssize_t)size;
    }
    assert(report.kind == SP_ACQUIRED && report.grant == 5 && report.generation == 1);
    ++confirmations;
    return (ssize_t)size;
}

static int model_release(struct comp_server* server)
{
    if (server->lease_generation > 1)
    {
        assert(!server->lease_held);
        ++releases;
        backend_release(server);
        return releases == 2;
    }
    server->quit = 1;
    return -1;
}

#define backend_release model_release
#define send report_grant
#include "../../apps/compositor/seat_client.c"
#undef send
#undef backend_release

static unsigned forwarded;

static void record_key(struct comp_server* server, uint32_t time, uint32_t code, uint32_t state)
{
    (void)server;
    (void)time;
    (void)code;
    (void)state;
    ++forwarded;
}

#include "input-method-unstable-v2-server-protocol.h"
static uint32_t grab_mask;
static unsigned grab_updates;

#define zwp_input_method_keyboard_grab_v2_send_modifiers(grab, serial, depressed, latched, locked, group)              \
    ((void)(serial), ++grab_updates, grab_mask = (depressed))
#define wl_resource_get_user_data(r) ((void*)(r))
#define wl_resource_get_client(r) ((struct wl_client*)(r))
#define comp_seat_virtual_key record_key
#include "../../apps/compositor/input_method.c"

static void late_key(struct comp_server* server)
{
    struct comp_session session = {.server = server};
    struct comp_input_method method = {
        .session = &session,
        .holding = 1,
        .held_count = 1,
        .hold_done = 3,
        .done = 3,
        .deactivated = 3,
        .unacknowledged = 1
    };
    method.hold_timer = wl_event_loop_add_timer(server->loop, hold_timeout, &method);
    method.resource = (struct wl_resource*)&method;
    struct wl_client* client = (struct wl_client*)&method;
    struct wl_resource* keyboard = (struct wl_resource*)server;
    session.input_method = &method;
    server->shown = &session;
    method.grab_keys[3] = method.owed[3] = 64;
    comp_input_method_forget(server, -1);
    assert(!method.holding && !method.held_count && !method.owed[3] && !method.grab_keys[3]);
    keyboard_key(client, keyboard, 0, 30, 1);
    method.active = 1;
    method.done = 4;
    method_commit(client, method.resource, 2);
    keyboard_key(client, keyboard, 0, 30, 1);
    keyboard_key(client, keyboard, 0, 30, 0);
    assert(!forwarded);
    method_commit(client, method.resource, 3);
    keyboard_key(client, keyboard, 0, 30, 1);
    assert(forwarded == 1);
    method.active = 0;
    method.sent = 1;
    method.grab = method.resource;
    method.deactivated = method.done;
    method.unacknowledged = 1;
    hold_begin(&method);
    hold_timeout(&method);
    comp_input_method_forget(server, -1);
    method.active = 1;
    keyboard_key(client, keyboard, 0, 30, 1);
    assert(forwarded == 1);
    comp_seat_key(server, 0, 0, 42, 1);
    assert(server->seat.depressed && !grab_updates);
    method_commit(client, method.resource, 3);
    assert(!grab_updates);
    method_commit(client, method.resource, 4);
    assert(grab_updates == 1 && grab_mask == server->seat.depressed);
    method.grab = NULL;
    comp_seat_key(server, 0, 0, 42, 0);
    keyboard_key(client, keyboard, 0, 30, 1);
    assert(forwarded == 2);
    wl_event_source_remove(method.hold_timer);
    server->shown = NULL;
}

static void button(struct comp_server* server, unsigned device, int value)
{
    comp_seat_input(server, device, COMP_EV_KEY, COMP_BTN_LEFT, value, UINT64_MAX);
    comp_seat_input(server, device, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
}

static void sync_report(struct comp_server* server, unsigned device)
{
    comp_seat_input(server, device, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
}

static void shift(struct comp_server* server, unsigned device, int value)
{
    comp_seat_input(server, device, COMP_EV_KEY, 42, value, UINT64_MAX);
    sync_report(server, device);
}

static void held_shift(struct comp_server* server)
{
    struct comp_session session = {.server = server};
    struct comp_input_method method = {.session = &session, .holding = 1};
    method.hold_timer = wl_event_loop_add_timer(server->loop, hold_timeout, &method);
    session.input_method = &method;
    server->shown = &session;
    shift(server, 0, 1);
    comp_seat_input(server, 1, COMP_EV_KEY, 29, 1, UINT64_MAX);
    sync_report(server, 1);
    assert(method.held_count == 2 && !server->seat.depressed);
    comp_seat_input_lost(server, 1, 1, 0);
    assert(!method.holding && server->seat.depressed && !server->seat.pressed.owners[29]);
    shift(server, 0, 0);
    assert(!server->seat.depressed);
    sync_report(server, 1);
    wl_event_source_remove(method.hold_timer);
    server->shown = NULL;
}

/* The pointer is over the surface in the session on the screen. */
static void show_in(struct comp_surface* surface, struct comp_session* session)
{
    wl_list_remove(&surface->stack_link);
    wl_list_insert(&session->stack, &surface->stack_link);
    surface->session = session;
    surface->server->shown = session;
    surface->server->seat.pointer_focus = surface;
}

static void cancelled_drag(struct comp_server* server)
{
    struct wl_resource resource = {0};
    struct comp_session* session = comp_session_create(server, COMP_SESSION_USER, 1, 1000, NULL);
    struct comp_session* other = comp_session_create(server, COMP_SESSION_USER, 2, 1001, NULL);
    assert(session && other);
    struct comp_surface surface = {.server = server, .resource = &resource, .mapped = 1, .width = 640, .height = 480};
    wl_list_init(&surface.children);
    wl_list_init(&surface.stack_link);
    pixman_region32_init_rect(&surface.input, 0, 0, 640, 480);
    surface.image = pixman_image_create_bits(PIXMAN_x8r8g8b8, 1, 1, NULL, 0);
    assert(surface.image);
    show_in(&surface, session);
    button(server, 4, 1);
    comp_seat_input(server, 5, COMP_EV_KEY, 0x111, 1, UINT64_MAX);
    sync_report(server, 5);
    assert(session->selection.next_serial == 2);
    comp_seat_input_lost(server, 5, 1, 0);
    assert(!server->seat.button_grab && server->seat.buttons_down == 1);
    sync_report(server, 5);
    show_in(&surface, other);
    comp_seat_input(server, 5, COMP_EV_KEY, 0x111, 1, UINT64_MAX);
    sync_report(server, 5);
    button(server, 4, 0);
    assert(other->selection.next_serial == 1 && server->seat.button_grab);
    comp_seat_input(server, 5, COMP_EV_KEY, 0x111, 0, UINT64_MAX);
    sync_report(server, 5);
    assert(other->selection.next_serial == 2 && !server->seat.button_grab);
    wl_list_remove(&surface.stack_link);
    pixman_region32_fini(&surface.input);
    pixman_image_unref(surface.image);
    server->seat.pointer_focus = NULL;
    server->shown = NULL;
    comp_session_destroy(session);
    comp_session_destroy(other);
}

static void handover(struct comp_server* server)
{
    server->lease_held = 1;
    server->greeter = comp_session_create(server, COMP_SESSION_GREETER, 0, 72, NULL);
    server->active = comp_session_create(server, COMP_SESSION_USER, 1, 1000, NULL);
    assert(server->active && server->greeter);
    comp_session_update_shown(server);
    comp_frame_presented(server, ++server->frame_serial, 0);
    shift(server, 0, 1);
    assert(server->seat.depressed);
    comp_seat_input(server, 1, COMP_EV_KEY, COMP_BTN_LEFT, 1, UINT64_MAX);
    comp_seat_input(server, 2, COMP_EV_KEY, 30, 1, UINT64_MAX);
    server->active->ready = 1;
    comp_session_update_shown(server);
    assert(server->shown == server->active && !server->seat.depressed);
    shift(server, 3, 1);
    assert(!server->seat.depressed);
    comp_frame_presented(server, ++server->frame_serial, 0);
    comp_seat_input(server, 1, COMP_EV_REL, COMP_REL_X, 5, UINT64_MAX);
    sync_report(server, 1);
    sync_report(server, 2);
    assert(!server->seat.buttons_down && !server->seat.pressed.owners[30]);
    assert(server->seat.pointer_x == wl_fixed_from_int(320));
    comp_seat_input(server, 0, COMP_EV_KEY, 42, 1, server->seat.input_after);
    sync_report(server, 0);
    assert(!server->seat.depressed);
    comp_seat_input(server, 1, COMP_EV_KEY, 42, 1, UINT64_MAX);
    assert(!server->seat.depressed);
    comp_seat_input_lost(server, 1, 1, 0);
    comp_seat_input(server, 1, COMP_EV_KEY, 42, 1, UINT64_MAX);
    sync_report(server, 1);
    assert(!server->seat.depressed);
    shift(server, 1, 1);
    assert(server->seat.depressed);
    server->active->locked = 1;
    comp_session_update_shown(server);
    assert(server->shown == server->greeter && !server->seat.depressed);
    comp_frame_presented(server, ++server->frame_serial, 0);
    /* LOCK can also repaint the current greeter. */
    comp_seat_input(server, 0, COMP_EV_KEY, 42, 1, UINT64_MAX);
    comp_new_picture(server);
    comp_frame_presented(server, ++server->frame_serial, 0);
    sync_report(server, 0);
    assert(!server->seat.depressed);
    comp_session_destroy(server->active);
    comp_session_destroy(server->greeter);
    comp_frame_presented(server, ++server->frame_serial, 0);
}

static void activation(struct comp_server* server)
{
    server->seatd_path = "model";
    assert(!backend_open(server));
    server->scene = pixman_image_create_bits(PIXMAN_x8r8g8b8, 640, 480, NULL, 0);
    server->frame = pixman_image_create_bits(PIXMAN_x8r8g8b8, 640, 480, server->frame_pixels, server->pitch);
    assert(server->scene && server->frame);
    struct comp_session* session = comp_session_create(server, COMP_SESSION_GREETER, 0, 72, NULL);
    assert(session);
    server->shown = server->greeter = session;
    struct comp_surface surface = {.server = server, .session = session};
    struct wl_list callback;
    wl_list_init(&surface.frames);
    wl_list_insert(&surface.frames, &callback);
    wl_list_insert(&server->surfaces, &surface.link);
    const unsigned serial = server->frame_serial;
    model_ms = 100;
    assert(!setenv("COMPOSITOR_FAKE_RECLAIM", ".", 1));
    comp_repaint(server);
    assert(!server->quit && server->lease_held && !server->present_pending && server->repaint_needed);
    assert(wl_list_empty(&server->presenting) && surface.frames.next == &callback && !confirmations);
    pixman_box32_t full = {0, 0, 640, 480};
    assert(pixman_region32_contains_rectangle(&server->damage, &full) == PIXMAN_REGION_IN);
    unsetenv("COMPOSITOR_FAKE_RECLAIM");
    /* Only the timer ends the wait: the loop does not repaint before it. */
    assert(server->retry_waiting && server->retry_ms == 25 && server->activation.busy);
    assert(server->frame_serial == serial && !server->present_pending);
    model_ms += 25;
    present_watchdog(server);
    assert(!server->retry_waiting && server->repaint_needed);
    comp_repaint(server);
    assert(server->frame_serial == serial + 1);
    assert(server->present_pending && server->presenting.next == &callback && !confirmations);
    wl_list_remove(&callback);
    assert(!wl_event_loop_dispatch(server->loop, 0));
    assert(!server->present_pending && confirmations == 1);
    wl_list_remove(&surface.link);
    comp_session_destroy(session);
}

static void expiry(struct comp_server* server)
{
    assert(!setenv("COMPOSITOR_FAKE_RECLAIM", ".", 1));
    for (unsigned grant = 6; grant <= 7; ++grant)
    {
        handle(server, &(struct sp_message){.kind = SP_ENABLE, .grant = grant});
        comp_repaint(server);
        assert(!server->quit && server->lease_held && !server->present_pending);
        if (grant == 6)
        {
            model_ms += 1000;
            comp_repaint(server);
        }
        else
        {
            comp_revoked(server);
        }
        assert(!server->quit && !server->lease_held && failures == grant - 5);
    }
    handle(server, &(struct sp_message){.kind = SP_ENABLE, .grant = 8});
    comp_repaint(server);
    assert(server->retry_waiting && server->activation.busy);
    handle(server, &(struct sp_message){.kind = SP_DISABLE, .grant = 8});
    assert(disabled == 1 && !server->activation.busy && !server->retry_waiting && !server->lease_held);
    unsetenv("COMPOSITOR_FAKE_RECLAIM");
    handle(server, &(struct sp_message){.kind = SP_ENABLE, .grant = 9});
    comp_repaint(server);
    assert(server->present_pending && !server->quit);
    comp_seat_suspend(server);
    backend_close(server);
    pixman_image_unref(server->frame);
    pixman_image_unref(server->scene);
    model_ms = 0;
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    static struct comp_server server;
    server.width = 640;
    server.height = 480;
    server.xkb_root = argv[1];
    server.display = wl_display_create();
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    wl_list_init(&server.surfaces);
    wl_list_init(&server.sessions);
    pixman_region32_init(&server.damage);
    assert(!comp_seat_init(&server) && !comp_seat_keymap_init(&server));
    server.present_pending = 1;
    present_watchdog(&server);
    assert(!server.lease_presented && !server.present_pending && pixman_region32_not_empty(&server.damage));
    /* Lose an undamaged lock background after a successful lease frame. */
    server.lease_presented = 1;
    server.present_pending = 1;
    pixman_region32_clear(&server.damage);
    present_watchdog(&server);
    assert(!server.present_pending && pixman_region32_not_empty(&server.damage));
    server.present_watchdog = wl_event_loop_add_timer(server.loop, present_watchdog, &server);
    wl_list_init(&server.presenting);
    server.frame_serial = 9;
    server.present_pending = 1;
    comp_new_picture(&server);
    comp_frame_presented(&server, 9, 0);
    assert(!server.lease_presented);
    ++server.frame_serial;
    comp_frame_presented(&server, 10, 0);
    assert(server.lease_presented);
    handover(&server);
    cancelled_drag(&server);
    held_shift(&server);
    int fds[2];
    assert(!pipe(fds));
    seat.fd = 1;
    server.ready_fd = fds[1];
    seat.waiting = wl_event_loop_add_timer(server.loop, waiting_for_grant, &server);
    comp_seat_suspend(&server);
    handle(&server, &(struct sp_message){.kind = SP_OPENED, .id = 1});
    waiting_for_grant(&server);
    char byte;
    assert(read(fds[0], &byte, 1) == 1 && byte == 'W');
    handle(&server, &(struct sp_message){.kind = SP_ENABLE, .grant = 5});
    assert(!confirmations);
    activation(&server);
    comp_frame_presented(&server, ++server.frame_serial, 0);
    assert(confirmations == 1);
    /* A failed release requires exit. No DISABLED may reach the broker. */
    handle(&server, &(struct sp_message){.kind = SP_DISABLE, .grant = 5});
    assert(server.quit && !server.lease_held);
    server.quit = 0;
    expiry(&server);
    server.lease_presented = 1;
    wl_event_source_remove(server.present_watchdog);
    wl_event_source_remove(seat.waiting);
    close(fds[0]);
    close(fds[1]);
    late_key(&server);

    struct comp_seat* input = &server.seat;
    shift(&server, 0, 1);
    assert(input->depressed);
    button(&server, 1, 1);
    assert(input->buttons_down == 1);
    comp_seat_input_lost(&server, 0, 1, 0);
    assert(!input->depressed && input->buttons_down == 1);
    sync_report(&server, 0);
    shift(&server, 0, 1);
    shift(&server, 1, 1);
    comp_seat_input(&server, 1, COMP_EV_REL, COMP_REL_X, 50, UINT64_MAX);
    comp_seat_input_lost(&server, 1, 1, 0);
    assert(input->depressed && !input->buttons_down);
    button(&server, 1, 1);
    assert(!input->buttons_down && input->pointer_x == wl_fixed_from_int(320));
    button(&server, 1, 1);
    button(&server, 1, 1);
    assert(input->buttons_down == 1);
    button(&server, 1, 0);
    assert(!input->buttons_down);
    shift(&server, 1, 0);
    assert(input->depressed);
    shift(&server, 0, 0);
    assert(!input->depressed);
    shift(&server, 2, 1);
    shift(&server, 3, 1);
    comp_seat_input_lost(&server, 2, 1, 0);
    assert(input->depressed);
    comp_seat_input_lost(&server, 3, 1, 0);
    assert(!input->depressed);
    comp_seat_keymap_fini(&server);
    pixman_region32_fini(&server.damage);
    wl_display_destroy(server.display);
}
