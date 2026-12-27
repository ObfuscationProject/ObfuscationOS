/*
 * The seatd client (docs/SEAT_SESSION.md, "Compositor contract"): when this
 * process may hold the seat0 lease.
 *
 * It registers with OPEN, takes the lease on ENABLE and reports it, and on
 * DISABLE stops composing, gives the lease back and acknowledges, all inside
 * the event's handler, far below seatd's 2 s. The sockets and sessions stay
 * while the lease is away: nothing is composed and no input arrives. When
 * seatd goes away the lease is released and the client reconnects until a new
 * seatd answers.
 *
 * The rescue chord (Ctrl+Alt+Backspace) takes the lease away in the kernel
 * without seatd. The compositor then keeps its sessions, leaves the screen to
 * the rescue console and tells seatd (ACQUIRE-FAILED errno=13, visible in
 * `seatctl status`). It does not take the lease back by itself; `seatctl
 * revoke` and then `seatctl switch ID` give it the seat again.
 *
 * Without a seatd path (the `-- CLIENT` mode, the hosted tests) the lease is
 * taken directly at start.
 */
#define _GNU_SOURCE
#include "../seat/seat_protocol.h"
#include "compositor.h"

#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <string.h>

#define RECONNECT_MS 500
#define ACQUIRE_RETRY_MS 1000

/* Around the lease */

void comp_seat_resume(struct comp_server* server)
{
    server->lease_presented = 0;
    server->lease_held = 1;
    server->cursor_drawn = 0;
    server->cursor_changed = 1;
    comp_session_update_shown(server);
    comp_damage_all(server); /* the display showed something else meanwhile */
}

void comp_seat_suspend(struct comp_server* server)
{
    comp_seat_reset_input(server);
    server->lease_held = 0;
    /* No vblank comes for the frame in flight; its callbacks go with the next one. */
    server->present_pending = 0;
    wl_event_source_timer_update(server->present_watchdog, 0);
    comp_session_update_shown(server);
    comp_control_suspended(server);
}

/* seatd */

static struct
{
    int fd;
    struct wl_event_source* source;
    struct wl_event_source *reconnect, *retry, *waiting;
    char input[2 * SP_LINE];
    size_t used;
    uint64_t grant; /* the ENABLE in force, 0: none */
    int complained;
} seat = {.fd = -1};

static void schedule_connect(void)
{
    wl_event_source_timer_update(seat.reconnect, RECONNECT_MS);
}

static void give_back(struct comp_server* server, const char* why)
{
    seat.grant = 0;
    wl_event_source_timer_update(seat.retry, 0);
    if (!server->lease_held)
    {
        return;
    }
    comp_seat_suspend(server);
    backend_release(server);
    comp_log("OK_COMPOSITOR seat=released reason=%s\n", why);
}

/* Closes the connection, whose end is also the end of the grant. */
static void lose(struct comp_server* server, const char* why)
{
    give_back(server, why);
    if (seat.fd >= 0)
    {
        wl_event_source_remove(seat.source);
        close(seat.fd);
        seat.source = NULL;
        seat.fd = -1;
        comp_log("OK_COMPOSITOR seatd=disconnected reason=%s\n", why);
    }
    wl_event_source_timer_update(seat.waiting, 0);
    seat.used = 0;
    schedule_connect();
}

static int say(struct comp_server* server, const struct sp_message* message)
{
    char line[SP_LINE + 1];
    size_t size = sp_encode(message, line, sizeof(line));
    if (size && send(seat.fd, line, size, MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)size)
    {
        return 0;
    }
    lose(server, "write");
    return -1;
}

static void acquire(struct comp_server* server)
{
    struct sp_message report = {.kind = SP_ACQUIRED, .grant = seat.grant};
    if (backend_acquire(server) != 0)
    {
        /* A lease taken around seatd, or a holder that is not gone yet. */
        report.kind = SP_ACQUIRE_FAILED;
        report.error = (uint64_t)errno;
        comp_log("OK_COMPOSITOR seat=refused grant=%llu errno=%d\n", (unsigned long long)seat.grant, errno);
        wl_event_source_timer_update(seat.retry, ACQUIRE_RETRY_MS);
        say(server, &report);
        return;
    }
    report.generation = server->lease_generation;
    comp_log(
        "OK_COMPOSITOR seat=enabled grant=%llu generation=%llu\n",
        (unsigned long long)seat.grant,
        (unsigned long long)server->lease_generation
    );
    comp_seat_resume(server);
    say(server, &report);
}

static int retry_acquire(void* data)
{
    struct comp_server* server = data;
    if (seat.grant && !server->lease_held)
    {
        acquire(server);
    }
    return 0;
}

void comp_seat_client_revoked(struct comp_server* server)
{
    if (!server->lease_held)
    {
        return;
    }
    comp_seat_suspend(server);
    backend_release(server); /* the devices leave the loop; there is no lease left to give back */
    comp_log("OK_COMPOSITOR seat=released reason=rescue-chord\n");
    struct sp_message report = {.kind = SP_ACQUIRE_FAILED, .grant = seat.grant, .error = EACCES};
    if (seat.fd >= 0 && seat.grant)
    {
        say(server, &report);
    }
}

