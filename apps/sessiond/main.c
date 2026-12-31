/*
 * sessiond: login sessions, their seat and the graphical login
 * (docs/SEAT_SESSION.md, docs/plans/DESKTOP_CONTRACT.md).
 *
 * A root notify service on /run/sessiond.sock (OKSESS1, apps/session). It
 * keeps two kinds of session:
 *
 *  - console sessions: the leader registers itself with CREATE (the console
 *    login does, and sessionctl launch). sessiond binds the record to the
 *    peer's kernel identity, makes /run/user/UID and drops the record when the
 *    leader is gone.
 *  - one graphical session: started here for a user the greeter authenticated.
 *    sessiond is the compositor's control client (OKCOMP1), starts the greeter
 *    while nobody uses the screen, and ends every process of a session.
 *
 * Failures never unlock: a dead greeter is started again (with back-off), a
 * dead session leader ends its session, a dead compositor ends the graphical
 * session, and service death triggers cleanup of both sessions. A
 * compositor that does not answer a request in time is killed, which is then
 * a dead compositor.
 *
 * Children handle account snapshots and password checks (accounts.c) so
 * the loop keeps serving clients during lock waits, disk I/O and PBKDF2.
 *
 * Records (secrets never appear in one):
 *   OK_SESSIOND ready pid=P protocols=OKCOMP1-ready,OKSESS1-enroll-login,desktop-start-fd
 *   OK_SESSIOND event=created id=N uid=U leader=P sid=S tty=NAME runtime=/run/user/U
 *   OK_SESSIOND event=ready|locked|unlocked id=N
 *   OK_SESSIOND event=ending id=N reason=NAME
 *   OK_SESSIOND event=ended id=N leader=P runtime=removed|kept
 *   OK_SESSIOND event=greeter pid=P mode=login|lock
 *   OK_SESSIOND event=greeter-exit pid=P status=S next_ms=MS
 *   OK_SESSIOND event=compositor pid=P | event=compositor-lost pid=P | event=compositor-hung pid=P request=NAME
 *   OK_SESSIOND event=authenticate|unlock|enroll|enroll-login result=NAME
 *   OK_SESSIOND event=accounts request=users|state reason=NAME errno=E lock_ms=N
 *   OK_SESSIOND event=power operation=NAME result=NAME
 */
#include "../init/native_control_client.h"
#include "../lib/child_events.h"
#include "../lib/server_wait.h"
#include "../lib/startup.h"
#include "../login/password.h"
#include "../login/system_users.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "../session/compositor_protocol.h"
#include "../setupd/media.h"
#include "fault.h"
#include "sessiond.h"

struct fault_queue fault_log = {.fd = -1};

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

#ifndef SIGPIPE
#define SIGPIPE 13
#endif

#ifdef SESSIOND_NATIVE
/* The kernel's window service in the compositor's place (desktop.c). */
#include "../gui/session/native.h"
#include "audio.h"
#include "desktop.h"
static int audio_fd = -1;
#define START_CHANNEL "OK_SHELL_START_FD"
#define DISPLAY_PROTOCOL "windows-3,"
#else
#define START_CHANNEL "OK_DESKTOP_START_FD"
#define DISPLAY_PROTOCOL "OKCOMP1-ready,"
#endif

#define GREETER_PROGRAM "/bin/wlgreeter"
#define SESSION_PROGRAM "/bin/wldesktop"

#ifndef SESSIOND_COMPOSITOR_MS
#define SESSIOND_COMPOSITOR_MS 30000
#endif

#ifndef SESSIOND_WORKER_MS
#define SESSIOND_WORKER_MS 3600000 /* first enrollment under heavy emulation */
#endif

enum
{
    REQUEST_MS = 5000, /* a client's whole request line */
    SEAT_MS = 1000,    /* seatd status lookup */
    SWITCH_MS = 8000,  /* includes retirement of the previous holder */
    PROBE_MS = 100,
    CONSOLE_MS = 1000,
    CLIENTS = 12,
    CLIENTS_PER_USER = 5,
    WATCHERS = 6,         /* they never leave: the greeter's own is not counted */
    KEPT_FOR_GREETER = 2, /* its watch and its request */
    ACCEPT_RETRY_MS = 250,
    COMPOSITOR_MS = SESSIOND_COMPOSITOR_MS, /* one answer; LOCK waits for a software-rendered frame */
    RECONNECT_MS = 250,
    READY_MS = 300000, /* desktop startup, then its first surface */
    BACKOFF_MS = 250,
    BACKOFF_CAP_MS = 8000,
    STABLE_MS = 10000,
    IDLE_LOCK_S = 600,
    QUEUE = 8,
    POWER_DRAIN_MS = 40000,
    POWER_REPLY_MS = 12000,
    POWER_TRIES = 5
};

enum waiting
{
    READING,
    WAIT_WORKER,
    WAIT_QUERY,
    WAIT_SEAT,
    WAIT_LIST, /* for the next seat status */
    WAIT_LIST_SENT,
    WAIT_START,
    WAIT_LOCK,
    WAIT_UNLOCK,
    WATCHING
};

struct client
{
    int fd; /* -1: free */
    uint32_t uid;
    enum waiting state;
    uint64_t deadline;
    size_t used;
    char buffer[SS_SECRET_LINE + 1];
};

static struct ss_table table;
static struct client clients[CLIENTS];
static uint64_t now;
static int accounts_ready; /* an administrator exists: that never changes back */

/* The one account check, for the one client that waits for it. It runs while
   its result pipe is open, a refusal's delay included. The child still has to
   exit after its verdict was read and answered; that is no check any more, so
   whoever retypes a password at once is not told `busy`. */
struct account_worker
{
    int fd; /* -1: idle */
    int permit, committing, detached;
    pid_t pid;
    uint64_t deadline;
    enum ss_kind kind;
    struct client* client;
    uint32_t id; /* UNLOCK: the session */
};

static struct account_worker worker = {.fd = -1}, query = {.fd = -1};

static struct
{
    int fd;          /* -1: not connected */
    pid_t pid;       /* the compositor last connected to, until it is known dead */
    uint32_t ending; /* END survives both the connection and the launch. */
    uint64_t retry, deadline;
    enum cp_request pending;
    size_t used;
    char buffer[2 * CP_LINE];

    struct
    {
        enum cp_request request;
        uint32_t id, uid;
        uint64_t deadline;
    } queue[QUEUE];

    unsigned count;
    int fresh; /* native: a request that was not tried yet */
} control = {.fd = -1};

enum launch_phase
{
    LAUNCH_IDLE,
    LAUNCH_REQUESTED,
    LAUNCH_STARTING,
    LAUNCH_RUNNING,
    LAUNCH_CHECKING,
    LAUNCH_SHOWING,
    LAUNCH_FAILED
};

static struct
{
    enum launch_phase phase;
    uint32_t id, uid, gid;
    char name[SS_NAME];
    struct client* requester; /* only it can still open the session */
    pid_t pid;
    int exec_fd;
    uint64_t deadline;
} login;

static int starting(void)
{
    return login.phase == LAUNCH_STARTING;
}

static struct
{
    int leader_alive;
} graphical;

static struct
{
    pid_t pid;   /* 0: not running */
    int lock;    /* its mode */
    uint32_t id; /* the locked session */
    int asked;   /* GREETER is on its way */
    uint64_t started, next;
    unsigned backoff;
} greeter;

static struct
{
    enum nc_operation operation, requested; /* POWEROFF can fall back to HALT */
    unsigned tries;
    uint64_t next, drain_by;
} power;

static void refresh_time(void)
{
    if (st_clock(&now) < 0)
    {
        perror("sessiond: clock");
        _Exit(1);
    }
}

/* Records */

static void emit(struct text_line* t)
{
    text_add(t, "\n");
    text_emit(STDOUT_FILENO, t);
}

static void event_begin(struct text_line* t, const char* name)
{
    text_reset(t);
    text_add(t, "OK_SESSIOND event=");
    text_add(t, name);
}

/* Only the checked session owner can supply a look. Publish exactly the
 * language, never a path or other bytes supplied by the client. */
static void login_word(int dir, const char* name, const char* word)
{
    static const char draft[] = ".login-language";
    (void)unlinkat(dir, draft, 0);
    int fd = openat(dir, draft, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return;
    }
    int failed = write(fd, word, 2) != 2 || fchmod(fd, 0644) || fsync(fd);
    if (close(fd) || failed || renameat(dir, draft, dir, name))
    {
        (void)unlinkat(dir, draft, 0);
    }
}

static void login_language(uint32_t uid, char locale)
{
    int dir = open("/etc/okgui", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (dir < 0)
    {
        return;
    }
    if (!fstat(dir, &st) && !st.st_uid && !st.st_gid && !(st.st_mode & 0022))
    {
        struct text_line name = {0};
        text_u64(text_add(&name, "login-"), uid);
        const char* word = locale == '1' ? "zh" : "en";
        login_word(dir, name.bytes, word);
        login_word(dir, "login-last", word);
        (void)fsync(dir);
    }
    close(dir);
}

static void event_id(const char* name, uint32_t id)
{
    struct text_line t;
    event_begin(&t, name);
    text_kv(&t, "id", id);
    emit(&t);
}

/* Clients */

static void drop(struct client* c)
{
    if (c->fd >= 0)
    {
        close(c->fd);
    }
    ok_password_clear(c->buffer, sizeof(c->buffer));
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

/* A client that does not take its few short lines loses the connection. */
static int send_line(struct client* c, const char* line, size_t size)
{
    ssize_t sent = st_send(c->fd, line, size);
    if (sent == (ssize_t)size)
    {
        return 0;
    }
    if (sent >= 0)
    {
        errno = EIO;
    }
    return -1;
}

static int answer(struct client* c, enum ss_kind kind, uint32_t id, const char* code)
{
    struct ss_message m = {.kind = kind, .id = id};
    char line[SS_LINE + 1];
    if (code)
    {
        memcpy(m.text, code, strlen(code) + 1);
    }
    size_t size = ss_encode(&m, line, sizeof(line));
    int result = size ? send_line(c, line, size) : -1;
    drop(c);
    return result;
}

static void refuse(struct client* c, const char* code)
{
    answer(c, SS_ERROR, 0, code);
}

/* Answer everyone who waits in this state. */
static void answer_waiting(enum waiting state, enum ss_kind kind, uint32_t id, const char* code)
{
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        if (clients[i].fd >= 0 && clients[i].state == state)
        {
            answer(&clients[i], kind, id, code);
        }
    }
}

/* EVENT lines: root and the greeter see all sessions, a user their own. */
static void announce(const char* name, const struct ss_session* s)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OKSESS1 EVENT ");
    text_add(&t, name);
    if (s)
    {
        text_kv(&t, "id", s->id);
    }
    const size_t end = t.size;
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        struct client* c = &clients[i];
        if (c->fd < 0 || c->state != WATCHING)
        {
            continue;
        }
        if (s && c->uid && c->uid != OK_SYSTEM_GREETER_UID && c->uid != s->uid)
        {
            continue;
        }
        t.size = end;
        if (c->uid == OK_SYSTEM_GREETER_UID && s && !strcmp(name, "locked") && s->look[0])
        {
            text_ks(&t, "look", s->look);
        }
        text_add(&t, "\n");
        if (send_line(c, t.bytes, t.size) < 0)
        {
            drop(c);
        }
    }
}

