/*
 * OKCOMP1: the control socket sessiond drives the compositor through
 * (docs/plans/DESKTOP_CONTRACT.md).
 *
 *   OKCOMP1 GREETER uid=U        OKCOMP1 OK display=PATH
 *   OKCOMP1 START id=N uid=U     OKCOMP1 OK display=PATH
 *   OKCOMP1 LOCK id=N            OKCOMP1 OK
 *   OKCOMP1 UNLOCK id=N          OKCOMP1 OK
 *   OKCOMP1 END id=N             OKCOMP1 OK
 *   OKCOMP1 STATUS               OKCOMP1 STATUS active=N locked=0|1 greeter=0|1 sessions=N ready=0|1
 *   refused                      OKCOMP1 ERROR code=NAME
 *   unsolicited                  OKCOMP1 EVENT ready id=N | OKCOMP1 EVENT idle seconds=N
 *
 * One connection, root's; a new one replaces it. Requests are carried out one
 * after the other: while LOCK waits for its frame or END for its clients, the
 * following lines wait in the buffer, so replies keep the order. A lost
 * connection drops the replies and events only: a lock, an ending session and
 * everything shown stay as they are.
 *
 * LOCK hides the session at once (no input, not composed) and answers when a
 * frame composed after that was presented, never for a frame that was already
 * on its way. Without the seat lease the first frame of the next one is
 * composed without the session; the answer waits until the kernel says that
 * the last picture is off the screen, which is at once unless a blank failed.
 *
 * Codes: invalid (not a request), unknown (no such session), exists (another
 * uid's greeter, a used id), busy (too many sessions), failed (a system call;
 * its errno is in the compositor's log).
 */
#define _GNU_SOURCE
#include "../seat/seat_protocol.h"
#include "backend.h"
#include "compositor.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONTROL_LINE 160 /* the LF included */
#define CONTROL_SESSIONS 8
#define DARK_MS 50 /* between questions whether the old picture is gone */

enum pending
{
    PENDING_NONE,
    PENDING_LOCK,
    PENDING_END
};

static struct
{
    int listen_fd, fd;
    struct wl_event_source *listen_source, *source, *dark;
    char path[108];
    char input[8 * CONTROL_LINE];
    size_t used;
    enum pending pending;
    uint32_t pending_id;
    uint32_t lock_frame; /* the first frame composed after LOCK */
} control = {.listen_fd = -1, .fd = -1};

static void disconnect(const char* why)
{
    if (control.fd < 0)
    {
        return;
    }
    wl_event_source_remove(control.source);
    close(control.fd);
    control.source = NULL;
    control.fd = -1;
    control.used = 0;
    control.pending = PENDING_NONE;
    comp_log("OK_COMPOSITOR control=disconnected reason=%s\n", why);
}

/* A peer that does not read its few short lines loses the connection. */
static void send_line(const char* line)
{
    size_t length = strlen(line);
    if (control.fd >= 0 && send(control.fd, line, length, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)length)
    {
        disconnect("write");
    }
}

static void send_error(const char* code)
{
    char line[64];
    snprintf(line, sizeof(line), "OKCOMP1 ERROR code=%s\n", code);
    comp_log("OK_COMPOSITOR control=refused code=%s\n", code);
    send_line(line);
}

static void send_display(const struct comp_session* session)
{
    char line[CONTROL_LINE];
    snprintf(line, sizeof(line), "OKCOMP1 OK display=%s\n", session->path);
    send_line(line);
}

static unsigned user_sessions(struct comp_server* server)
{
    unsigned count = 0;
    struct comp_session* session;
    wl_list_for_each(session, &server->sessions, link) count += session->kind == COMP_SESSION_USER;
    return count;
}

/* Requests */

static struct comp_session* open_session(
    struct comp_server* server,
    enum comp_session_kind kind,
    uint32_t id,
    uid_t uid,
    const char* name
)
{
    char path[108];
    int length = snprintf(path, sizeof(path), "%s/%s", server->session_dir, name);
    if (length < 0 || (size_t)length >= sizeof(path))
    {
        send_error("failed");
        return NULL;
    }
    struct comp_session* session = comp_session_create(server, kind, id, uid, path);
    if (!session)
    {
        comp_log("OK_COMPOSITOR session=failed path=%s errno=%d\n", path, errno);
        send_error("failed");
    }
    return session;
}