static int waiting_for_grant(void* data)
{
    struct comp_server* server = data;
    if (server->ready_fd >= 0 && seat.fd >= 0 && !seat.grant)
    {
        if (write(server->ready_fd, "W", 1) != 1)
        {
            server->quit = 1;
            return 0;
        }
        wl_event_source_timer_update(seat.waiting, 5000);
    }
    return 0;
}

static void handle(struct comp_server* server, const struct sp_message* message)
{
    switch (message->kind)
    {
        case SP_OPENED:
            wl_event_source_timer_update(seat.waiting, 5000);
            comp_log("OK_COMPOSITOR seatd=opened id=%llu\n", (unsigned long long)message->id);
            return;
        case SP_ENABLE:
            if (server->lease_held)
            {
                lose(server, "enabled-twice");
                return;
            }
            wl_event_source_timer_update(seat.waiting, 0);
            seat.grant = message->grant;
            acquire(server);
            return;
        case SP_DISABLE:
        {
            give_back(server, "disable");
            struct sp_message acknowledge = {.kind = SP_DISABLED, .grant = message->grant};
            if (!say(server, &acknowledge))
            {
                wl_event_source_timer_update(seat.waiting, 5000);
            }
            return;
        }
        default:
            comp_log("OK_COMPOSITOR seatd=refused code=%s\n", message->kind == SP_ERROR ? message->code : "protocol");
            lose(server, "refused");
            return;
    }
}

static int seat_readable(int fd, uint32_t mask, void* data)
{
    struct comp_server* server = data;
    ssize_t count = recv(fd, seat.input + seat.used, sizeof(seat.input) - seat.used, MSG_DONTWAIT);
    if (count < 0 && (errno == EAGAIN || errno == EINTR) && !(mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)))
    {
        return 0;
    }
    if (count <= 0)
    {
        lose(server, "eof");
        return 0;
    }
    seat.used += (size_t)count;
    while (seat.fd >= 0)
    {
        int length = sp_line(seat.input, seat.used);
        if (length == 0)
        {
            return 0;
        }
        struct sp_message message;
        if (length < 0 || sp_parse(seat.input, (size_t)length, &message) != 0)
        {
            lose(server, "malformed");
            return 0;
        }
        seat.used -= (size_t)length;
        memmove(seat.input, seat.input + length, seat.used);
        handle(server, &message);
    }
    return 0;
}

static int connect_seatd(struct comp_server* server)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (strlen(server->seatd_path) >= sizeof(address.sun_path))
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(address.sun_path, server->seatd_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return -1;
    }
    struct ucred credentials;
    socklen_t length = sizeof(credentials);
    if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0
        || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0)
    {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    if (credentials.uid != server->control_uid)
    {
        close(fd);
        errno = EPERM; /* somebody else's socket under that name */
        return -1;
    }
    seat.source = wl_event_loop_add_fd(server->loop, fd, WL_EVENT_READABLE, seat_readable, server);
    if (!seat.source)
    {
        close(fd);
        return -1;
    }
    seat.fd = fd;
    seat.used = 0;
    seat.complained = 0;
    struct sp_message open_request = {.kind = SP_OPEN};
    return say(server, &open_request);
}

static int try_connect(void* data)
{
    struct comp_server* server = data;
    if (seat.fd >= 0 || connect_seatd(server) == 0)
    {
        return 0;
    }
    if (!seat.complained)
    {
        comp_log("OK_COMPOSITOR seatd=unreachable path=%s errno=%d\n", server->seatd_path, errno);
    }
    seat.complained = 1;
    schedule_connect();
    return 0;
}

int comp_seat_client_init(struct comp_server* server)
{
    if (!server->seatd_path)
    {
        if (backend_acquire(server) != 0)
        {
            comp_log("OK_COMPOSITOR fail=acquire errno=%d\n", errno);
            return -1;
        }
        comp_seat_resume(server);
        return 0;
    }
    seat.reconnect = wl_event_loop_add_timer(server->loop, try_connect, server);
    seat.retry = wl_event_loop_add_timer(server->loop, retry_acquire, server);
    seat.waiting = wl_event_loop_add_timer(server->loop, waiting_for_grant, server);
    if (!seat.waiting || !seat.reconnect || !seat.retry)
    {
        return -1;
    }
    try_connect(server);
    return 0;
}

void comp_seat_client_fini(struct comp_server* server)
{
    if (server->lease_held)
    {
        comp_seat_suspend(server);
        backend_release(server);
    }
    /* The connection closes with the process: seatd takes an enabled client
     * that hangs up while it lives for one that kept the lease, and kills it. */
    if (seat.source)
    {
        wl_event_source_remove(seat.source);
    }
    if (seat.reconnect)
    {
        wl_event_source_remove(seat.reconnect);
    }
    if (seat.waiting)
    {
        wl_event_source_remove(seat.waiting);
    }
    if (seat.retry)
    {
        wl_event_source_remove(seat.retry);
    }
}