/* The compositor */

static const char* request_name(enum cp_request request)
{
    static const char* const names[] = {"greeter", "start", "lock", "unlock", "end", "status"};
    return names[request];
}

/* Reopening the socket cannot buy another answer interval. */
static void expect_control(enum cp_request request)
{
    control.pending = request;
#ifdef SESSIOND_NATIVE
    return; /* the kernel blanks a screen that shows no frame after a lock */
#endif
    if (!control.deadline || request == CP_END)
    {
        control.deadline = now + COMPOSITOR_MS;
    }
}

/* Failed launches only collect children. Their old timer no longer runs. */
static void watch_disconnected(void)
{
    if (control.pid && control.fd < 0 && !control.deadline && (!login.deadline || login.phase == LAUNCH_FAILED))
    {
        expect_control(CP_STATUS);
    }
}

static void clear_launch(void)
{
    ok_password_clear(&login, sizeof(login));
    watch_disconnected();
}

static void control_close(void)
{
#ifdef SESSIOND_NATIVE
    /* The kernel refused to hide or close a desktop. Going away ends the
     * session's job, and the next sessiond closes the desktop. */
    fputs("sessiond: the window service refused\n", stderr);
    _Exit(1);
#endif
    if (control.fd >= 0)
    {
        close(control.fd);
    }
    control.fd = -1;
    watch_disconnected();
    control.used = 0;
    control.count = 0;
    control.retry = now + RECONNECT_MS;
    greeter.asked = 0;
}

#ifdef SESSIOND_NATIVE
/* desktop_requests() carries it out in this pass or the next. The kernel's
 * answers cannot get lost, so nothing here has a deadline. */
static int control_send(enum cp_request request, uint32_t id, uint32_t uid)
{
    if (control.count == QUEUE)
    {
        fputs("sessiond: too many display requests\n", stderr);
        _Exit(1);
    }
    control.queue[control.count].request = request;
    control.queue[control.count].id = id;
    control.queue[control.count].uid = uid;
    control.queue[control.count++].deadline = UINT64_MAX;
    control.fresh = 1;
    return 0;
}
#else
static int control_send(enum cp_request request, uint32_t id, uint32_t uid)
{
    char line[CP_LINE + 1];
    size_t size = cp_encode(request, id, uid, line);
    if (control.fd < 0)
    {
        return -1;
    }
    if (control.count == QUEUE || st_send(control.fd, line, size) != (ssize_t)size)
    {
        control_close();
        return -1;
    }
    control.queue[control.count].request = request;
    control.queue[control.count].id = id;
    control.queue[control.count++].deadline = now + COMPOSITOR_MS;
    return 0;
}

/* The display user's socket in the display user's directory, served by it:
 * anyone else could show a login screen of their own. */
static int control_open(pid_t* pid)
{
    struct stat st;
    struct ok_ucred peer;
    struct ok_sockaddr_un address = {.family = OK_AF_UNIX};
    if (lstat(CP_DIRECTORY, &st) < 0)
    {
        return -1;
    }
    if (!S_ISDIR(st.st_mode) || st.st_uid != OK_SYSTEM_DISPLAY_UID || (st.st_mode & 022))
    {
        errno = EACCES;
        return -1;
    }
    if (lstat(CP_PATH, &st) < 0)
    {
        return -1;
    }
    if ((st.st_mode & 0170000) != 0140000 || st.st_uid != OK_SYSTEM_DISPLAY_UID)
    {
        errno = EACCES;
        return -1;
    }
    int fd = st_socket();
    if (fd < 0)
    {
        return -1;
    }
    memcpy(address.path, CP_PATH, sizeof(CP_PATH));
    if (ok_connect(fd, &address, (ok_socklen_t)(2 + sizeof(CP_PATH))) < 0 || st_peer(fd, &peer) < 0
        || peer.uid != OK_SYSTEM_DISPLAY_UID)
    {
        close(fd);
        return -1;
    }
    *pid = (pid_t)peer.pid;
    return fd;
}
#endif

static void end_session(struct ss_session* s, const char* reason);

/* Once per session: its KILL did not end `left` processes in time. */
static void survivors(const char* kind, uint32_t id, unsigned left)
{
    if (left)
    {
        struct text_line t;
        event_begin(&t, "unkillable");
        text_ks(&t, "session", kind);
        text_kv(&t, "id", id);
        text_kv(&t, "processes", left);
        emit(&t);
    }
}

static void end_display(uint32_t id)
{
    if (control.pid)
    {
        control.ending = id;
        expect_control(CP_END);
        control_send(CP_END, id, 0);
    }
}

static void release_launch(void)
{
    uint32_t uid = login.uid;
    pr_forget_session(login.id);
    clear_launch();
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        if (table.sessions[i].id && table.sessions[i].uid == uid)
        {
            return;
        }
    }
    pr_runtime_remove(uid);
}

static void cancel_launch(void)
{
    if (login.phase == LAUNCH_REQUESTED)
    {
        clear_launch();
    }
    else if (starting())
    {
        login.phase = LAUNCH_FAILED;
        if (login.pid)
        {
            close(login.exec_fd);
            pr_cancel_start(PR_DESKTOP, now);
        }
        else
        {
            release_launch();
        }
    }
}

#ifndef SESSIOND_NATIVE
/* Nothing it showed or guarded exists any more. */
static void compositor_dead(void)
{
    struct text_line t;
    event_begin(&t, "compositor-lost");
    text_kv(&t, "pid", (uint64_t)control.pid);
    emit(&t);
    control_close();
    control.pid = 0;
    control.deadline = 0;
    control.ending = 0;
    if (login.id)
    {
        cancel_launch();
        answer_waiting(WAIT_START, SS_ERROR, 0, "display");
    }
    struct ss_session* s = ss_find_graphical(&table);
    if (s)
    {
        end_session(s, "compositor-lost");
    }
}

/* The same compositor again: repeat what it did not answer. */
static void resume(void)
{
    struct ss_session* s = ss_find_graphical(&table);
    if (control.ending)
    {
        control_send(CP_END, control.ending, 0);
    }
    else if (login.phase == LAUNCH_REQUESTED)
    {
        /* Whether START was carried out is unknown: take it back. */
        end_display(login.id);
        cancel_launch();
        answer_waiting(WAIT_START, SS_ERROR, 0, "display");
    }
    if (!s)
    {
        return;
    }
    if (s->phase == SS_LOCKING)
    {
        control_send(CP_LOCK, s->id, 0);
    }
    if (s->phase == SS_UNLOCKING)
    {
        control_send(CP_UNLOCK, s->id, 0);
    }
}

static void connect_compositor(void)
{
    if (control.pid && pr_exited(control.pid))
    {
        compositor_dead();
    }
    if (now < control.retry)
    {
        return;
    }
    control.retry = now + RECONNECT_MS;
    pid_t pid;
    int fd = control_open(&pid);
    if (fd < 0)
    {
        return;
    }
    /* A new peer also settles an uncertain state lookup. */
    if (control.pid && control.pid != pid)
    {
        compositor_dead();
    }
    int again = control.pid == pid;
    STARTUP("sessiond", "compositor-connected");
    control.fd = fd;
    control.pid = pid;
    control.used = control.count = 0;
    struct text_line t;
    event_begin(&t, "compositor");
    text_kv(&t, "pid", (uint64_t)pid);
    emit(&t);
    if (again)
    {
        resume();
    }
    /* Sessions of an earlier sessiond are closed when the answer shows one. */
    struct ss_session* s = ss_find_graphical(&table);
    uint32_t check = s && login.phase == LAUNCH_CHECKING ? s->id : 0;
    control_send(CP_STATUS, starting() ? login.id : check, 0);
}
#endif

/* The graphical session */

static void end_session(struct ss_session* s, const char* reason)
{
    if (s->phase != SS_ENDING)
    {
        struct text_line t;
        event_begin(&t, "ending");
        text_kv(&t, "id", s->id);
        text_ks(&t, "reason", reason);
        emit(&t);
#ifdef SESSIOND_NATIVE
        session_audio_stop(1);
        audio_fd = -1;
#endif
        s->phase = SS_ENDING;
        login.phase = LAUNCH_IDLE;
        login.deadline = 0;
        answer_waiting(WAIT_LOCK, SS_ERROR, 0, "no-session");
        answer_waiting(WAIT_UNLOCK, SS_ERROR, 0, "no-session");
        /* The windows go first. The Wayland compositor asks them to close and
         * gives them time; the kernel's desktops end at once. */
        end_display(s->id);
    }
    if (!control.ending)
    {
        pr_signal_all(PR_DESKTOP, now);
    }
}

/* The last step of a session, console or graphical. */
static void ended(struct ss_session* s)
{
    struct ss_session gone = *s;
    int last = ss_remove(&table, s);
    int launching = (starting() || login.phase == LAUNCH_FAILED) && login.uid == gone.uid;
    int removed = last && !launching && pr_runtime_remove(gone.uid) == 0;
    pr_forget_session(gone.id);
    struct text_line t;
    event_begin(&t, "ended");
    text_kv(&t, "id", gone.id);
    text_kv(&t, "leader", (uint64_t)gone.leader);
    text_add(&t, removed ? " runtime=removed" : " runtime=kept");
    emit(&t);
    announce("ended", &gone);
}

/* For a successor of this process. Without it the session still works. */
static void record_session(uint32_t id, uint32_t uid, uint32_t gid, int32_t leader, const char* tty)
{
    if (pr_keep_session(id, uid, gid, leader, tty) < 0)
    {
        event_id("not-recorded", id);
    }
}

static void created(const struct ss_session* s)
{
    struct text_line t;
    event_begin(&t, "created");
    text_kv(&t, "id", s->id);
    text_kv(&t, "uid", s->uid);
    text_kv(&t, "leader", (uint64_t)s->leader);
    text_kv(&t, "sid", (uint64_t)s->sid);
    text_ks(&t, "tty", s->tty);
    text_add(&t, " runtime=/run/user/");
    text_u64(&t, s->uid);
    emit(&t);
    announce("created", s);
}

static void refused(pid_t pid, const char* code, const char* step, int error)
{
    struct text_line t;
    event_begin(&t, "refused");
    text_kv(&t, "pid", (uint64_t)pid);
    text_ks(&t, "code", code);
    if (step)
    {
        text_ks(&t, "step", step);
    }
    text_kv(&t, "errno", (uint64_t)error);
    emit(&t);
}

/* Only a live, silent peer can still be waiting for the one reply. */
static int still_waits(struct client* c, enum waiting state)
{
    if (!c || c->state != state)
    {
        return 0;
    }
    char byte;
    ssize_t count;
    do
    {
        count = st_receive(c->fd, &byte, 1);
    } while (count < 0 && errno == EINTR);
    if (count < 0 && errno == EAGAIN)
    {
        return 1;
    }
    drop(c);
    return 0;
}

