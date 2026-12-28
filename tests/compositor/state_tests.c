/* Exercise session changes without opening sockets or a display. */
#define main compositor_main
#include "../../apps/compositor/main.c"
#undef main

#include <assert.h>

void test_buffers(void);
void test_cache(struct comp_server* server);
void test_focus(struct comp_server* server);
void test_resize(struct comp_server* server);

static void init_session(struct comp_session* session, struct comp_server* server)
{
    session->server = server;
    wl_list_init(&session->stack);
    wl_list_init(&session->input_popups);
    wl_list_init(&session->toplevel_lists);
    wl_list_init(&session->text_inputs);
    comp_selection_init(&session->selection);
    for (int i = 0; i < COMP_LAYERS; ++i)
    {
        wl_list_init(&session->layers[i]);
    }
}

static void press(struct comp_server* server, int value)
{
    comp_seat_input(server, 0, COMP_EV_KEY, COMP_BTN_LEFT, value, UINT64_MAX);
    comp_seat_input(server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
}

/* A button held, or a window dragged, when the session changes. */
static void test_held(struct comp_server* server, struct comp_session* user)
{
    server->lease_presented = 1;
    press(server, 1);
    assert(server->seat.buttons_down == 1);
    comp_seat_input(server, 0, COMP_EV_KEY, COMP_BTN_LEFT, 0, UINT64_MAX);
    user->locked = 1;
    comp_session_update_shown(server);
    comp_seat_input(server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX); /* the release is discarded */
    assert(!server->seat.buttons_down);
    server->lease_presented = 1;
    press(server, 1);
    assert(server->seat.buttons_down == 1);
    press(server, 0);
    assert(!server->seat.buttons_down);
    user->locked = 0;
    comp_session_update_shown(server);
    struct comp_xdg_surface xdg = {.ssd = 1};
    struct comp_surface window = {
        .server = server,
        .session = user,
        .role = COMP_ROLE_TOPLEVEL,
        .xdg = &xdg,
        .mapped = 1,
        .x = 10,
        .y = 40,
        .width = 30,
        .height = 30
    };
    wl_list_init(&window.children);
    server->lease_presented = 1;
    press(server, 1);
    comp_window_grab_begin(server, &window, COMP_GRAB_MOVE, 0);
    assert(server->seat.grab == COMP_GRAB_MOVE);
    /* Losing another button cannot end this device's drag. */
    comp_seat_input(server, 1, COMP_EV_KEY, COMP_BTN_LEFT + 1, 1, UINT64_MAX);
    comp_seat_input(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(server->seat.buttons_down == 2);
    comp_seat_input_lost(server, 1, 1, 0);
    comp_seat_input(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(server->seat.grab == COMP_GRAB_MOVE && server->seat.buttons_down == 1);

    /* A shared button stays down, but cannot restart the lost owner's drag. */
    comp_seat_input(server, 1, COMP_EV_KEY, COMP_BTN_LEFT, 1, UINT64_MAX);
    comp_seat_input(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    comp_seat_input_lost(server, 0, 1, 0);
    comp_seat_input(server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(server->seat.grab == COMP_GRAB_NONE && !server->seat.last_button_serial);
    assert(server->seat.buttons_down == 1);
    comp_window_grab_begin(server, &window, COMP_GRAB_MOVE, 0);
    assert(server->seat.grab == COMP_GRAB_NONE);
    comp_seat_input(server, 1, COMP_EV_KEY, COMP_BTN_LEFT, 0, UINT64_MAX);
    comp_seat_input(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(!server->seat.buttons_down);

    /* The drag still belongs to the first mouse after it lets go of left. */
    press(server, 1);
    comp_window_grab_begin(server, &window, COMP_GRAB_MOVE, 0);
    comp_seat_input(server, 1, COMP_EV_KEY, COMP_BTN_LEFT, 1, UINT64_MAX);
    comp_seat_input(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    comp_seat_input(server, 0, COMP_EV_KEY, COMP_BTN_LEFT + 1, 1, UINT64_MAX);
    press(server, 0);
    assert(server->seat.grab == COMP_GRAB_MOVE && server->seat.buttons_down == 2);
    comp_seat_input_lost(server, 0, 1, 0);
    comp_seat_input(server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(server->seat.grab == COMP_GRAB_NONE && server->seat.buttons_down == 1);
    comp_seat_input(server, 1, COMP_EV_REL, COMP_REL_X, 9, UINT64_MAX);
    comp_seat_input(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(window.x == 10);
    comp_seat_input(server, 1, COMP_EV_KEY, COMP_BTN_LEFT, 0, UINT64_MAX);
    comp_seat_input(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(!server->seat.buttons_down);

    press(server, 1);
    comp_window_grab_begin(server, &window, COMP_GRAB_MOVE, 0);
    assert(server->seat.grab == COMP_GRAB_MOVE);
    user->locked = 1;
    comp_session_update_shown(server);
    assert(!server->seat.buttons_down && server->seat.grab == COMP_GRAB_NONE && !server->seat.grab_surface);
    user->locked = 0;
    comp_session_update_shown(server);
    press(server, 0);
    comp_seat_input(server, 0, COMP_EV_REL, COMP_REL_X, 9, UINT64_MAX);
    comp_seat_input(server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(window.x == 10 && !server->seat.buttons_down);
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    struct comp_session login = {.kind = COMP_SESSION_GREETER}, user = {.kind = COMP_SESSION_USER, .ready = 1};
    struct comp_server server =
        {.width = 100, .height = 80, .lease_held = 1, .lease_presented = 1, .greeter = &login, .shown = &login};
    server.xkb_root = argv[1];
    assert(!comp_seat_keymap_init(&server));
    init_session(&login, &server);
    init_session(&user, &server);
    pixman_region32_init(&server.damage);
    server.display = wl_display_create();
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    wl_list_init(&server.surfaces);
    wl_list_init(&server.sessions);
    wl_list_init(&server.seat.pointers);
    wl_list_init(&server.seat.keyboards);
    comp_seat_input(&server, 0, COMP_EV_KEY, COMP_BTN_LEFT, 1, UINT64_MAX);
    comp_seat_input(&server, 1, COMP_EV_REL, COMP_REL_X, 0, UINT64_MAX);
    server.active = &user;
    comp_session_update_shown(&server);
    assert(server.shown == &user);
    assert(!server.seat.pending[0].pointer.buttons);
    server.lease_presented = 1;
    comp_seat_input(&server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(!server.seat.buttons_down);
    comp_seat_input(&server, 1, COMP_EV_REL, COMP_REL_X, 7, UINT64_MAX);
    comp_seat_input(&server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(!server.seat.pointer_x);
    for (unsigned i = 0; i < 3; ++i)
    {
        comp_seat_input(&server, i, COMP_EV_REL, COMP_REL_X, 1, UINT64_MAX);
        comp_session_update_shown(&server);
        comp_seat_input(&server, i, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
        assert(server.seat.pointer_x == wl_fixed_from_int((int)i + 1));
    }
    for (int i = 0; i < 2; ++i)
    {
        comp_seat_input(&server, 0, COMP_EV_REL, COMP_REL_X, INT32_MAX, UINT64_MAX);
        comp_seat_input(&server, 0, COMP_EV_REL, COMP_REL_Y, INT32_MIN, UINT64_MAX);
        comp_seat_input(&server, 0, COMP_EV_REL, COMP_REL_WHEEL, INT32_MAX, UINT64_MAX);
    }
    assert(server.seat.pending[0].pointer.wheel == INT32_MAX);
    comp_seat_input(&server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    assert(server.seat.pointer_x == 99 * 256 && !server.seat.pointer_y);
    comp_seat_input(&server, 0, COMP_EV_REL, COMP_REL_X, -96, UINT64_MAX);
    comp_seat_input(&server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
    test_held(&server, &user);
    test_buffers();
    test_cache(&server);
    test_focus(&server);
    test_resize(&server);
    comp_seat_keymap_fini(&server);
    wl_display_destroy(server.display);
    pixman_region32_fini(&server.damage);
    return 0;
}
