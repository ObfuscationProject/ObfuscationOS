/*
 * The seatd client (docs/SEAT_SESSION.md, "Compositor contract"): when this
 * process may hold the seat0 lease.
 *
 * It registers with OPEN, takes the lease on ENABLE, reports its first frame and on
 * DISABLE stops composing, gives the lease back and acknowledges, all inside
 * the event's handler, far below seatd's 2 s. The sockets and sessions stay
 * while the lease is away: nothing is composed and no input arrives. When
 * seatd goes away the lease is released and the client reconnects until a new
 * seatd answers.
 *
 * The rescue chord (Ctrl+Alt+Backspace) takes the lease away in the kernel
 * without seatd. The compositor then keeps its sessions, leaves the screen to
 * the rescue console and tells seatd (REVOKED, visible as errno=13 in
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
#define WAIT_MS 5000

/* Around the lease */

void comp_seat_resume(struct comp_server* server)
{
    server->lease_held = 1;
    comp_modes_resume(server);
    server->cursor_drawn = 0;
    server->cursor_changed = 1;
    comp_session_update_shown(server);
    comp_new_picture(server);
}

void comp_seat_suspend(struct comp_server* server)
{
    /* Never start a synchronous mode change on the DISABLE path. */
    server->lease_held = 0;
    comp_modes_cancel(server);
    comp_seat_reset_input(server);
    server->activation.busy = 0;
    /* No vblank comes for the frame in flight; its callbacks go with the next one. */
    server->present_pending = 0;
    server->retry_waiting = server->retry_ms = 0;
    wl_event_source_timer_update(server->present_watchdog, 0);
    comp_session_update_shown(server);
}

/* seatd */

static struct
{
    int fd;
    struct wl_event_source* source;
    struct wl_event_source *reconnect, *waiting;
    char input[2 * SP_LINE];
    size_t used;
    uint64_t grant; /* the ENABLE in force, 0: none */
    int complained, confirmed;
} seat = {.fd = -1};

static void schedule_connect(void)
{
    wl_event_source_timer_update(seat.reconnect, RECONNECT_MS);
}

static int say(struct comp_server* server, const struct sp_message* message);

/* Every lease ends here, so a chord is reported before anything else is said
 * about its grant, whoever noticed it. Returns 1 if there was one. */
static int release(struct comp_server* server)
{
    if (backend_release(server) <= 0)
    {
        return 0;
    }
    struct sp_message report = {.kind = SP_REVOKED, .grant = seat.grant};
    if (seat.fd >= 0 && seat.grant && !say(server, &report) && server->ready_fd >= 0)
    {
        /* The grant can stay outstanding throughout a rescue hold. */
        wl_event_source_timer_update(seat.waiting, WAIT_MS);
    }
    return 1;
}

static int give_back(struct comp_server* server, const char* why)
{
    if (server->lease_held)
    {
        comp_seat_suspend(server);
        int revoked = release(server);
        comp_log("OK_COMPOSITOR seat=released reason=%s\n", why);
        comp_control_suspended(server);
        return revoked;
    }
    return 0;
}

/* Closes the connection, whose end is also the end of the grant. */
static void lose(struct comp_server* server, const char* why)
{
    give_back(server, why);
    seat.grant = 0;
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
    seat.confirmed = 0;
    if (backend_acquire(server) != 0)
    {
        int error = errno;
        if (release(server) || server->quit)
        {
            return;
        }
        /* A lease taken around seatd, or a holder that is not gone yet. */
        struct sp_message report = {.kind = SP_ACQUIRE_FAILED, .grant = seat.grant, .error = (uint64_t)error};
        comp_log("OK_COMPOSITOR seat=refused grant=%llu errno=%d\n", (unsigned long long)seat.grant, error);
        say(server, &report);
        return;
    }
    comp_log(
        "OK_COMPOSITOR seat=enabled grant=%llu generation=%llu\n",
        (unsigned long long)seat.grant,
        (unsigned long long)server->lease_generation
    );
    comp_seat_resume(server);
}

void comp_seat_client_presented(struct comp_server* server)
{
    if (seat.grant && !seat.confirmed && server->lease_held && server->lease_presented)
    {
        struct sp_message report = {.kind = SP_ACQUIRED, .grant = seat.grant, .generation = server->lease_generation};
        seat.confirmed = 1;
        say(server, &report);
    }
}

void comp_seat_client_failed(struct comp_server* server, int error)
{
    if (!server->lease_held)
    {
        return;
    }
    int revoked = give_back(server, "activation-timeout");
    if (!server->seatd_path)
    {
        server->present_failed = 1;
        server->quit = 1;
    }
    else if (!revoked && !server->quit && seat.fd >= 0 && seat.grant)
    {
        struct sp_message report = {.kind = SP_ACQUIRE_FAILED, .grant = seat.grant, .error = (uint64_t)error};
        say(server, &report);
    }
}

void comp_seat_client_revoked(struct comp_server* server)
{
    give_back(server, "rescue-chord");
}

static int waiting_for_grant(void* data)
{
    struct comp_server* server = data;
    if (server->ready_fd >= 0 && seat.fd >= 0 && !server->lease_held)
    {
        if (write(server->ready_fd, "W", 1) != 1)
        {
            server->quit = 1;
            return 0;
        }
        wl_event_source_timer_update(seat.waiting, WAIT_MS);
    }
    return 0;
}

static void handle(struct comp_server* server, const struct sp_message* message)
{
    switch (message->kind)
    {
        case SP_OPENED:
            wl_event_source_timer_update(seat.waiting, WAIT_MS);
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
            if (server->quit || seat.fd < 0)
            {
                return;
            }
            seat.grant = 0;
            struct sp_message acknowledge = {.kind = SP_DISABLED, .grant = message->grant};
            if (!say(server, &acknowledge))
            {
                /* Short retries can keep cancelling the five-second timer. */
                waiting_for_grant(server);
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
    if (count < 0 && (errno == EAGAIN || errno == EINTR || errno == EBUSY)
        && !(mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)))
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
    seat.waiting = wl_event_loop_add_timer(server->loop, waiting_for_grant, server);
    if (!seat.waiting || !seat.reconnect)
    {
        return -1;
    }
    try_connect(server);
    return 0;
}

void comp_seat_client_fini(struct comp_server* server)
{
    give_back(server, "exit");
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
}