static void finish_start(const char* code)
{
    struct ss_session* s = 0;
    if (!code)
    {
        s = ss_create_graphical(&table, login.id, login.uid, login.gid, login.pid, login.name);
        if (!s)
        {
            code = "failed";
        }
    }
    /* The complete reply commits the session. Only then may the program,
     * which waits for it, connect to the display. */
    if (s && (!still_waits(login.requester, WAIT_START) || answer(login.requester, SS_CREATED, s->id, 0) < 0))
    {
        ss_remove(&table, s);
        s = 0;
        code = "cancelled";
    }
    if (!s)
    {
        end_display(login.id);
        cancel_launch();
    }
    else
    {
        /* Without the permission it reads EOF and ends, and the session with it. */
#ifdef SESSIOND_NATIVE
        dt_shell_started(login.pid, login.exec_fd, now);
#else
        (void)pr_permit(login.exec_fd);
        close(login.exec_fd);
#endif
        memset(&graphical, 0, sizeof(graphical));
        graphical.leader_alive = 1;
        /* The published session now owns the runtime directory. */
        clear_launch();
        login.phase = LAUNCH_RUNNING;
        login.deadline = now + READY_MS;
        created(s);
    }
    answer_waiting(WAIT_START, s ? SS_CREATED : SS_ERROR, s ? s->id : 0, code);
}

static int awaiting_status(void)
{
    return control.fd < 0
           || (control.count && control.queue[0].request == CP_STATUS && control.queue[0].id == login.id);
}

/* EOF also follows a signal during setup. Only the new image can answer. */
static void launch_step(void)
{
    if (login.phase == LAUNCH_REQUESTED && control.fd < 0 && now >= login.deadline)
    {
        end_display(login.id);
        cancel_launch();
        answer_waiting(WAIT_START, SS_ERROR, 0, "display");
        return;
    }
    if (login.phase == LAUNCH_FAILED)
    {
        unsigned left;
        if (pr_wait_empty(PR_DESKTOP, now, login.pid != 0, &left))
        {
            release_launch();
        }
        survivors("launch", login.id, left);
        return;
    }
    if (!starting())
    {
        return;
    }
    if (power.operation || !still_waits(login.requester, WAIT_START))
    {
        finish_start("cancelled");
        return;
    }
    if (now >= login.deadline)
    {
        finish_start("failed");
        return;
    }
    if (awaiting_status())
    {
        return;
    }
    char ack;
    ssize_t count = read(login.exec_fd, &ack, 1);
    if (count < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return;
    }
    if (count != 1 || ack != 'R')
    {
        finish_start("failed");
        return;
    }
    int status;
    pid_t exited;
    do
    {
        exited = waitpid(login.pid, &status, WNOHANG);
    } while (exited < 0 && errno == EINTR);
    if (exited == login.pid || (exited < 0 && errno == ECHILD))
    {
        close(login.exec_fd);
        pr_signal_all(PR_DESKTOP, now);
        login.phase = LAUNCH_FAILED;
        login.pid = 0;
    }
    finish_start(exited == 0 && !st_clock(&now) && now < login.deadline ? 0 : "failed");
}

static char login_display[CP_DISPLAY];

/* START was answered with the session's socket. */
static void start_session(const char* display)
{
    char home[sizeof("/home/") + SS_NAME] = "/root";
    const char *code = 0, *step = 0;
    if (login.uid)
    {
        memcpy(home, "/home/", 6);
        memcpy(home + 6, login.name, strlen(login.name) + 1);
    }
    if (power.operation || !still_waits(login.requester, WAIT_START))
    {
        code = "cancelled";
    }
    else if (ss_count(&table) == SS_SESSIONS)
    {
        code = "busy";
    }
    else if (pr_runtime_make(login.uid, login.gid, &step) < 0)
    {
        code = "runtime-directory";
        refused(0, code, step, errno);
    }
    else
    {
#ifdef SESSIOND_NATIVE
        dt_listen();
        audio_fd = session_audio_new();
#endif
        const struct pr_launch launch = {
            .program = SESSION_PROGRAM,
#ifdef SESSIOND_NATIVE
            .wayland = dt_wayland(),
            .audio_fd = audio_fd,
#endif
            .name = login.name,
            .home = home,
            .display = display,
            .uid = login.uid,
            .gid = login.gid,
            .session = login.id,
            .channel = START_CHANNEL
        };
        memcpy(login_display, display, strlen(display) + 1);
        record_session(login.id, login.uid, login.gid, 0, "graphical");
        login.phase = LAUNCH_STARTING;
        login.pid = pr_start(PR_DESKTOP, &launch, &login.exec_fd);
        if (login.pid > 0)
        {
            STARTUP("sessiond", "shell-launched");
            login.deadline = now + READY_MS;
            return;
        }
        login.pid = 0;
        code = "failed";
    }
    finish_start(code);
}

static void lock_session(struct ss_session* s)
{
    if (s->phase != SS_RUNNING)
    {
        return;
    }
#ifdef SESSIOND_NATIVE
    session_audio_stop(0);
#endif
    s->phase = SS_LOCKING;
    expect_control(CP_LOCK);
    control_send(CP_LOCK, s->id, 0); /* lost: repeated by resume() */
}

/* The greeter */

enum wanted
{
    WANT_NONE,
    WANT_LOGIN,
    WANT_LOCK,
    WANT_KEEP
};

static enum wanted greeter_wanted(uint32_t* id)
{
    struct ss_session* s = ss_find_graphical(&table);
    *id = 0;
    if (power.operation || control.fd < 0)
    {
        return control.pid && !power.operation ? WANT_KEEP : WANT_NONE;
    }
    if (!s)
    {
        return login.id || control.ending ? WANT_KEEP : WANT_LOGIN;
    }
    *id = s->id;
    if (s->phase == SS_LOCKED || s->phase == SS_UNLOCKING)
    {
        return WANT_LOCK;
    }
    /* It covers the screen until the session has something to show. */
    if (s->phase == SS_RUNNING && !greeter.lock && (login.phase == LAUNCH_RUNNING || login.phase == LAUNCH_CHECKING))
    {
        return WANT_KEEP;
    }
    return WANT_NONE;
}

static void greeter_step(void)
{
    uint32_t id;
    enum wanted want = greeter_wanted(&id);
    if (pr_ending(PR_GREETER))
    {
        unsigned left;
        if (!pr_wait_empty(PR_GREETER, now, greeter.pid != 0, &left))
        {
            survivors("greeter", greeter.id, left);
            return;
        }
    }
    if (greeter.pid)
    {
        if (want == WANT_KEEP || (want == WANT_LOGIN && !greeter.lock)
            || (want == WANT_LOCK && greeter.lock && greeter.id == id))
        {
            return;
        }
        greeter.backoff = 0;
        greeter.next = now;
        pr_signal_all(PR_GREETER, now);
        return;
    }
    if ((want == WANT_LOGIN || want == WANT_LOCK) && !greeter.asked && now >= greeter.next
        && control_send(CP_GREETER, 0, OK_SYSTEM_GREETER_UID) == 0)
    {
        greeter.asked = 1;
    }
}

/* GREETER was answered with its socket. */
static void start_greeter(const char* display)
{
    uint32_t id;
    enum wanted want = greeter_wanted(&id);
    const char* step = 0;
    greeter.asked = 0;
    if (greeter.pid || (want != WANT_LOGIN && want != WANT_LOCK))
    {
        return;
    }
    struct ss_session* s = want == WANT_LOCK ? ss_find(&table, id) : 0;
    const struct pr_launch launch = {
        .program = GREETER_PROGRAM,
        .name = "greeter",
        .home = "/",
        .display = display,
        .uid = OK_SYSTEM_GREETER_UID,
        .gid = OK_SYSTEM_GREETER_UID,
        .session = id,
        .mode = s ? "lock" : "login",
        .user = s ? s->name : 0,
        .look = s ? s->look : 0,
        .channel = START_CHANNEL
    };
#ifdef SESSIOND_NATIVE
    int channel;
    int* exec_fd = &channel;
#else
    int* exec_fd = 0;
#endif
    pid_t pid = pr_runtime_make(launch.uid, launch.gid, &step) < 0 ? -1 : pr_start(PR_GREETER, &launch, exec_fd);
    if (pid < 0)
    {
        refused(0, "greeter", step ? step : "fork", errno);
        greeter.next = now + BACKOFF_CAP_MS;
        return;
    }
#ifdef SESSIOND_NATIVE
    dt_greeter_started(pid, channel, now);
#endif
    STARTUP("sessiond", "greeter-launched");
    greeter.pid = pid;
    greeter.lock = s != 0;
    greeter.id = id;
    greeter.started = now;
    struct text_line t;
    event_begin(&t, "greeter");
    text_kv(&t, "pid", (uint64_t)pid);
    text_ks(&t, "mode", launch.mode);
    emit(&t);
}

static void greeter_exited(int status)
{
    pid_t pid = greeter.pid;
    greeter.pid = 0;
    if (!pr_ending(PR_GREETER))
    {
        /* Its own end: whatever it started goes too, then it comes back. */
        if (now - greeter.started >= STABLE_MS)
        {
            greeter.backoff = 0;
        }
        unsigned wait = (unsigned)BACKOFF_MS << greeter.backoff;
        if (wait < BACKOFF_CAP_MS)
        {
            ++greeter.backoff;
        }
        else
        {
            wait = BACKOFF_CAP_MS;
        }
        greeter.next = now + wait;
        pr_signal_all(PR_GREETER, now);
    }
    struct text_line t;
    event_begin(&t, "greeter-exit");
    text_kv(&t, "pid", (uint64_t)pid);
    text_kv(&t, "status", (uint64_t)(status & 0xffff));
    text_kv(&t, "next_ms", greeter.next > now ? greeter.next - now : 0);
    emit(&t);
}

/* The compositor's answers and events */

static void mapped(uint32_t id)
{
    struct ss_session* s = ss_find_graphical(&table);
    if (s && s->id == id && (login.phase == LAUNCH_RUNNING || (login.phase == LAUNCH_CHECKING && now < login.deadline)))
    {
        login.phase = LAUNCH_SHOWING;
#ifdef SESSIOND_NATIVE
        if (s->phase == SS_RUNNING)
        {
            session_audio_activate(s->uid);
        }
#endif
        login.deadline = 0;
        STARTUP("sessiond", "desktop-shown");
        event_id("ready", id);
        // Start once the desktop can take keyboard focus, even without a pointer.
        struct stat marker;
        if (s->uid == 1000 && !strcmp(s->name, "live") && !lstat(SETUP_SESSION, &marker) && !marker.st_uid
            && S_ISREG(marker.st_mode))
        {
            struct pr_launch launch = {
                .program = "/bin/wlinstall",
                .name = s->name,
                .home = "/home/live",
                .display = login_display,
                .uid = s->uid,
                .gid = s->gid,
                .session = id
            };
            if (pr_add(PR_DESKTOP, &launch, NULL) < 0)
            {
                perror("sessiond: installer");
            }
        }
    }
}

