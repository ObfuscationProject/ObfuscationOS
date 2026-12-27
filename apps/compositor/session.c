/*
 * Sessions: the clients behind one Wayland socket and everything they own.
 *
 * The greeter and each user session have a socket of their own in the session
 * directory (docs/plans/DESKTOP_CONTRACT.md); a peer whose SO_PEERCRED uid is
 * not the socket's is closed at accept, before it can send a request. The
 * `-- CLIENT` mode has one local session behind libwayland's own socket.
 *
 * comp_session_update_shown is the one place that decides what the screen
 * shows and who gets input: nothing without the seat lease; the active user
 * session once it mapped a surface and while it is unlocked; the greeter
 * otherwise. Everything else (render.c, seat.c, window.c) looks only at
 * comp_server.shown, so a locked or foreign session cannot be composed or
 * typed into by forgetting a check.
 */
#define _GNU_SOURCE
#include "compositor.h"
#include "text_input.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

#define SESSION_CLIENTS 64
#define END_GRACE_MS 5000

static const char* kind_name(const struct comp_session* session)
{
    return session->kind == COMP_SESSION_GREETER ? "greeter" : session->kind == COMP_SESSION_USER ? "user" : "local";
}

/* Clients */

struct comp_session* comp_session_of(struct wl_client* client)
{
    struct comp_client* record = wl_client_get_user_data(client);
    return record ? record->session : NULL;
}

static void client_destroyed(struct wl_listener* listener, void* data)
{
    (void)data;
    /* The late listener: the client's resources are gone, and used the session until now. */
    struct comp_client* record = wl_container_of(listener, record, destroy);
    wl_list_remove(&record->link);
    --record->session->client_count;
    free(record);
}

/* Every client of the display passes here from inside wl_client_create,
 * before any request of it is read. */
static void client_created(struct wl_listener* listener, void* data)
{
    struct comp_server* server = wl_container_of(listener, server, client_created);
    struct wl_client* client = data;
    struct comp_session* session = server->accepting ? server->accepting : server->local;
    struct comp_client* record = session ? calloc(1, sizeof(*record)) : NULL;
    if (!record)
    {
        wl_client_post_no_memory(client); /* no session: it can do nothing */
        return;
    }
    record->session = session;
    record->client = client;
    wl_client_get_credentials(client, &record->pid, NULL, NULL);
    record->destroy.notify = client_destroyed;
    wl_client_add_destroy_late_listener(client, &record->destroy);
    wl_client_set_user_data(client, record, NULL);
    wl_list_insert(session->clients.prev, &record->link);
    ++session->client_count;
}

static int reserve = -1; /* given up to accept, and close, a peer without room for it */
/* Descriptors kept free for those that clients pass (pools, clipboard pipes)
 * and for keymaps: with none left, a message of an admitted client fails. */
#define SPARE_DESCRIPTORS 8

static bool room_beyond(int fd)
{
    /* The lowest free descriptor is used first, so those above are free. */
    int spare = fcntl(fd, F_DUPFD_CLOEXEC, fd + SPARE_DESCRIPTORS);
    if (spare < 0)
    {
        return false;
    }
    close(spare);
    return true;
}

int comp_accept(int fd, int flags)
{
    int peer = accept4(fd, NULL, NULL, SOCK_CLOEXEC | flags);
    if (peer >= 0 || (errno != EMFILE && errno != ENFILE))
    {
        return peer;
    }
    comp_log("OK_COMPOSITOR client=refused reason=descriptors errno=%d\n", errno);
    if (reserve >= 0)
    {
        close(reserve);
        peer = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
        if (peer >= 0)
        {
            close(peer);
        }
        reserve = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }
    return -1;
}

static int session_accept(int fd, uint32_t mask, void* data)
{
    (void)mask;
    struct comp_session* session = data;
    struct comp_server* server = session->server;
    int peer = comp_accept(fd, 0);
    if (peer < 0)
    {
        return 0;
    }
    if (!room_beyond(peer))
    {
        close(peer);
        comp_log("OK_COMPOSITOR client=refused reason=descriptors errno=%d\n", EMFILE);
        return 0;
    }
    struct ucred credentials;
    socklen_t length = sizeof(credentials);
    if (getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0 || length != sizeof(credentials)
        || credentials.uid != session->uid || session->ending || session->client_count >= SESSION_CLIENTS)
    {
        comp_log(
            "OK_COMPOSITOR client=refused session=%s id=%u uid=%ld expected=%ld\n",
            kind_name(session),
            session->id,
            length == sizeof(credentials) ? (long)credentials.uid : -1L,
            (long)session->uid
        );
        close(peer);
        return 0;
    }
    server->accepting = session;
    struct wl_client* client = wl_client_create(server->display, peer);
    server->accepting = NULL;
    if (!client)
    {
        comp_log("OK_COMPOSITOR client=refused reason=create errno=%d\n", errno);
        close(peer);
        return 0;
    }
    comp_log(
        "OK_COMPOSITOR client=accepted session=%s id=%u pid=%d\n",
        kind_name(session),
        session->id,
        (int)credentials.pid
    );
    return 0;
}

