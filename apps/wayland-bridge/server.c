#define _GNU_SOURCE
#include "bridge.h"
#include "text_input.h"

#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

int comp_tracing;

void comp_log(const char* format, ...)
{
}

uint32_t comp_now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint32_t)time.tv_sec * 1000 + (uint32_t)time.tv_nsec / 1000000;
}

struct comp_session* comp_session_of(struct wl_client* client)
{
    struct bridge_peer* peer = wl_client_get_user_data(client);
    return &peer->session;
}

void bridge_fail(struct bridge_peer* peer)
{
    peer->failed = 1;
}

struct resource_charge
{
    struct wl_listener destroy;
    struct bridge_peer* peer;
    int surface;
};

static void refund_resource(struct wl_listener* listener, void* data)
{
    struct resource_charge* charge = wl_container_of(listener, charge, destroy);
    --charge->peer->resources;
    charge->peer->surfaces -= charge->surface;
    free(charge);
}

static void resource_created(struct wl_listener* listener, void* data)
{
    struct bridge_peer* peer = wl_container_of(listener, peer, created);
    int surface = !strcmp(wl_resource_get_class(data), "wl_surface");
    if (peer->resources >= 1024 || (surface && peer->surfaces >= 128))
    {
        wl_client_post_implementation_error(peer->client, "too many live objects");
        bridge_fail(peer);
        return;
    }
    struct resource_charge* charge = calloc(1, sizeof(*charge));
    if (!charge)
    {
        wl_client_post_no_memory(peer->client);
        bridge_fail(peer);
        return;
    }
    charge->destroy.notify = refund_resource;
    charge->peer = peer;
    charge->surface = surface;
    wl_resource_add_destroy_listener(data, &charge->destroy);
    ++peer->resources;
    peer->surfaces += surface;
}

int bridge_read(int fd, uint32_t mask, void* data)
{
    struct bridge_peer* peer = data;
    struct ok_window_event events[16];
    peer->reading = peer->backlog = 1;
    for (unsigned left = 64; left && !peer->failed && !peer->bridge->globals.quit;)
    {
        ssize_t bytes = read(fd, events, (left < 16 ? left : 16) * sizeof(*events));
        if (bytes < 0 && errno == EINTR)
        {
            break;
        }
        if (bytes < 0 && errno == EAGAIN && !(mask & (WL_EVENT_ERROR | WL_EVENT_HANGUP)))
        {
            peer->backlog = 0;
            break;
        }
        if (bytes <= 0 || bytes % (ssize_t)sizeof(*events))
        {
            if (bytes < 0 && errno == ENXIO)
            {
                peer->bridge->globals.quit = 1;
            }
            bridge_fail(peer);
            break;
        }
        for (size_t i = 0; i < (size_t)bytes / sizeof(*events); ++i)
        {
            if (events[i].size != sizeof(*events))
            {
                bridge_fail(peer);
                break;
            }
            --left;
            bridge_event(peer, &events[i]);
            if (peer->failed || peer->bridge->globals.quit)
            {
                break;
            }
        }
    }
    return 0;
}

static void peer_destroy(void* data)
{
    struct bridge_peer* peer = data;
    if (peer->events)
    {
        wl_event_source_remove(peer->events);
    }
    clipboard_finish(peer);
    comp_selection_fini(&peer->session.selection);
    wl_list_remove(&peer->link);
    close(peer->fd);
    free(peer);
}