static void compositor_line(const struct cp_message* m)
{
    struct ss_session* s = ss_find_graphical(&table);
    if (m->kind == CP_READY)
    {
        mapped(m->id);
        return;
    }
    if (m->kind == CP_IDLE)
    {
        if (s && m->seconds >= IDLE_LOCK_S)
        {
            lock_session(s);
        }
        return;
    }
    if (!control.count)
    {
        control_close();
        return;
    } /* an answer to nothing */
    const enum cp_request request = control.queue[0].request;
    const uint32_t id = control.queue[0].id;
    memmove(control.queue, control.queue + 1, --control.count * sizeof(control.queue[0]));
    if (m->kind == CP_ERROR)
    {
        struct text_line t;
        event_begin(&t, "compositor-refused");
        text_ks(&t, "request", request_name(request));
        text_kv(&t, "id", id);
        text_ks(&t, "code", m->code);
        emit(&t);
    }
    const int ok = m->kind == CP_OK;
    if (!s || s->id != id)
    {
        s = 0;
    }
    switch (request)
    {
        case CP_STATUS:
            if (control.pending == CP_STATUS && m->kind == CP_STATUS_REPLY)
            {
                control.deadline = 0;
            }
            if (starting() && login.id == id && (m->kind != CP_STATUS_REPLY || m->active != id || m->locked))
            {
                finish_start("display");
            }
            if (m->kind == CP_STATUS_REPLY && m->active && m->ready)
            {
                mapped(m->active);
            }
            if (s && login.phase == LAUNCH_CHECKING)
            {
#ifdef SESSIOND_NATIVE
                /* The answer comes from this process, so ask for the shell itself. */
                const int answering = dt_serving();
#else
                const int answering = 1;
#endif
                if (answering && m->kind == CP_STATUS_REPLY && m->active == id && now < login.deadline)
                {
                    /* The desktop is still answering while it draws its first frame. */
                    login.phase = LAUNCH_RUNNING;
                    login.deadline = now + READY_MS;
                }
                else
                {
                    end_session(s, "first-map-timeout");
                }
            }
            /* A session this sessiond does not know: its processes are gone with
             * the previous service; close what is left of it. */
            if (m->kind == CP_STATUS_REPLY && m->active && !control.ending && !login.id && !ss_find_graphical(&table)
                && !ss_find(&table, m->active))
            {
                end_display(m->active);
                control_send(CP_STATUS, 0, 0);
            }
            break;
        case CP_GREETER:
            if (ok && m->display[0])
            {
                start_greeter(m->display);
            }
            else
            {
                greeter.asked = 0;
                greeter.next = now + BACKOFF_CAP_MS;
            }
            break;
        case CP_START:
            if (login.phase != LAUNCH_REQUESTED || login.id != id)
            {
                break;
            }
            if (power.operation || (ok && !m->display[0]))
            {
                if (ok)
                {
                    end_display(id);
                    answer_waiting(WAIT_START, SS_ERROR, 0, "display");
                }
                clear_launch();
            }
            else if (ok && m->display[0])
            {
                start_session(m->display);
            }
            else
            {
                clear_launch();
                answer_waiting(WAIT_START, SS_ERROR, 0, "display");
            }
            break;
        case CP_LOCK:
            if (!s || s->phase != SS_LOCKING)
            {
                break;
            }
            control.deadline = 0;
            if (!ok)
            {
                end_session(s, "lock-refused");
                break;
            }
            s->phase = SS_LOCKED;
            event_id("locked", s->id);
            announce("locked", s);
            answer_waiting(WAIT_LOCK, SS_OK, 0, 0);
            break;
        case CP_UNLOCK:
            if (!s || s->phase != SS_UNLOCKING)
            {
                break;
            }
            control.deadline = 0;
            if (!ok)
            {
                s->phase = SS_LOCKED;
                answer_waiting(WAIT_UNLOCK, SS_ERROR, 0, "display");
                break;
            }
            s->phase = SS_RUNNING;
#ifdef SESSIOND_NATIVE
            session_audio_activate(s->uid);
#endif
            event_id("unlocked", s->id);
            announce("unlocked", s);
            answer_waiting(WAIT_UNLOCK, SS_OK, 0, 0);
            break;
        case CP_END:
            if (control.ending == id)
            {
                if (!(ok && !m->display[0]) && !(m->kind == CP_ERROR && !strcmp(m->code, "unknown")))
                {
                    control_close();
                    break;
                }
                control.ending = 0;
                control.deadline = 0;
                if (s && s->phase == SS_ENDING)
                {
                    pr_signal_all(PR_DESKTOP, now);
                }
            }
            break;
    }
}

#ifndef SESSIOND_NATIVE
static int compositor_expired(void)
{
    return (control.deadline && now >= control.deadline)
           || (control.fd >= 0 && control.count && now >= control.queue[0].deadline);
}

static void compositor_readable(void)
{
    ssize_t count = st_receive(control.fd, control.buffer + control.used, sizeof(control.buffer) - control.used);
    if (count < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return;
    }
    refresh_time();
    if (compositor_expired())
    {
        return;
    }
    if (count <= 0)
    {
        control_close();
        return;
    }
    control.used += (size_t)count;
    while (control.fd >= 0)
    {
        size_t length = 0;
        while (length < control.used && control.buffer[length] != '\n')
        {
            ++length;
        }
        if (length == control.used)
        {
            if (length >= CP_LINE)
            {
                control_close();
            }
            return;
        }
        refresh_time();
        if (compositor_expired())
        {
            return;
        }
        struct cp_message m;
        int bad = cp_parse(control.buffer, ++length, &m);
        control.used -= length;
        memmove(control.buffer, control.buffer + length, control.used);
        if (bad)
        {
            control_close();
        }
        else
        {
            compositor_line(&m);
        }
    }
}

#endif

static void expire_control(void)
{
    refresh_time();
#ifndef SESSIOND_NATIVE
    if (compositor_expired())
    {
        /* It holds the screen and answers nothing: PID1 starts another. */
        struct text_line t;
        event_begin(&t, "compositor-hung");
        text_kv(&t, "pid", (uint64_t)control.pid);
        text_ks(
            &t,
            "request",
            request_name(control.deadline && now >= control.deadline ? control.pending : control.queue[0].request)
        );
        emit(&t);
        if (control.pid > 0)
        {
            kill(control.pid, SIGKILL);
        }
        compositor_dead();
    }
#endif
}

/* Account workers */

static void report_state(struct client* c)
{
    const struct ss_session* s = ss_find_graphical(&table);
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OKSESS1 STATE accounts=");
    text_add(&t, accounts_ready ? "ready" : "unconfigured");
    text_kv(&t, "greeter", greeter.pid != 0);
    text_kv(&t, "active", s ? s->id : 0);
    text_add(&t, "\n");
    (void)send_line(c, t.bytes, t.size);
    drop(c);
}

static void account_error(struct client* c, int listing, const char* code, int error, uint64_t wait_ms)
{
    struct text_line t;
    event_begin(&t, "accounts");
    text_ks(&t, "request", listing ? "users" : "state");
    text_ks(&t, "reason", code);
    text_kv(&t, "errno", (uint64_t)error);
    text_kv(&t, "lock_ms", wait_ms);
    emit(&t);
    if (!strcmp(code, "send"))
    {
        drop(c);
    }
    else
    {
        refuse(c, listing ? code : "accounts");
    }
}

static int report_user(struct client* context, uint32_t uid, const char* name)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "USER");
    text_kv(&t, "uid", uid);
    text_ks(&t, "name", name);
    text_add(&t, "\n");
    return send_line(context, t.bytes, t.size);
}

/* A permitted transaction is never killed, but it must not stand still. */
static void resume_worker(const struct account_worker* job)
{
    if (job->fd >= 0 && job->committing && job->pid > 0)
    {
        kill(job->pid, SIGCONT);
    }
}

static void cancel_worker(struct account_worker* job, const char* code)
{
    if (job->fd < 0)
    {
        return;
    }
    resume_worker(job);
    if (job->detached)
    {
        return;
    }
    STARTUP("sessiond", job == &query ? "query-cancel" : "auth-cancel");
    answer_waiting(job == &query ? WAIT_QUERY : WAIT_WORKER, SS_ERROR, 0, code);
    if (job->committing)
    {
        job->detached = 1;
        return;
    }
    close(job->permit);
    close(job->fd);
    job->fd = -1;
    if (job->pid > 0)
    {
        kill(job->pid, SIGKILL);
    }
}

static void disconnect_client(struct client* c)
{
    int checking = c->state == WAIT_WORKER && worker.client == c;
    drop(c);
    if (checking)
    {
        cancel_worker(&worker, "cancelled");
    }
}

static int expire_worker(struct account_worker* job)
{
    if (job->fd < 0 || job->detached || now < job->deadline)
    {
        return 0;
    }
    cancel_worker(job, job == &query ? "accounts" : "failed");
    return 1;
}