static void request_greeter(struct comp_server* server, uid_t uid)
{
    if (server->greeter && server->greeter->uid != uid)
    {
        send_error("exists");
        return;
    }
    if (!server->greeter)
    {
        server->greeter = open_session(server, COMP_SESSION_GREETER, 0, uid, "greeter");
        if (!server->greeter)
        {
            return;
        }
        comp_session_update_shown(server);
    }
    send_display(server->greeter);
}

static void request_start(struct comp_server* server, uint32_t id, uid_t uid)
{
    if (comp_session_find(server, id))
    {
        send_error("exists");
        return;
    }
    if (user_sessions(server) >= CONTROL_SESSIONS)
    {
        send_error("busy");
        return;
    }
    char name[24];
    snprintf(name, sizeof(name), "session-%u", id);
    struct comp_session* session = open_session(server, COMP_SESSION_USER, id, uid, name);
    if (!session)
    {
        return;
    }
    server->active = session;
    comp_session_update_shown(server);
    send_display(session);
}

static void request_lock(struct comp_server* server, struct comp_session* session)
{
    session->locked = 1;
    comp_selection_withhold(&session->selection, 1);
    comp_session_update_shown(server);
    comp_log("OK_COMPOSITOR locked id=%u\n", session->id);
    /* The next repaint is the first without the session; a frame now in
     * flight has the previous number. */
    control.pending = PENDING_LOCK;
    control.pending_id = session->id;
    comp_new_picture(server);
    control.lock_frame = server->picture_frame;
    comp_control_suspended(server);
}

static void request_unlock(struct comp_server* server, struct comp_session* session)
{
    session->locked = 0;
    comp_selection_withhold(&session->selection, 0);
    server->active = session;
    comp_log("OK_COMPOSITOR unlocked id=%u\n", session->id);
    comp_session_update_shown(server);
    send_line("OKCOMP1 OK\n");
}

/* " key=N" at *at with a canonical decimal up to `limit`; advances *at. */
static int number(const char* line, size_t* at, const char* key, uint64_t limit, uint64_t* value)
{
    size_t start = *at, length = strlen(key);
    if (line[start] != ' ' || strncmp(line + start + 1, key, length) || line[start + 1 + length] != '=')
    {
        return -1;
    }
    start += length + 2;
    size_t end = start + strspn(line + start, "0123456789");
    if (sp_unsigned(line + start, end - start, limit, value) != 0)
    {
        return -1;
    }
    *at = end;
    return 0;
}

static int request_with_id(const char* text, const char* verb, uint64_t* id)
{
    size_t at = strlen(verb);
    return !strncmp(text, verb, at) && !number(text, &at, "id", UINT32_MAX, id) && *id && !text[at];
}

/* One request, without its LF. */
static void handle(struct comp_server* server, const char* line)
{
    uint64_t id = 0, uid = 0;
    const uint64_t uid_limit = UINT32_MAX - 1u; /* (uid_t)-1 is no user */
    if (strncmp(line, "OKCOMP1 ", 8))
    {
        send_error("invalid");
        return;
    }
    const char* text = line + 8;
    size_t at = 7;
    if (!strcmp(text, "STATUS"))
    {
        char reply[CONTROL_LINE];
        snprintf(
            reply,
            sizeof(reply),
            "OKCOMP1 STATUS active=%u locked=%d greeter=%d sessions=%u ready=%d\n",
            server->active ? server->active->id : 0,
            server->active ? server->active->locked : 0,
            server->greeter != NULL,
            user_sessions(server),
            server->active && server->active->ready
        );
        send_line(reply);
        return;
    }
    if (!strncmp(text, "GREETER", 7) && !number(text, &at, "uid", uid_limit, &uid) && !text[at])
    {
        request_greeter(server, (uid_t)uid);
        return;
    }
    at = 5;
    if (!strncmp(text, "START", 5) && !number(text, &at, "id", UINT32_MAX, &id) && id
        && !number(text, &at, "uid", uid_limit, &uid) && !text[at])
    {
        request_start(server, (uint32_t)id, (uid_t)uid);
        return;
    }
    const int lock = request_with_id(text, "LOCK", &id), unlock = !lock && request_with_id(text, "UNLOCK", &id);
    if (!lock && !unlock && !request_with_id(text, "END", &id))
    {
        send_error("invalid");
        return;
    }
    struct comp_session* session = comp_session_find(server, (uint32_t)id);
    if (!session || (session->ending && (lock || unlock)))
    {
        send_error("unknown");
    }
    else if (lock)
    {
        request_lock(server, session);
    }
    else if (unlock)
    {
        request_unlock(server, session);
    }
    else
    {
        control.pending = PENDING_END;
        control.pending_id = session->id;
        /* A repeated END joins the existing grace period. */
        if (!session->ending)
        {
            comp_session_end(session);
        }
    }
}