/* Sessions */

static int session_listen(struct comp_session* session, const char* path)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(address.sun_path))
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(address.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    /* A stale name: the directory is this process's alone (control.c checked it). */
    unlink(path);
    /* Anybody may connect; SO_PEERCRED decides. */
    mode_t previous = umask(0);
    int bound = bind(fd, (struct sockaddr*)&address, sizeof(address));
    int error = errno;
    umask(previous);
    if (bound != 0)
    {
        close(fd);
        errno = error;
        return -1;
    }
    strcpy(session->path, path);
    if (listen(fd, 16) != 0
        || !(
            session->listen_source =
                wl_event_loop_add_fd(session->server->loop, fd, WL_EVENT_READABLE, session_accept, session)
        ))
    {
        error = errno;
        close(fd);
        unlink(path);
        session->path[0] = '\0';
        errno = error;
        return -1;
    }
    session->listen_fd = fd;
    return 0;
}

static int end_timeout(void* data);

struct comp_session* comp_session_create(
    struct comp_server* server,
    enum comp_session_kind kind,
    uint32_t id,
    uid_t uid,
    const char* path
)
{
    struct comp_session* session = calloc(1, sizeof(*session));
    if (!session)
    {
        return NULL;
    }
    session->server = server;
    session->kind = kind;
    session->id = id;
    session->uid = uid;
    session->listen_fd = -1;
    wl_list_init(&session->clients);
    wl_list_init(&session->stack);
    for (int layer = 0; layer < COMP_LAYERS; ++layer)
    {
        wl_list_init(&session->layers[layer]);
    }
    wl_list_init(&session->toplevel_lists);
    wl_list_init(&session->text_inputs);
    wl_list_init(&session->input_popups);
    comp_selection_init(&session->selection);
    session->usable[2] = (int)server->width;
    session->usable[3] = (int)server->height;
    session->end_timer = wl_event_loop_add_timer(server->loop, end_timeout, session);
    if (!session->end_timer || (path && session_listen(session, path) != 0))
    {
        int error = errno;
        if (session->end_timer)
        {
            wl_event_source_remove(session->end_timer);
        }
        free(session);
        errno = error;
        return NULL;
    }
    wl_list_insert(server->sessions.prev, &session->link);
    comp_log("OK_COMPOSITOR session=created kind=%s id=%u uid=%ld\n", kind_name(session), id, (long)uid);
    return session;
}

struct comp_session* comp_session_find(struct comp_server* server, uint32_t id)
{
    struct comp_session* session;
    wl_list_for_each(session, &server->sessions, link)
    {
        if (session->kind == COMP_SESSION_USER && session->id == id)
        {
            return session;
        }
    }
    return NULL;
}

void comp_session_destroy(struct comp_session* session)
{
    struct comp_server* server = session->server;
    if (session->listen_source)
    {
        wl_event_source_remove(session->listen_source);
    }
    if (session->listen_fd >= 0)
    {
        close(session->listen_fd);
    }
    if (session->path[0])
    {
        unlink(session->path);
    }
    struct comp_client *record, *next;
    wl_list_for_each_safe(record, next, &session->clients, link) wl_client_destroy(record->client);
    comp_selection_fini(&session->selection);
    if (server->active == session)
    {
        server->active = NULL;
    }
    if (server->greeter == session)
    {
        server->greeter = NULL;
    }
    if (server->local == session)
    {
        server->local = NULL;
    }
    comp_session_update_shown(server);
    wl_event_source_remove(session->end_timer);
    wl_list_remove(&session->link);
    comp_log("OK_COMPOSITOR session=destroyed kind=%s id=%u\n", kind_name(session), session->id);
    free(session);
}

/* END: ask, wait, destroy. */

static int has_toplevels(struct comp_session* session)
{
    struct comp_surface* surface;
    wl_list_for_each(surface, &session->stack, stack_link)
    {
        if (surface->role == COMP_ROLE_TOPLEVEL)
        {
            return 1;
        }
    }
    return 0;
}

static int end_timeout(void* data)
{
    struct comp_session* session = data;
    struct comp_server* server = session->server;
    uint32_t id = session->id;
    comp_log("OK_COMPOSITOR session=ending id=%u toplevels=%s\n", id, has_toplevels(session) ? "left" : "closed");
    comp_session_destroy(session);
    comp_control_ended(server, id);
    return 0;
}