static void worker_done(const struct account_worker* job, const struct ac_result* r)
{
    static const char* const names[] = {"failed", "denied", "ok", "configured", "unconfigured", "name"};
    STARTUP("sessiond", job == &query ? "query-done" : "auth-done");
    const enum ss_kind kind = job->kind;
    if (kind == SS_STATE || kind == SS_USERS)
    {
        for (unsigned i = 0; i < CLIENTS; ++i)
        {
            struct client* c = &clients[i];
            if (c->fd < 0 || c->state != WAIT_QUERY)
            {
                continue;
            }
            if (kind == SS_STATE && (r->verdict == AC_CONFIGURED || r->verdict == AC_UNCONFIGURED))
            {
                accounts_ready |= r->verdict == AC_CONFIGURED;
                report_state(c);
            }
            else if (kind == SS_USERS && r->verdict == AC_GRANTED && r->count <= OK_USERS_MAX + 1)
            {
                accounts_ready |= r->count != 0;
                for (unsigned j = 0; j < r->count; ++j)
                {
                    if (report_user(c, r->users[j].uid, r->users[j].name) < 0)
                    {
                        account_error(c, 1, "send", errno, r->wait_ms);
                        return;
                    }
                }
                if (send_line(c, "END\n", 4) < 0)
                {
                    account_error(c, 1, "send", errno, r->wait_ms);
                    return;
                }
                drop(c);
            }
            else
            {
                account_error(c, kind == SS_USERS, r->reason[0] ? r->reason : "accounts", r->error, r->wait_ms);
            }
        }
        return;
    }
    const char* code = r->verdict >= AC_FAILED && r->verdict <= AC_NAME ? names[r->verdict + 1] : "failed";
    struct ss_session* s = ss_find_graphical(&table);
    struct text_line t;
    event_begin(
        &t,
        kind == SS_ENROLL_LOGIN ? "enroll-login"
        : kind == SS_ENROLL     ? "enroll"
        : kind == SS_UNLOCK     ? "unlock"
                                : "authenticate"
    );
    text_ks(&t, "result", code);
    emit(&t);
    if (r->verdict == AC_GRANTED || r->verdict == AC_CONFIGURED)
    {
        accounts_ready = 1;
    }
    if (r->verdict != AC_GRANTED)
    {
        answer_waiting(WAIT_WORKER, SS_ERROR, 0, code);
    }
    else if (!still_waits(job->client, WAIT_WORKER))
    {
        /* Whoever asked is gone: an account may stay, nothing opens. */
        return;
    }
    else if (kind == SS_ENROLL)
    {
        answer_waiting(WAIT_WORKER, SS_OK, 0, 0);
    }
    else if (kind == SS_UNLOCK)
    {
        if (!s || s->id != job->id || s->phase != SS_LOCKED || r->uid != s->uid)
        {
            answer_waiting(WAIT_WORKER, SS_ERROR, 0, "no-session");
            return;
        }
        s->phase = SS_UNLOCKING;
        expect_control(CP_UNLOCK);
        for (unsigned i = 0; i < CLIENTS; ++i)
        {
            if (clients[i].fd >= 0 && clients[i].state == WAIT_WORKER)
            {
                clients[i].state = WAIT_UNLOCK;
            }
        }
        control_send(CP_UNLOCK, s->id, 0); /* lost: repeated by resume() */
    }
    else
    {
        login.phase = LAUNCH_REQUESTED;
        login.deadline = now + COMPOSITOR_MS;
        login.requester = job->client;
        login.id = s || control.ending || power.operation ? 0 : ss_reserve(&table);
        login.uid = r->uid;
        login.gid = r->gid;
        memcpy(login.name, r->name, sizeof(login.name));
        if (!login.id || control_send(CP_START, login.id, login.uid) < 0)
        {
            answer_waiting(WAIT_WORKER, SS_ERROR, 0, login.id ? "display" : "busy");
            clear_launch();
            return;
        }
        for (unsigned i = 0; i < CLIENTS; ++i)
        {
            if (clients[i].fd >= 0 && clients[i].state == WAIT_WORKER)
            {
                clients[i].state = WAIT_START;
            }
        }
    }
}

static void worker_readable(struct account_worker* job)
{
    struct ac_result r = {.verdict = AC_FAILED};
    ssize_t count = read(job->fd, &r, sizeof(r));
    int error = errno;
    /* A seat request earlier in this poll cycle can consume the remaining time. */
    if (st_clock(&now) < 0)
    {
        cancel_worker(job, job == &query ? "accounts" : "failed");
    }
    else
    {
        expire_worker(job);
    }
    if (job->fd < 0)
    {
        return;
    }
    if (count < 0 && (error == EAGAIN || error == EINTR))
    {
        return;
    }
    if (count == 1 && *(unsigned char*)&r == 'C' && job == &worker && !job->committing)
    {
        if (power.operation || !still_waits(job->client, WAIT_WORKER) || write(job->permit, "C", 1) != 1)
        {
            cancel_worker(job, power.operation ? "shutdown" : "failed");
        }
        else
        {
            job->committing = 1;
        }
        return;
    }
    if (count != (ssize_t)sizeof(r) || r.name[SS_NAME - 1])
    {
        r = (struct ac_result){.verdict = AC_FAILED};
    }
    close(job->fd);
    job->fd = -1;
    close(job->permit);
    if (!job->detached)
    {
        worker_done(job, &r);
    }
}

static void start_worker(struct client* c, struct ss_message* m, const char* name)
{
    int reading = m->kind == SS_STATE || m->kind == SS_USERS;
    struct account_worker* job = reading ? &query : &worker;
    if (job->fd >= 0 || (!reading && (login.id || control.ending)) || power.operation)
    {
        if (job->detached)
        {
            resume_worker(job);
        }
        refuse(c, "busy");
        return;
    }
    pid_t pid = ac_start(m->kind, name, m->secret, m->secret_size, m->locale, &job->fd, &job->permit);
    if (pid < 0)
    {
        refuse(c, "failed");
        return;
    }
    job->client = c;
    job->committing = job->detached = 0;
    STARTUP("sessiond", job == &query ? "query-start" : "auth-start");
    job->pid = pid;
    job->deadline = now + (reading ? SS_QUERY_MS : SESSIOND_WORKER_MS);
    job->kind = m->kind;
    job->id = (uint32_t)m->id;
    c->state = reading ? WAIT_QUERY : WAIT_WORKER;
}

/* Requests */

/* One STATUS of the seat broker, read line by line from the main loop. */
struct seat_lookup
{
    int fd; /* -1: idle */
    uint64_t deadline, active, client;
    size_t used;
    char buffer[2 * SP_LINE];
};

static struct seat_lookup listing = {.fd = -1};

static int seat_request(const struct sp_message* m)
{
    char line[SP_LINE + 1];
    size_t size = sp_encode(m, line, sizeof(line));
    int fd = st_connect();
    /* A fresh connection takes one line at once. */
    if (fd >= 0 && (!size || st_send(fd, line, size) != (ssize_t)size))
    {
        close(fd);
        fd = -1;
    }
    return fd;
}

static int lookup_begin(struct seat_lookup* l)
{
    const struct sp_message request = {.kind = SP_STATUS};
    *l = (struct seat_lookup){.fd = seat_request(&request), .deadline = now + SEAT_MS};
    return l->fd < 0 ? -1 : 0;
}

static uint64_t line_number(const char** p)
{
    uint64_t value = 0;
    while (**p >= '0' && **p <= '9')
    {
        value = value * 10 + (uint64_t)(*(*p)++ - '0');
    }
    return value;
}

/* With no target, reconcile LIST against the broker's confirmed lease. */
static void lookup_line(struct seat_lookup* l, const char* line, const struct ss_session* s)
{
    static const char status[] = "OKSEAT1 STATUS active=", client[] = "CLIENT id=";
    if (!strncmp(line, status, sizeof(status) - 1))
    {
        line += sizeof(status) - 1;
        l->active = line_number(&line);
        return;
    }
    if (l->client || strncmp(line, client, sizeof(client) - 1))
    {
        return;
    }
    /* CLIENT id=N pid=P ... */
    line += sizeof(client) - 1;
    const uint64_t id = line_number(&line);
    if (strncmp(line, " pid=", 5))
    {
        return;
    }
    line += 5;
    const pid_t pid = (pid_t)line_number(&line);
    if (!pid)
    {
        return;
    }
    if (s)
    {
        l->client = getsid(pid) == s->sid ? id : 0;
        return;
    }
    if (!l->active || id != l->active)
    {
        return;
    }
    const struct ss_session* owner;
#ifdef SESSIOND_NATIVE
    /* The window compositor is a service of its own, known by its user. */
    const int desktop = !strncmp(line, " uid=", 5) && (line += 5, line_number(&line)) == OK_SYSTEM_DISPLAY_UID;
#else
    const int desktop = pid == control.pid;
#endif
    if (desktop)
    {
        /* The compositor holds the lease for the mapped desktop. */
        owner = ss_find_graphical(&table);
        if (login.phase != LAUNCH_SHOWING || (owner && owner->phase != SS_RUNNING))
        {
            owner = 0;
        }
    }
    else
    {
        owner = ss_find_sid(&table, getsid(pid));
    }
    l->client = owner ? owner->id : 0;
}

/* 0: more to come. 1: `client` is the answer. -1: there is none. */
static int lookup_step(struct seat_lookup* l, const struct ss_session* s)
{
    int result = now < l->deadline ? 0 : -1;
    while (!result)
    {
        char line[SP_LINE + 1];
        int length = sp_line(l->buffer, l->used);
        if (length > 0)
        {
            memcpy(line, l->buffer, (size_t)length);
            line[length] = '\0';
            l->used -= (size_t)length;
            memmove(l->buffer, l->buffer + length, l->used);
            if (!strcmp(line, "END\n"))
            {
                result = 1;
            }
            else
            {
                lookup_line(l, line, s);
            }
            continue;
        }
        ssize_t count = length ? -1 : st_receive(l->fd, l->buffer + l->used, sizeof(l->buffer) - l->used);
        if (count > 0)
        {
            l->used += (size_t)count;
        }
        else if (!length && count < 0 && (errno == EAGAIN || errno == EINTR))
        {
            return 0;
        }
        else
        {
            result = -1;
        }
    }
    close(l->fd);
    l->fd = -1;
    return result;
}

/* Find the session's seat client, then SWITCH to it. The switch can span the
 * previous holder's DISABLE and exit deadlines. */
static struct
{
    struct seat_lookup find;
    int fd;
    uint32_t id;
    uint64_t client, deadline;
    char buffer[SP_LINE];
    size_t used;
} activation = {.find = {.fd = -1}, .fd = -1};

static int activating(void)
{
    return activation.find.fd >= 0 || activation.fd >= 0;
}

static int activation_switch(void)
{
    const struct sp_message request = {.kind = SP_SWITCH, .id = activation.client};
    activation.fd = seat_request(&request);
    activation.used = 0;
    activation.deadline = now + SWITCH_MS;
    return activation.fd < 0 ? -1 : 0;
}

static void activation_step(void)
{
    if (!activating())
    {
        return;
    }
    struct ss_session* s = ss_find(&table, activation.id);
    const char* code = "seatd-unavailable";
    if (!s || power.operation)
    {
        code = s ? "shutdown" : "no-session";
    }
    else if (activation.find.fd >= 0)
    {
        int found = lookup_step(&activation.find, s);
        activation.client = activation.find.client;
        if (!found || (found > 0 && activation.client && !activation_switch()))
        {
            return;
        }
        if (found > 0 && !activation.client)
        {
            code = "no-seat-client";
        }
    }
    else if (now < activation.deadline)
    {
        ssize_t count =
            st_receive(activation.fd, activation.buffer + activation.used, sizeof(activation.buffer) - activation.used);
        if (count < 0 && (errno == EINTR || errno == EAGAIN))
        {
            return;
        }
        if (count > 0)
        {
            activation.used += (size_t)count;
            if (!sp_line(activation.buffer, activation.used))
            {
                return;
            }
            struct sp_message reply;
            int valid = !sp_parse(activation.buffer, activation.used, &reply);
            if (valid && (reply.kind == SP_OK || (reply.kind == SP_ERROR && !strcmp(reply.code, "already-active"))))
            {
                code = 0;
            }
            else
            {
                code = "seat-switch-refused";
            }
        }
    }
    if (activation.find.fd >= 0)
    {
        close(activation.find.fd);
        activation.find.fd = -1;
    }
    if (activation.fd >= 0)
    {
        close(activation.fd);
        activation.fd = -1;
    }
    struct text_line t;
    event_begin(&t, "activate");
    text_kv(&t, "id", activation.id);
    text_kv(&t, "seat_client", activation.client);
    text_ks(&t, "result", code ? code : "ok");
    emit(&t);
    answer_waiting(WAIT_SEAT, code ? SS_ERROR : SS_OK, 0, code);
}