/* Carries out the buffered lines up to one that has to wait. */
static void serve(struct comp_server* server)
{
    while (control.fd >= 0 && control.pending == PENDING_NONE && control.used)
    {
        char* end = memchr(control.input, '\n', control.used);
        size_t length = end ? (size_t)(end - control.input) : control.used;
        if (length >= CONTROL_LINE)
        {
            /* No line boundary to go on from. */
            send_error("invalid");
            disconnect("oversized");
            return;
        }
        if (!end)
        {
            return;
        }
        char line[CONTROL_LINE];
        memcpy(line, control.input, length);
        line[length] = '\0';
        control.used -= length + 1;
        memmove(control.input, end + 1, control.used);
        if (strlen(line) != length)
        {
            send_error("invalid"); /* a NUL inside */
        }
        else
        {
            handle(server, line);
        }
    }
}

static int control_readable(int fd, uint32_t mask, void* data)
{
    struct comp_server* server = data;
    if (control.used == sizeof(control.input))
    {
        /* Eight lines wait behind one request: not a client of this protocol. */
        disconnect("flooded");
        return 0;
    }
    ssize_t count = recv(fd, control.input + control.used, sizeof(control.input) - control.used, MSG_DONTWAIT);
    if (count < 0 && (errno == EAGAIN || errno == EINTR) && !(mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)))
    {
        return 0;
    }
    if (count <= 0)
    {
        disconnect("eof");
        return 0;
    }
    control.used += (size_t)count;
    serve(server);
    return 0;
}

static int control_accept(int fd, uint32_t mask, void* data)
{
    (void)mask;
    struct comp_server* server = data;
    int peer = comp_accept(fd, SOCK_NONBLOCK);
    if (peer < 0)
    {
        return 0;
    }
    struct ucred credentials;
    socklen_t length = sizeof(credentials);
    if (getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0 || length != sizeof(credentials)
        || credentials.uid != server->control_uid)
    {
        comp_log(
            "OK_COMPOSITOR control=refused-peer uid=%ld\n",
            length == sizeof(credentials) ? (long)credentials.uid : -1L
        );
        close(peer);
        return 0;
    }
    disconnect("replaced");
    control.source = wl_event_loop_add_fd(server->loop, peer, WL_EVENT_READABLE, control_readable, server);
    if (!control.source)
    {
        close(peer);
        return 0;
    }
    control.fd = peer;
    comp_log("OK_COMPOSITOR control=connected pid=%d\n", (int)credentials.pid);
    return 0;
}

/* Events and deferred replies */

void comp_control_ready(struct comp_session* session)
{
    char line[64];
    snprintf(line, sizeof(line), "OKCOMP1 EVENT ready id=%u\n", session->id);
    send_line(line);
}

void comp_control_idle(struct comp_server* server, uint32_t seconds)
{
    (void)server;
    char line[64];
    snprintf(line, sizeof(line), "OKCOMP1 EVENT idle seconds=%u\n", seconds);
    send_line(line);
}

void comp_control_ended(struct comp_server* server, uint32_t id)
{
    if (control.pending != PENDING_END || control.pending_id != id)
    {
        return;
    }
    control.pending = PENDING_NONE;
    send_line("OKCOMP1 OK\n");
    serve(server);
}

static void lock_done(struct comp_server* server, const char* how)
{
    comp_log("OK_COMPOSITOR lock=answered id=%u after=%s frame=%u\n", control.pending_id, how, server->frame_serial);
    control.pending = PENDING_NONE;
    send_line("OKCOMP1 OK\n");
    serve(server);
}