struct bridge_peer* bridge_add(struct bridge* bridge, int socket, int fd)
{
    struct bridge_peer* peer = calloc(1, sizeof(*peer));
    struct comp_server* globals = &bridge->globals;
    if (!peer || !(peer->client = wl_client_create(globals->display, socket)))
    {
        close(socket);
        close(fd);
        free(peer);
        return NULL;
    }
    uid_t uid;
    wl_client_get_credentials(peer->client, NULL, &uid, NULL);
    if (uid != geteuid())
    {
        wl_client_destroy(peer->client);
        close(fd);
        free(peer);
        return NULL;
    }
    struct comp_server* server = &peer->server;
    peer->bridge = bridge;
    peer->fd = fd;
    bridge->max_pixels = gui_native_budget(fd);
    server->display = globals->display;
    server->loop = globals->loop;
    server->seat = globals->seat;
    wl_list_init(&server->seat.keyboards);
    wl_list_init(&server->seat.pointers);
    wl_list_init(&server->sessions);
    wl_list_init(&server->surfaces);
    struct comp_session* session = &peer->session;
    session->server = server;
    session->kind = COMP_SESSION_USER;
    wl_list_insert(&server->sessions, &session->link);
    wl_list_init(&session->stack);
    wl_list_init(&session->text_inputs);
    comp_selection_init(&session->selection);
    wl_list_insert(&bridge->peers, &peer->link);
    wl_client_set_user_data(peer->client, peer, peer_destroy);
    peer->created.notify = resource_created;
    wl_client_add_resource_created_listener(peer->client, &peer->created);
    return peer;
}

void bridge_finish(struct bridge* bridge)
{
    struct comp_server* server = &bridge->globals;
    wl_display_destroy_clients(server->display);
    if (server->present_watchdog)
    {
        wl_event_source_remove(server->present_watchdog);
    }
    wl_display_destroy(server->display);
    comp_seat_keymap_fini(server);
}

int bridge_init(struct bridge* bridge, const char* xkb_root)
{
    struct comp_server* server = &bridge->globals;
    wl_list_init(&bridge->peers);
    server->display = wl_display_create();
    if (!server->display)
    {
        return -1;
    }
    server->loop = wl_display_get_event_loop(server->display);
    server->xkb_root = xkb_root;
    server->seat.repeat_rate = 25;
    server->seat.repeat_delay = 400;
    server->refresh_mhz = 60000;
    strcpy(server->output_name, "native");
    if (comp_seat_keymap_init(server) || wl_display_init_shm(server->display) || comp_surface_init(server)
        || comp_subcompositor_init(server) || comp_xdg_init(server) || comp_seat_init(server)
        || comp_output_init(server) || comp_text_input_init(server) || comp_data_device_init(server))
    {
        bridge_finish(bridge);
        return -1;
    }
    return 0;
}

int bridge_dispatch(struct bridge* bridge, int timeout)
{
    struct comp_server* globals = &bridge->globals;
    struct bridge_peer *peer, *next;
    wl_list_for_each(peer, &bridge->peers, link) peer->reading = peer->copied = 0;
    if (wl_event_loop_dispatch(globals->loop, timeout) < 0 && errno != EINTR)
    {
        return -2;
    }
    if (globals->quit)
    {
        return -1;
    }
    int wait = -1;
    wl_list_for_each_safe(peer, next, &bridge->peers, link)
    {
        uint32_t now = comp_now_ms();
        /* Keep the accepted hit map until this peer has reached EAGAIN. */
        if (peer->events && !peer->reading && !peer->failed)
        {
            bridge_read(peer->fd, 0, peer);
        }
        if (globals->quit)
        {
            return -1;
        }
        if (peer->backlog && !peer->failed)
        {
            wait = 0;
            continue;
        }
        if (peer->dismissal && !peer->failed)
        {
            bridge_dismiss_pending(peer);
        }
        int delay = peer->failed ? -1 : bridge_paint(peer, now);
        if (peer->failed)
        {
            wl_client_destroy(peer->client);
        }
        if (delay >= 0 && (wait < 0 || delay < wait))
        {
            wait = delay;
        }
    }
    wl_display_flush_clients(globals->display);
    wl_list_for_each(peer, &bridge->peers, link)
    {
        int clip = clipboard_timeout(peer, comp_now_ms());
        if (clip >= 0 && (wait < 0 || clip < wait))
        {
            wait = clip;
        }
    }
    return wait;
}