static void request_create(struct client* c, const struct ok_ucred* peer, const char* tty)
{
    pid_t sid = getsid((pid_t)peer->pid);
    const char* step = 0;
    struct ss_session* s = 0;
    /* Only a session leader registers its own session. */
    if (sid != (pid_t)peer->pid)
    {
        refused((pid_t)peer->pid, "not-session-leader", 0, sid < 0 ? errno : 0);
        refuse(c, "not-session-leader");
    }
    else if (!(s = ss_create(&table, peer->uid, peer->gid, (int32_t)peer->pid, (int32_t)sid, tty)))
    {
        const char* code = errno == EEXIST ? "exists" : errno == EBUSY ? "busy" : "invalid";
        refused((pid_t)peer->pid, code, 0, 0);
        refuse(c, code);
    }
    else if (pr_runtime_make(s->uid, s->gid, &step) < 0)
    {
        refused((pid_t)peer->pid, "runtime-directory", step, errno);
        ss_remove(&table, s);
        refuse(c, "runtime-directory");
    }
    else
    {
        record_session(s->id, s->uid, s->gid, s->leader, s->tty);
        created(s);
        answer(c, SS_CREATED, s->id, 0);
    }
}

static void report_list(struct client* c, uint64_t owner)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OKSESS1 LIST");
    text_kv(&t, "sessions", ss_count(&table));
    text_kv(&t, "active", owner);
    text_add(&t, "\n");
    int failed = send_line(c, t.bytes, t.size);
    for (unsigned i = 0; !failed && i < SS_SESSIONS; ++i)
    {
        const struct ss_session* s = &table.sessions[i];
        if (!s->id)
        {
            continue;
        }
        text_reset(&t);
        text_add(&t, "SESSION");
        text_kv(&t, "id", s->id);
        text_kv(&t, "uid", s->uid);
        text_kv(&t, "leader", (uint64_t)s->leader);
        text_kv(&t, "sid", (uint64_t)s->sid);
        text_ks(&t, "tty", s->tty);
        text_kv(&t, "seat", owner == s->id);
        text_add(&t, "\n");
        failed = send_line(c, t.bytes, t.size);
    }
    if (!failed)
    {
        (void)send_line(c, "END\n", 4);
    }
    drop(c);
}

static void report_lists(enum waiting state, uint64_t owner)
{
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        if (clients[i].fd >= 0 && clients[i].state == state)
        {
            report_list(&clients[i], owner);
        }
    }
}

/* One status serves everyone who asked before it was sent. */
static void list_step(void)
{
    if (listing.fd >= 0)
    {
        int result = lookup_step(&listing, 0);
        if (!result)
        {
            return;
        }
        report_lists(WAIT_LIST_SENT, result > 0 ? listing.client : 0);
    }
    int waiting = 0;
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        waiting += clients[i].fd >= 0 && clients[i].state == WAIT_LIST;
    }
    if (!waiting)
    {
        return;
    }
    if (!ss_count(&table) || activating() || lookup_begin(&listing) < 0)
    {
        report_lists(WAIT_LIST, 0);
        return;
    }
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        if (clients[i].fd >= 0 && clients[i].state == WAIT_LIST)
        {
            clients[i].state = WAIT_LIST_SENT;
        }
    }
}

static int watchers_full(uint32_t uid)
{
    unsigned count = 0;
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        count += clients[i].fd >= 0 && clients[i].state == WATCHING && clients[i].uid != OK_SYSTEM_GREETER_UID;
    }
    return uid != OK_SYSTEM_GREETER_UID && count >= WATCHERS;
}

static int begin_power(enum nc_operation operation)
{
    struct ss_session* s = ss_find_graphical(&table);
    if (power.operation && power.requested != operation)
    {
        return -1;
    }
    if (!power.operation)
    {
        power.operation = power.requested = operation;
        power.tries = 0;
        power.next = now;
        power.drain_by = now + POWER_DRAIN_MS;
        /* The answer is a promise that a successor of this process keeps. */
        if (pr_keep_power(operation) < 0)
        {
            event_id("power-not-recorded", 0);
        }
        cancel_worker(&worker, "shutdown");
        cancel_worker(&query, "shutdown");
        announce("shutdown", 0);
        if (login.phase == LAUNCH_REQUESTED || starting())
        {
            end_display(login.id);
            cancel_launch();
        }
        answer_waiting(WAIT_START, SS_ERROR, 0, "shutdown");
        if (s)
        {
            end_session(s, "shutdown");
        }
    }
    return 0;
}

static void request_power(struct client* c, enum nc_operation operation)
{
    if (begin_power(operation) < 0)
    {
        refuse(c, "busy");
    }
    else
    {
        answer(c, SS_OK, 0, 0);
    }
}

#ifdef SESSIOND_NATIVE
/* The shell's own requests come over its start channel. */
static void shell_command(void)
{
    struct ss_session* s = ss_find_graphical(&table);
    const unsigned action = dt_command();
    if (!action)
    {
        return;
    }
    if (!s || s->phase == SS_ENDING || power.operation)
    {
        dt_reply(0);
    }
    else if (action == NATIVE_LOCK)
    {
        const int running = s->phase == SS_RUNNING;
        lock_session(s);
        dt_reply(running);
    }
    else
    {
        /* The answer goes first: the session ends with what follows. */
        dt_reply(1);
        if (action == NATIVE_LOGOUT)
        {
            end_session(s, "logout");
        }
        else
        {
            begin_power(action == NATIVE_REBOOT ? NC_REBOOT : NC_POWEROFF);
        }
    }
}

static void desktop_requests(void)
{
    struct cp_message m;
    while (dt_event(now, IDLE_LOCK_S, &m))
    {
        compositor_line(&m);
    }
    control.fresh = 0;
    while (control.count && dt_request(control.queue[0].request, control.queue[0].id, control.queue[0].uid, now, &m))
    {
        compositor_line(&m);
    }
}

static void desktop_step(void)
{
    static char home[sizeof("/home/") + SS_NAME];
    static char display[11];
    static struct pr_launch launch;
    struct ss_session* s = ss_find_graphical(&table);
    const int running = s && s->phase == SS_RUNNING && !power.operation;
    if (running)
    {
        struct text_line t;
        text_reset(&t);
        text_add(&t, s->uid ? "/home/" : "/root");
        text_add(&t, s->uid ? s->name : "");
        memcpy(home, t.bytes, t.size);
        home[t.size] = 0;
        text_reset(&t);
        text_u64(&t, dt_desktop());
        memcpy(display, t.bytes, t.size);
        display[t.size] = 0;
        launch = (struct pr_launch){
            .program = SESSION_PROGRAM,
            .wayland = dt_wayland(),
            .audio_fd = audio_fd,
            .name = s->name,
            .home = home,
            .display = display,
            .uid = s->uid,
            .gid = s->gid,
            .session = s->id
        };
    }
    if (dt_step(now, running ? &launch : 0) < 0)
    {
        /* Without the role nobody could lock the session. PID1 starts anew. */
        perror("sessiond: windows");
        _Exit(1);
    }
    if (s && s->phase != SS_ENDING && dt_shell() != s->leader)
    {
        s->leader = s->sid = dt_shell();
        graphical.leader_alive = s->leader != 0;
    }
    shell_command();
    desktop_requests();
}
#endif

static void request(struct client* c, struct ss_message* m, const struct ok_ucred* peer)
{
    const int root = !peer->uid, greeting = peer->uid == OK_SYSTEM_GREETER_UID;
    struct ss_session* g = ss_find_graphical(&table);
    struct ss_session* s = m->id ? ss_find(&table, (uint32_t)m->id) : 0;
    struct text_line t;
    int allowed = 1;
    switch (m->kind)
    {
        case SS_ACTIVATE:
        case SS_TERMINATE:
            allowed = root;
            break;
        case SS_USERS:
        case SS_ENROLL:
        case SS_ENROLL_LOGIN:
        case SS_AUTHENTICATE:
        case SS_UNLOCK:
            allowed = greeting;
            break;
        case SS_APPEARANCE:
            allowed = s && s == g && s->uid == peer->uid && s->leader == peer->pid;
            break;
        case SS_LOCK:
            allowed = root || (s && s->uid == peer->uid);
            break;
        case SS_LOGOUT:
            allowed = ss_can_end(g, peer->uid, peer->pid, 0);
            break;
        case SS_SHUTDOWN:
        case SS_REBOOT:
            allowed = ss_can_end(g, peer->uid, peer->pid, greeting);
            break;
        default:
            break;
    }
    if (!allowed)
    {
        refuse(c, "permission");
        return;
    }
    /* These name a session. LOCK, UNLOCK and LOGOUT are for the graphical one. */
    if (m->id && (!s || ((m->kind == SS_LOCK || m->kind == SS_UNLOCK || m->kind == SS_LOGOUT) && s != g)))
    {
        refuse(c, "no-session");
        return;
    }
    if (power.operation && m->kind != SS_STATE && m->kind != SS_WATCH && m->kind != SS_SHUTDOWN && m->kind != SS_REBOOT)
    {
        refuse(c, "shutdown");
        return;
    }
    switch (m->kind)
    {
#ifndef SESSIOND_NATIVE
        case SS_FAULT:
            if (!g || g->phase == SS_ENDING || peer->uid != g->uid || peer->pid != g->leader)
            {
                refuse(c, "permission");
            }
            else if (!fault_signal(m->signal) || log_fault(m->text, m->signal))
            {
                refuse(c, "failed");
            }
            else
            {
                answer(c, SS_OK, 0, 0);
            }
            return;
#endif
        case SS_CREATE:
            request_create(c, peer, m->text);
            return;
        case SS_LIST:
            c->state = WAIT_LIST;
            return;
        case SS_STATE:
            if (accounts_ready)
            {
                report_state(c);
                return;
            }
            /* An unconfigured system may have been enrolled at the console. */
            start_worker(c, m, "");
            return;
        case SS_USERS:
            start_worker(c, m, "");
            return;
        case SS_ENROLL:
            if (accounts_ready)
            {
                refuse(c, "configured");
            }
            else
            {
                start_worker(c, m, m->text);
            }
            return;
        case SS_ENROLL_LOGIN:
        case SS_AUTHENTICATE:
            if (m->kind == SS_ENROLL_LOGIN && accounts_ready && g)
            {
                refuse(c, "configured");
            }
            else if (g)
            {
                refuse(c, "busy");
            }
            else if (control.fd < 0)
            {
                refuse(c, "display");
            }
            else
            {
                start_worker(c, m, m->text);
            }
            return;
        case SS_UNLOCK:
            if (g->phase != SS_LOCKED)
            {
                refuse(c, "not-locked");
            }
            else
            {
                start_worker(c, m, g->name);
            }
            return;
        case SS_APPEARANCE:
            if (g->phase != SS_RUNNING)
            {
                refuse(c, "busy");
                return;
            }
            if (g->look[0] != m->text[0])
            {
                login_language(g->uid, m->text[0]);
            }
            memcpy(g->look, m->text, sizeof(g->look));
            answer(c, SS_OK, 0, 0);
            return;
        case SS_LOCK:
            lock_session(g);
            if (g->phase == SS_LOCKED)
            {
                answer(c, SS_OK, 0, 0);
            }
            else if (g->phase == SS_LOCKING)
            {
                c->state = WAIT_LOCK;
            }
            else
            {
                refuse(c, g->phase == SS_ENDING ? "no-session" : "busy");
            }
            return;
        case SS_LOGOUT:
            end_session(g, "logout");
            answer(c, SS_OK, 0, 0);
            return;
        case SS_SHUTDOWN:
            request_power(c, NC_POWEROFF);
            return;
        case SS_REBOOT:
            request_power(c, NC_REBOOT);
            return;
        case SS_WATCH:
            if (watchers_full(c->uid))
            {
                refuse(c, "busy");
            }
            else if (send_line(c, "OKSESS1 OK\n", 11) < 0)
            {
                drop(c);
            }
            else
            {
                c->state = WATCHING;
            }
            return;
        case SS_ACTIVATE:
            if (activating())
            {
                refuse(c, "busy");
            }
            else if (lookup_begin(&activation.find) < 0)
            {
                refuse(c, "seatd-unavailable");
            }
            else
            {
                activation.id = s->id;
                activation.client = 0;
                c->state = WAIT_SEAT;
            }
            return;
        case SS_TERMINATE:
        {
            int result = 0;
            if (s == g)
            {
                end_session(s, "terminate");
            }
            else
            {
                result = pr_console_term(s->sid);
            }
            event_begin(&t, "terminate");
            text_kv(&t, "id", s->id);
            if (result < 0)
            {
                text_kv(&t, "errno", (uint64_t)errno);
            }
            else
            {
                text_add(&t, " result=ok");
            }
            emit(&t);
            answer(c, result ? SS_ERROR : SS_OK, 0, result ? "signal-failed" : 0);
            return;
        }
        default:
            refuse(c, "invalid"); /* a reply is no request */
            return;
    }
}