void comp_session_end(struct comp_session* session)
{
    struct comp_surface* surface;
    session->ending = 1;
    wl_list_for_each(surface, &session->stack, stack_link)
    {
        if (surface->role == COMP_ROLE_TOPLEVEL)
        {
            comp_xdg_close(surface);
        }
    }
    /* Destroying clients waits for the timer even when nothing is left: this
     * may run inside one of their requests. */
    wl_event_source_timer_update(session->end_timer, has_toplevels(session) ? END_GRACE_MS : 1);
}

void comp_session_surface_mapped(struct comp_session* session)
{
    if (session->ready)
    {
        return;
    }
    session->ready = 1;
    comp_log("OK_COMPOSITOR session=ready kind=%s id=%u\n", kind_name(session), session->id);
    if (session->kind == COMP_SESSION_USER)
    {
        comp_control_ready(session);
    }
    comp_session_update_shown(session->server);
}

void comp_session_surface_unmapped(struct comp_session* session)
{
    if (session->ending && !has_toplevels(session))
    {
        wl_event_source_timer_update(session->end_timer, 1);
    }
}

/* What the screen shows */

void comp_session_update_shown(struct comp_server* server)
{
    struct comp_session* next = NULL;
    if (server->lease_held)
    {
        struct comp_session* active = server->active;
        if (server->local)
        {
            next = server->local;
        }
        else if (active && active->ready && !active->locked)
        {
            next = active;
        }
        else
        {
            next = server->greeter;
        }
    }
    if (next == server->shown)
    {
        return;
    }
    comp_modes_cancel(server);
    /* The leaving session loses the grab, the keyboard, the pointer and its
     * cursor image before the other one gets any of them. */
    if (server->seat.grab != COMP_GRAB_NONE)
    {
        comp_window_grab_end(server, comp_now_ms());
    }
    if (server->shown)
    {
        comp_input_method_hidden(server->shown);
    }
    comp_seat_focus_keyboard(server, NULL);
    comp_seat_release_pointer(server);
    /* Discard both halves of a report split by the switch. */
    for (unsigned i = 0; i < COMP_MAX_DEVICES; ++i)
    {
        struct comp_pointer_frame* frame = &server->seat.pending[i];
        if (frame->started)
        {
            *frame = (struct comp_pointer_frame){.discard = 1};
        }
    }
    /* Nor does a press of the other session hold a grab in this one: its
     * release may be what was discarded. A key stays down, for the modifiers;
     * its release goes to nobody, as no press was sent here. */
    memset(server->seat.pressed.owners + COMP_BTN_MISC, 0, 0x160u - COMP_BTN_MISC);
    server->seat.last_button_serial = 0;
    server->seat.buttons_down = 0;
    server->shown = next;
    server->last_input_ms = comp_now_ms();
    comp_damage_all(server);
    comp_log("OK_COMPOSITOR shown=%s id=%u\n", next ? kind_name(next) : "none", next ? next->id : 0);
    comp_focus_update(server);
    comp_seat_pointer_update(server, comp_now_ms());
}

int comp_surface_visible(struct comp_surface* surface)
{
    if (surface->session != surface->server->shown || !surface->session)
    {
        return 0;
    }
    struct comp_surface* root = comp_surface_root(surface);
    return !root || !root->xdg || !root->xdg->minimized;
}

/* Idle time: EVENT idle at every whole period without input while a user
 * session is shown. sessiond decides when that is long enough to lock. */
static int idle_tick(void* data)
{
    struct comp_server* server = data;
    uint32_t period = server->idle_period_ms, idle = comp_now_ms() - server->last_input_ms;
    if (server->shown && server->shown == server->active && idle >= period)
    {
        comp_control_idle(server, idle / period * (period / 1000u));
        wl_event_source_timer_update(server->idle_timer, (int)(period - idle % period));
    }
    else
    {
        wl_event_source_timer_update(server->idle_timer, (int)(idle < period ? period - idle : period));
    }
    return 0;
}

int comp_session_init(struct comp_server* server)
{
    wl_list_init(&server->sessions);
    server->client_created.notify = client_created;
    wl_display_add_client_created_listener(server->display, &server->client_created);
    reserve = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (!server->idle_period_ms)
    {
        return 0;
    }
    server->last_input_ms = comp_now_ms();
    server->idle_timer = wl_event_loop_add_timer(server->loop, idle_tick, server);
    if (!server->idle_timer)
    {
        return -1;
    }
    wl_event_source_timer_update(server->idle_timer, (int)server->idle_period_ms);
    return 0;
}

void comp_session_fini(struct comp_server* server)
{
    struct comp_session *session, *next;
    wl_list_for_each_safe(session, next, &server->sessions, link) comp_session_destroy(session);
    if (server->idle_timer)
    {
        wl_event_source_remove(server->idle_timer);
    }
    wl_list_remove(&server->client_created.link);
    if (reserve >= 0)
    {
        close(reserve);
    }
}