void comp_control_presented(struct comp_server* server, uint32_t serial)
{
    if (control.pending == PENDING_LOCK && (int32_t)(serial - control.lock_frame) >= 0)
    {
        lock_done(server, "frame");
    }
}

void comp_control_suspended(struct comp_server* server)
{
    if (control.pending != PENDING_LOCK || server->lease_held || server->quit)
    {
        return; /* a new lease answers with its first frame */
    }
    if (backend_dark(server))
    {
        lock_done(server, "suspend");
    }
    else
    {
        wl_event_source_timer_update(control.dark, DARK_MS);
    }
}

static int dark_tick(void* data)
{
    comp_control_suspended(data);
    return 0;
}

/* The directory and the socket */

/* The directory must be this user's and nobody else's to write: names in it
 * are unlinked and trusted. */
/* /run is a RAM filesystem, whose nodes the kernel does not stat for Linux
 * programs (EOPNOTSUPP). Only its owner may change a node's mode, so for an
 * unprivileged compositor a successful fchmod is the same check. */
static int claim_directory(const char* path)
{
    if (geteuid() == 0)
    {
        errno = EOPNOTSUPP; /* root may change anybody's */
        return -1;
    }
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    int result = fchmod(fd, 0711), error = errno;
    close(fd);
    errno = error;
    return result;
}

static int check_directory(const char* path)
{
    struct stat info;
    if (stat(path, &info) != 0)
    {
        if (errno == EOPNOTSUPP)
        {
            return claim_directory(path);
        }
        if (errno != ENOENT || mkdir(path, 0711) != 0 || chmod(path, 0711) != 0 || stat(path, &info) != 0)
        {
            return -1;
        }
    }
    if (!S_ISDIR(info.st_mode))
    {
        errno = ENOTDIR;
        return -1;
    }
    if (info.st_uid != geteuid() || (info.st_mode & 022))
    {
        errno = EPERM;
        return -1;
    }
    return 0;
}

int comp_control_init(struct comp_server* server)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    int length = snprintf(control.path, sizeof(control.path), "%s/control", server->session_dir);
    if (length < 0 || (size_t)length >= sizeof(address.sun_path))
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (check_directory(server->session_dir) != 0)
    {
        comp_log("OK_COMPOSITOR control=unavailable step=directory errno=%d path=%s\n", errno, server->session_dir);
        return -1;
    }
    strcpy(address.sun_path, control.path);
    /* Another compositor that still answers keeps its sockets. */
    int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe < 0)
    {
        return -1;
    }
    int alive = connect(probe, (struct sockaddr*)&address, sizeof(address)) == 0;
    close(probe);
    if (alive)
    {
        errno = EADDRINUSE;
        return -1;
    }
    unlink(control.path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return -1;
    }
    mode_t previous = umask(0077);
    int bound = bind(fd, (struct sockaddr*)&address, sizeof(address));
    int error = errno;
    umask(previous);
    const char* step = bound != 0 ? "bind" : listen(fd, 4) != 0 ? "listen" : NULL;
    if (!step
        && !(control.listen_source = wl_event_loop_add_fd(server->loop, fd, WL_EVENT_READABLE, control_accept, server)))
    {
        step = "poll";
    }
    if (step)
    {
        error = bound != 0 ? error : errno;
        comp_log("OK_COMPOSITOR control=unavailable step=%s errno=%d path=%s\n", step, error, control.path);
        close(fd);
        if (bound == 0)
        {
            unlink(control.path);
        }
        errno = error;
        return -1;
    }
    control.listen_fd = fd;
    control.dark = wl_event_loop_add_timer(server->loop, dark_tick, server);
    if (!control.dark)
    {
        comp_control_fini(server);
        return -1;
    }
    return 0;
}

void comp_control_fini(struct comp_server* server)
{
    (void)server;
    if (control.listen_fd < 0)
    {
        return;
    }
    disconnect("exit");
    if (control.dark)
    {
        wl_event_source_remove(control.dark);
        control.dark = NULL;
    }
    wl_event_source_remove(control.listen_source);
    close(control.listen_fd);
    unlink(control.path);
    control.listen_fd = -1;
}