static void client_readable(struct client* c)
{
    ssize_t count = st_receive(c->fd, c->buffer + c->used, sizeof(c->buffer) - c->used);
    if (count < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return;
    }
    if (count <= 0 || c->state != READING)
    {
        disconnect_client(c);
        return;
    } /* one request per connection */
    refresh_time();
    if (now >= c->deadline)
    {
        refuse(c, "timeout");
        return;
    }
    c->used += (size_t)count;
    int length = ss_line(c->buffer, c->used);
    if (!length)
    {
        return;
    }
    struct ss_message m;
    struct ok_ucred peer;
    if (length < 0 || (size_t)length != c->used || ss_parse(c->buffer, (size_t)length, &m) < 0)
    {
        refuse(c, "invalid");
        return;
    }
    ok_password_clear(c->buffer, sizeof(c->buffer));
    c->used = 0;
    if (st_peer(c->fd, &peer) < 0)
    {
        drop(c);
    }
    else
    {
        refresh_time();
        if (now >= c->deadline)
        {
            refuse(c, "timeout");
        }
        else
        {
            request(c, &m, &peer);
            refresh_time();
        }
    }
    ok_password_clear(&m, sizeof(m));
}

static uint64_t accept_after;

static void accept_client(int listener)
{
    struct ok_ucred peer;
    int fd = ok_accept4(listener, 0, 0, OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC);
    if (fd < 0)
    {
        if (errno != EAGAIN && errno != EINTR)
        {
            /* Without descriptors the queued connection keeps the listener readable. */
            refresh_time();
            accept_after = now + ACCEPT_RETRY_MS;
        }
        return;
    }
    if (st_peer(fd, &peer) < 0)
    {
        close(fd);
        return;
    }
    struct client* slot = 0;
    unsigned same = 0, free = 0;
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        if (clients[i].fd < 0)
        {
            ++free;
            slot = slot ? slot : &clients[i];
        }
        else
        {
            same += clients[i].uid == peer.uid;
        }
    }
    /* One user's connections never keep the greeter or root out. */
    if (!slot || (peer.uid != OK_SYSTEM_GREETER_UID && free <= KEPT_FOR_GREETER)
        || (peer.uid && same >= CLIENTS_PER_USER))
    {
        static const char busy[] = "OKSESS1 ERROR code=busy\n";
        char ignored[SS_LINE];
        (void)st_receive(fd, ignored, sizeof(ignored)); /* unread data would reset the connection */
        (void)st_send(fd, busy, sizeof(busy) - 1);
        close(fd);
        return;
    }
    slot->fd = fd;
    slot->uid = peer.uid;
    slot->state = READING;
    refresh_time();
    slot->deadline = now + REQUEST_MS;
}

/* Children and time */

static void reap_children(void)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0)
    {
        refresh_time();
#ifdef SESSIOND_NATIVE
        const int desktop_program = dt_exited(pid, status, now);
#endif
        if (pid == worker.pid)
        {
            worker.pid = 0; /* The verdict may still be in the pipe. */
        }
        else if (pid == query.pid)
        {
            query.pid = 0;
        }
        else if (pid == greeter.pid)
        {
            greeter_exited(status);
        }
        else if (pid == login.pid)
        {
            if (starting())
            {
                close(login.exec_fd);
                end_display(login.id);
                answer_waiting(WAIT_START, SS_ERROR, 0, "failed");
            }
            login.phase = LAUNCH_FAILED;
            login.pid = 0;
            pr_signal_all(PR_DESKTOP, now);
        }
        else
        {
            struct ss_session* s = ss_find_graphical(&table);
            if (!s || s->leader != pid)
            {
                continue; /* an account worker: its pipe told the result */
            }
            graphical.leader_alive = 0;
#ifdef SESSIOND_NATIVE
            if (desktop_program && s->phase != SS_ENDING)
            {
                /* The windows of the other programs stay for its successor. */
                s->leader = s->sid = 0;
                continue;
            }
#endif
            end_session(s, "leader-exit");
        }
    }
}

static uint64_t console_due;

static void console_sessions(void)
{
    if (now < console_due)
    {
        return;
    }
    console_due = now + CONSOLE_MS;
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        struct ss_session* s = &table.sessions[i];
        if (s->id && s->phase == SS_CONSOLE && pr_exited(s->leader))
        {
            ended(s);
        }
    }
}

static void graphical_step(void)
{
    struct ss_session* s = ss_find_graphical(&table);
    unsigned left;
    if (s && login.phase == LAUNCH_RUNNING && now >= login.deadline)
    {
        /* A lost ready event must not take down a visible desktop. */
        login.phase = LAUNCH_CHECKING;
        login.deadline = now + COMPOSITOR_MS;
        control_send(CP_STATUS, s->id, 0);
    }
    if (s && login.phase == LAUNCH_CHECKING && now >= login.deadline)
    {
        end_session(s, "first-map-timeout");
    }
    if (!s || s->phase != SS_ENDING)
    {
        return;
    }
    if (control.ending)
    {
        return;
    }
    pr_signal_all(PR_DESKTOP, now);
    if (!pr_wait_empty(PR_DESKTOP, now, graphical.leader_alive, &left))
    {
        survivors("graphical", s->id, left);
        return; /* keeps the session, and so the screen, closed */
    }
    ended(s);
    clear_launch();
}

/* The machine stays up after all. */
static void power_dropped(void)
{
    power.operation = NC_INVALID;
    pr_keep_power(NC_INVALID);
}

/* PID1 can finish quiescing stragglers. Keep owning them until then. */
static uint64_t power_due(void)
{
    if (power.next < power.drain_by
        && (ss_find_graphical(&table) || login.id || pr_ending(PR_DESKTOP) || control.ending || greeter.pid
            || pr_ending(PR_GREETER) || worker.fd >= 0 || query.fd >= 0 || activating()))
    {
        return power.drain_by;
    }
    uint64_t flush_by = power.drain_by - POWER_DRAIN_MS + FAULT_DRAIN_MS;
    if (fault_log.count && power.next < flush_by)
    {
        return flush_by;
    }
    return power.next;
}

/* PID1 answers `ERROR code=unsupported` where the kernel cannot switch the
 * machine off (its reply is text without a terminator). */
static int power_unsupported(const struct nc_buffer* reply)
{
    static const char code[] = "code=unsupported\n";
    for (size_t at = 0; at + sizeof(code) - 1 <= reply->size && reply->size <= sizeof(reply->bytes); ++at)
    {
        if (!memcmp(reply->bytes + at, code, sizeof(code) - 1))
        {
            return 1;
        }
    }
    return 0;
}

static void power_step(void)
{
    if (!power.operation || power.next == UINT64_MAX)
    {
        return;
    }
    refresh_time();
    /* PID1 could kill a writer between creating and syncing the stage. */
    if (worker.fd >= 0 && worker.committing && now >= power.drain_by)
    {
        power_dropped();
        event_id("power-commit-pending", 0);
        return;
    }
    if (now >= power.drain_by + POWER_REPLY_MS - NC_DEADLINE_MS)
    {
        power_dropped();
        event_id("power-timeout", 0);
        return;
    }
    if (now < power_due())
    {
        return;
    }
    static struct nc_buffer reply;
    const char* request = power.operation == NC_REBOOT ? NC_PREFIX "REBOOT\n"
                          : power.operation == NC_HALT ? NC_PREFIX "HALT\n"
                                                       : NC_PREFIX "POWEROFF\n";
    memset(&reply, 0, sizeof(reply));
    int result = nc_exchange_until(request, strlen(request), &reply, power.drain_by + POWER_REPLY_MS);
    struct text_line t;
    event_begin(&t, "power");
    text_ks(
        &t,
        "operation",
        power.operation == NC_REBOOT ? "reboot"
        : power.operation == NC_HALT ? "halt"
                                     : "poweroff"
    );
    text_ks(&t, "result", !result ? "accepted" : result > 0 ? "refused" : "failed");
    if (result < 0)
    {
        text_kv(&t, "errno", (uint64_t)errno);
    }
    emit(&t);
    refresh_time();
    power.next = now + 1000;
    if (result > 0 && power.operation == NC_POWEROFF && power_unsupported(&reply))
    {
        /* The next best: everything stopped and the root sealed. */
        power.operation = NC_HALT;
        power.next = now;
    }
    else if (result && ++power.tries == POWER_TRIES)
    {
        power_dropped();
    }
    else if (!result)
    {
        power.next = UINT64_MAX;
    }
}

static int wait_timeout(void)
{
    /* Console leaders and other session members need not be our children. */
    int timeout = pr_ending(PR_GREETER) || pr_ending(PR_DESKTOP) ? PROBE_MS : -1;
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        const struct ss_session* session = &table.sessions[i];
        /* A sweep can time out with nonchildren still alive. */
        if (session->id && session->phase == SS_CONSOLE)
        {
            timeout = poll_until(timeout, now, console_due);
        }
        if (session->id && session->phase == SS_ENDING && !control.ending)
        {
            timeout = poll_until(timeout, now, now + PROBE_MS);
        }
    }
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        if (clients[i].fd >= 0 && clients[i].state == READING)
        {
            timeout = poll_until(timeout, now, clients[i].deadline);
        }
    }
    if (control.deadline)
    {
        timeout = poll_until(timeout, now, control.deadline);
    }
