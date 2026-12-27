/* Exercise session changes without opening sockets or a display. */
#define main compositor_main
#include "../../apps/compositor/main.c"
#undef main

#include <assert.h>

void test_buffers(void);
void test_resize(struct comp_server* server);

static void init_session(struct comp_session* session, struct comp_server* server)
{
    session->server = server;
    wl_list_init(&session->stack);
    wl_list_init(&session->input_popups);
    for (int i = 0; i < COMP_LAYERS; ++i)
    {
        wl_list_init(&session->layers[i]);
    }
}

int main(void)
{
    struct comp_session login = {.kind = COMP_SESSION_GREETER}, user = {.kind = COMP_SESSION_USER, .ready = 1};
    struct comp_server server = {.width = 100, .height = 80, .lease_held = 1, .greeter = &login, .shown = &login};
    init_session(&login, &server);
    init_session(&user, &server);
    pixman_region32_init(&server.damage);
    comp_seat_input(&server, 0, COMP_EV_KEY, COMP_BTN_LEFT, 1, 0);
    comp_seat_input(&server, 1, COMP_EV_REL, COMP_REL_X, 0, 0);
    server.active = &user;
    comp_session_update_shown(&server);
    assert(server.shown == &user);
    assert(!server.seat.pending[0].buttons);
    comp_seat_input(&server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, 0);
    assert(!server.seat.buttons_down);
    comp_seat_input(&server, 1, COMP_EV_REL, COMP_REL_X, 7, 0);
    comp_seat_input(&server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, 0);
    assert(!server.seat.pointer_x);
    for (unsigned i = 0; i < 3; ++i)
    {
        comp_seat_input(&server, i, COMP_EV_REL, COMP_REL_X, 1, 0);
        comp_session_update_shown(&server);
        comp_seat_input(&server, i, COMP_EV_SYN, COMP_SYN_REPORT, 0, 0);
        assert(server.seat.pointer_x == wl_fixed_from_int((int)i + 1));
    }
    test_buffers();
    test_resize(&server);
    pixman_region32_fini(&server.damage);
    return 0;
}