#ifdef SESSIOND_NATIVE
    timeout = dt_timeout(timeout, now);
    if (control.count)
    {
        timeout = poll_until(timeout, now, control.fresh ? now : now + PROBE_MS);
    }
#endif
    if (control.fd < 0)
    {
        timeout = poll_until(timeout, now, control.retry);
    }
    else if (control.count)
    {
        timeout = poll_until(timeout, now, control.queue[0].deadline);
    }
    if (starting() || (login.phase == LAUNCH_REQUESTED && control.fd < 0) || login.phase == LAUNCH_RUNNING
        || login.phase == LAUNCH_CHECKING)
    {
        timeout = poll_until(timeout, now, login.deadline);
    }
    uint32_t id;
    enum wanted want = greeter_wanted(&id);
    if (!greeter.pid && !pr_ending(PR_GREETER) && !greeter.asked && (want == WANT_LOGIN || want == WANT_LOCK))
    {
        timeout = poll_until(timeout, now, greeter.next);
    }
    if (worker.fd >= 0 && !worker.detached)
    {
        timeout = poll_until(timeout, now, worker.deadline);
    }
    if (query.fd >= 0 && !query.detached)
    {
        timeout = poll_until(timeout, now, query.deadline);
    }
    if (activation.fd >= 0)
    {
        timeout = poll_until(timeout, now, activation.deadline);
    }
    if (activation.find.fd >= 0)
    {
        timeout = poll_until(timeout, now, activation.find.deadline);
    }
    if (listing.fd >= 0)
    {
        timeout = poll_until(timeout, now, listing.deadline);
    }
    if (accept_after > now)
    {
        timeout = poll_until(timeout, now, accept_after);
    }
    /* /run does not outlive the machine: no cleaning during a shutdown. */
    if (!power.operation && pr_runtime_due() != UINT64_MAX)
    {
        timeout = poll_until(timeout, now, pr_runtime_due());
    }
    if (power.operation && power.next != UINT64_MAX)
    {
        timeout = poll_until(timeout, now, power_due());
        timeout = poll_until(timeout, now, power.drain_by + POWER_REPLY_MS - NC_DEADLINE_MS);
    }
    if (fault_log.count)
    {
        timeout = poll_until(timeout, now, fault_log.resume ? fault_log.resume : fault_log.due);
    }
    return timeout;
}

/* PID1 started this process after another one died. Its graphical session
 * died with it, the sessions on consoles did not, and neither did its word
 * that the machine goes down. */
static void restore(void)
{
    const uint32_t operation = pr_restore(&table);
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        if (table.sessions[i].id)
        {
            event_id("restored", table.sessions[i].id);
        }
    }
    if (operation == NC_REBOOT || operation == NC_POWEROFF || operation == NC_HALT)
    {
        power.operation = power.requested = (enum nc_operation)operation;
        power.next = now;
        power.drain_by = now + POWER_DRAIN_MS;
        event_id("power-resumed", 0);
    }
}

static int ready_descriptor(char** environment)
{
    const char* value = 0;
    for (; environment && *environment; ++environment)
    {
        if (!strncmp(*environment, "OK_SERVICE_READY_FD=", 20))
        {
            if (value)
            {
                return -2;
            }
            value = *environment + 20;
        }
    }
    if (!value)
    {
        return -1;
    }
    uint64_t descriptor;
    if (sp_unsigned(value, strlen(value), 31, &descriptor) < 0 || descriptor < 3)
    {
        return -2;
    }
    return (int)descriptor;
}

int main(int argc, char** argv, char** environment)
{
    STARTUP("sessiond", "start");
    (void)argv;
    int ready = ready_descriptor(environment);
    if (argc != 1 || geteuid() || getegid() || ready == -2)
    {
        fputs("sessiond: invalid service launch\n", stderr);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN); /* child pipes; sockets use MSG_NOSIGNAL */
    ss_init(&table);
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        clients[i].fd = -1;
    }
    if (st_clock(&now) < 0)
    {
        perror("sessiond: clock");
        return 1;
    }
    if (pr_display_directory() < 0)
    {
        perror("sessiond: " CP_DIRECTORY);
        return 1;
    }
    int listener = st_listen_at(SS_PATH);
    if (listener < 0)
    {
        perror("sessiond: listen");
        return 1;
    }
    restore(); /* only one process has the socket */
    STARTUP("sessiond", "restored");
#ifdef SESSIOND_NATIVE
    session_audio_init();
    if (dt_open() < 0)
    {
        return 1;
    }
    /* The kernel never goes away: 'connected' for good. */
    control.fd = 0;
    control.pid = getpid();
#endif
    STARTUP("sessiond", "config");
    int children = child_events_open();
    if (children < 0)
    {
        perror("sessiond: child events");
        return 1;
    }
    if (ready >= 0)
    {
        ssize_t count;
        do
        {
            count = write(ready, "R", 1);
        } while (count < 0 && errno == EINTR);
        close(ready);
        if (count != 1)
        {
            perror("sessiond: ready");
            return 1;
        }
    }
    STARTUP("sessiond", "ready");
    pr_runtime_resume();
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SESSIOND ready");
    text_kv(&t, "pid", (uint64_t)getpid());
    text_add(&t, " protocols=" DISPLAY_PROTOCOL "OKSESS1-enroll-login,desktop-start-fd");
    emit(&t);
    for (;;)
    {
#ifdef SESSIOND_NATIVE
        struct pollfd wait[9 + PR_SESSIONS + CLIENTS + DT_POLLS];
#else
        struct pollfd wait[9 + PR_SESSIONS + CLIENTS];
#endif
        struct client* owner[CLIENTS];
        unsigned count = 0;
        refresh_time();
        wait[0] = (struct pollfd){.fd = listener, .events = now >= accept_after ? POLLIN : 0};
        wait[1] = (struct pollfd){.fd = children, .events = POLLIN};
        /* Negative descriptors are left out: not every poll ignores them. */
        unsigned used = 2, worker_at = 0, query_at = 0;
#ifdef SESSIOND_NATIVE
        used += dt_poll(wait + used);
#else
        unsigned control_at = 0;
        if (control.fd >= 0)
        {
            control_at = used;
            wait[used++] = (struct pollfd){.fd = control.fd, .events = POLLIN};
        }
#endif
        if (worker.fd >= 0)
        {
            worker_at = used;
            wait[used++] = (struct pollfd){.fd = worker.fd, .events = POLLIN};
        }
        if (starting() && !awaiting_status())
        {
            wait[used++] = (struct pollfd){.fd = login.exec_fd, .events = POLLIN};
        }
        if (query.fd >= 0)
        {
            query_at = used;
            wait[used++] = (struct pollfd){.fd = query.fd, .events = POLLIN};
        }
        if (activating())
        {
            const int fd = activation.fd >= 0 ? activation.fd : activation.find.fd;
            wait[used++] = (struct pollfd){.fd = fd, .events = POLLIN};
        }
        if (listing.fd >= 0)
        {
            wait[used++] = (struct pollfd){.fd = listing.fd, .events = POLLIN};
        }
        for (int session = 0; session < PR_SESSIONS; ++session)
        {
            const int fd = pr_empty_descriptor((enum pr_session)session);
            if (fd >= 0)
            {
                wait[used++] = (struct pollfd){.fd = fd, .events = POLLIN};
            }
        }
        const unsigned log_at = used;
        used += fault_poll(wait + used);
        const unsigned first = used;
        for (unsigned i = 0; i < CLIENTS; ++i)
        {
            if (clients[i].fd >= 0)
            {
                owner[count++] = &clients[i];
                wait[used++] = (struct pollfd){.fd = clients[i].fd, .events = POLLIN};
            }
        }
        int events = poll(wait, used, wait_timeout());
        if (events < 0 && (errno == ENOMEM || errno == EAGAIN))
        {
            if (st_clock(&now) < 0 || server_backoff(wait_timeout()) < 0)
            {
                perror("sessiond: backoff");
                return 1;
            }
            /* Try each nonblocking input once. Only waitpid handles exits. */
            for (unsigned i = 0; i < used; ++i)
            {
                wait[i].revents = i == 1 ? 0 : POLLIN;
            }
            events = 1;
        }
        if (events < 0 && errno != EINTR)
        {
            perror("sessiond: poll");
            return 1;
        }
        if (fault_log.count)
        {
            refresh_time();
            fault_step(now, events > 0 && log_at < first ? wait[log_at].revents : 0);
        }
        power_step();
        expire_control();
        if (expire_worker(&worker))
        {
            worker_at = 0;
        }
        if (expire_worker(&query))
        {
            query_at = 0;
        }
        if (events > 0)
        {
            if (wait[1].revents & (POLLERR | POLLHUP | POLLNVAL))
            {
                fputs("sessiond: lost child events\n", stderr);
                return 1;
            }
            const short terminal = POLLERR | POLLNVAL | POLLHUP;
            for (unsigned i = 0; i < count; ++i)
            {
                const struct pollfd* fd = &wait[first + i];
                if (owner[i]->fd != fd->fd)
                {
                    continue;
                }
                if ((fd->revents & POLLIN) && !(fd->revents & POLLNVAL))
                {
                    client_readable(owner[i]);
                    power_step();
                }
                if ((fd->revents & terminal) && owner[i]->fd == fd->fd)
                {
                    disconnect_client(owner[i]);
                }
            }
            if (worker_at && wait[worker_at].revents && worker.fd == wait[worker_at].fd)
            {
                worker_readable(&worker);
            }
            if (query_at && wait[query_at].revents && query.fd == wait[query_at].fd)
            {
                worker_readable(&query);
            }
#ifndef SESSIOND_NATIVE
            if (control_at && wait[control_at].revents && control.fd == wait[control_at].fd)
            {
                short flags = wait[control_at].revents;
                if ((flags & POLLIN) && !(flags & POLLNVAL))
                {
                    compositor_readable();
                }
                if ((flags & terminal) && control.fd == wait[control_at].fd && !compositor_expired())
                {
                    control_close();
                }
            }
#endif
            if (wait[0].revents & POLLIN)
            {
                accept_client(listener);
            }
        }
        power_step();
        expire_control();
        reap_children();
        launch_step();
        console_sessions();
        activation_step();
        list_step();
#ifdef SESSIOND_NATIVE
        desktop_step();
#else
        if (control.fd < 0)
        {
            connect_compositor();
        }
#endif
        graphical_step();
        greeter_step();
        power_step();
        if (!power.operation)
        {
            pr_runtime_step(now);
        }
        for (unsigned i = 0; i < CLIENTS; ++i)
        {
            if (clients[i].fd >= 0 && clients[i].state == READING && now >= clients[i].deadline)
            {
                refuse(&clients[i], "timeout");
            }
        }
    }
}
