/*
 * seatd: the seat0 lease broker (docs/SEAT_SESSION.md).
 *
 * A root service listening on /run/seatd.sock. Seat clients (a compositor,
 * apps/seatclient) register with OPEN and keep their connection; the broker
 * policy (apps/seat/seat_broker.c) decides which one is enabled. Control
 * connections ask for STATUS, or, from a root peer, SWITCH and REVOKE.
 *
 * Under PID1 it is a notify service: readiness (one byte on
 * OK_SERVICE_READY_FD) means the socket is listening. Started from a root
 * shell without that variable it runs the same way without notifying.
 *
 * Console records (scripts/test_seat_broker.py reads them):
 *   OK_SEATD ready pid=P protocols=OKSEAT1-revoked
 *   OK_SEATD event=NAME id=N pid=P grant=G
 *   OK_SEATD open id=N pid=P uid=U
 *   OK_SEATD acquired id=N grant=G generation=L | acquire_failed id=N grant=G errno=E
 *   OK_SEATD control=STATUS|SWITCH|REVOKE pid=P uid=U result=ok|CODE
 */
#include "../lib/publish.h"
#include "../lib/server_wait.h"
#include "../lib/startup.h"
#include "../login/system_users.h"
#include "../seat/seat_broker.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

enum
{
    CONNECTIONS = SB_CLIENTS + 2,
    OUTPUT = 1024,
    INPUT_PASS = 65536, /* more than the kernel queues for a socket */
    CONTROL_MS = 1000,
    ACCEPT_RETRY_MS = 250
};

struct connection
{
    int fd;
    struct ok_ucred peer;
    uint32_t client;   /* broker id once OPENed, else 0 */
    int closing;       /* answered, refused or broken */
    uint64_t deadline; /* first request or pending switch */
    uint64_t handoff;  /* the pending SWITCH, else 0 */
    char input[2 * SP_LINE];
    size_t used;
    char output[OUTPUT];
    size_t queued, sent;
    size_t enable; /* where an ENABLE ends that has not left us, else 0 */
};

static struct sb_broker broker;
static struct connection connections[CONNECTIONS];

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

static void reset(struct connection* c)
{
    if (c->fd >= 0)
    {
        close(c->fd);
    }
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static struct connection* for_client(uint32_t id)
{
    for (int i = 0; i < CONNECTIONS; ++i)
    {
        if (connections[i].fd >= 0 && connections[i].client == id)
        {
            return &connections[i];
        }
    }
    return 0;
}

static int queue_text(struct connection* c, const char* text, size_t size)
{
    if (c->closing)
    {
        return -1;
    }
    if (c->queued + size > OUTPUT)
    {
        /* A client that does not read its events loses the connection. */
        c->closing = 1;
        c->queued = c->sent = 0;
        c->enable = c->enable ? (size_t)-1 : 0;
        return -1;
    }
    memcpy(c->output + c->queued, text, size);
    c->queued += size;
    return 0;
}

static int queue(struct connection* c, const struct sp_message* message)
{
    char line[SP_LINE + 1];
    size_t size = sp_encode(message, line, sizeof(line));
    return size ? queue_text(c, line, size) : -1;
}

static int alive(int32_t pid)
{
    return kill(pid, 0) == 0 || errno == EPERM;
}

static void apply(struct sb_actions* actions)
{
    for (unsigned i = 0; i < actions->count; ++i)
    {
        const struct sb_action* a = &actions->items[i];
        struct connection* c = for_client(a->id);
        struct text_line t;
        text_reset(&t);
        text_add(&t, "OK_SEATD");
        text_ks(&t, "event", a->event);
        text_kv(&t, "id", a->id);
        text_add(&t, " pid=");
        text_i64(&t, a->pid);
        text_kv(&t, "grant", a->grant);
        text_add(&t, "\n");
        text_emit(1, &t);
        if (a->kind == SB_SEND_ENABLE || a->kind == SB_SEND_DISABLE)
        {
            struct sp_message m = {.kind = a->kind == SB_SEND_ENABLE ? SP_ENABLE : SP_DISABLE, .grant = a->grant};
            if (c && a->kind == SB_SEND_ENABLE)
            {
                c->enable = queue(c, &m) < 0 ? (size_t)-1 : c->queued;
            }
            else if (c)
            {
                queue(c, &m);
            }
        }
        else if (a->kind == SB_KILL)
        {
            /* The holder's exit is the only way to end its lease from here. */
            if (kill(a->pid, SIGKILL) < 0 && errno != ESRCH)
            {
                text_reset(&t);
                text_add(&t, "OK_SEATD kill_failed pid=");
                text_i64(&t, a->pid);
                text_kv(&t, "errno", (uint64_t)errno);
                text_add(&t, "\n");
                text_emit(1, &t);
            }
        }
    }
    actions->count = 0;
}

static void status_reply(struct connection* c)
{
    struct text_line t;
    const struct sb_client* active = sb_find(&broker, broker.active);
    text_reset(&t);
    text_add(&t, "OKSEAT1 STATUS");
    text_kv(&t, "active", active && active->state == SB_ACTIVE && active->generation ? active->id : 0);
    text_kv(&t, "enables", broker.enables);
    text_kv(&t, "switches", broker.switches);
    text_kv(&t, "revocations", broker.revocations);
    text_kv(&t, "forced", broker.forced);
    text_add(&t, "\n");
    queue_text(c, t.bytes, t.size);
    for (int slot = 0; slot < SB_CLIENTS; ++slot)
    {
        const struct sb_client* client = &broker.clients[slot];
        if (client->state == SB_FREE)
        {
            continue;
        }
        text_reset(&t);
        text_add(&t, "CLIENT");
        text_kv(&t, "id", client->id);
        text_add(&t, " pid=");
        text_i64(&t, client->pid);
        text_kv(&t, "uid", client->uid);
        text_ks(
            &t,
            "state",
            client->state == SB_ACTIVE && !client->generation ? "enabled" : sb_state_name(client->state)
        );
        text_kv(&t, "grant", client->grant);
        text_kv(&t, "generation", client->generation);
        text_kv(&t, "error", (uint64_t)client->acquire_error);
        text_add(&t, "\n");
        queue_text(c, t.bytes, t.size);
    }
    queue_text(c, "END\n", 4);
}

static void log_control(const struct connection* c, const char* request, const char* result)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SEATD");
    text_ks(&t, "control", request);
    text_kv(&t, "pid", (uint64_t)c->peer.pid);
    text_kv(&t, "uid", c->peer.uid);
    text_ks(&t, "result", result);
    text_add(&t, "\n");
    text_emit(1, &t);
}

static void log_client(
    const char* what,
    uint32_t id,
    const char* key1,
    uint64_t value1,
    const char* key2,
    uint64_t value2,
    const char* key3,
    uint64_t value3
)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SEATD ");
    text_add(&t, what);
    text_kv(&t, "id", id);
    text_kv(&t, key1, value1);
    text_kv(&t, key2, value2);
    if (key3)
    {
        text_kv(&t, key3, value3);
    }
    text_add(&t, "\n");
    text_emit(1, &t);
}

static void control_result(struct connection* c, const char* request, int error)
{
    struct sp_message m = {.kind = error ? SP_ERROR : SP_OK};
    if (error)
    {
        const char* code = sp_errno_code(error);
        memcpy(m.code, code, strlen(code) + 1);
    }
    queue(c, &m);
    log_control(c, request, error ? m.code : "ok");
}

static void handle(struct connection* c, const struct sp_message* m, uint64_t now)
{
    struct sb_actions actions = {0};
    if (!c->client)
    {
        if (c->closing || c->handoff)
        {
            return;
        }
        /* The first request decides what the connection is. */
        c->deadline = 0;
        switch (m->kind)
        {
            case SP_OPEN:
            {
                /* An enabled client may take the lease and so the screen and the
                 * keyboard: only root's and the display user's programs register. */
                if (c->peer.uid && c->peer.uid != OK_SYSTEM_DISPLAY_UID)
                {
                    control_result(c, "OPEN", EPERM);
                    c->closing = 1;
                    return;
                }
                c->client = sb_open(&broker, (int32_t)c->peer.pid, c->peer.uid, c->peer.gid);
                if (!c->client)
                {
                    control_result(c, "OPEN", errno);
                    c->closing = 1;
                    return;
                }
                struct sp_message opened = {.kind = SP_OPENED, .id = c->client};
                queue(c, &opened);
                log_client("open", c->client, "pid", (uint64_t)c->peer.pid, "uid", c->peer.uid, 0, 0);
                return;
            }
            case SP_KEYBOARD:
            case SP_MOUSE:
            case SP_DEFAULTS:
            {
                char extra;
                if (c->used || st_receive(c->fd, &extra, 1) >= 0 || errno != EAGAIN)
                {
                    c->closing = 1;
                    return;
                }
                /* A peer can change only its own applications. */
                struct text_line path = {0};
                text_u64(text_add(&path, "/run/seat-"), c->peer.uid);
                text_add(&path, m->kind == SP_KEYBOARD ? ".keyboard" : m->kind == SP_MOUSE ? ".mouse" : ".defaults");
                char options[] = {(char)('0' + m->first), (char)('0' + m->second), 0};
                control_result(c, "OPTIONS", publish_value(path.bytes, options) ? EIO : 0);
                c->closing = 1;
                return;
            }
            case SP_STATUS:
                status_reply(c);
                log_control(c, "STATUS", "ok");
                c->closing = 1;
                return;
            case SP_SWITCH:
            case SP_REVOKE:
            {
                int accepted = 0;
                /* Authority comes from SO_PEERCRED, never from the request. */
                errno = EPERM;
                if (!c->peer.uid && m->kind == SP_REVOKE)
                {
                    accepted = !sb_revoke(&broker, now, &actions);
                }
                else if (!c->peer.uid)
                {
                    c->handoff = sb_switch(&broker, (uint32_t)m->id, now, &actions);
                    if (c->handoff)
                    {
                        c->deadline = now + SB_SWITCH_MS;
                        apply(&actions);
                        return;
                    }
                }
                control_result(c, m->kind == SP_SWITCH ? "SWITCH" : "REVOKE", accepted ? 0 : errno);
                apply(&actions);
                c->closing = 1;
                return;
            }
            default:
                c->closing = 1;
                return;
        }
    }
    switch (m->kind)
    {
        case SP_ACQUIRED:
        case SP_ACQUIRE_FAILED:
            if (!sb_acquired(&broker, c->client, m->grant, m->generation, (int)m->error, now, &actions))
            {
                if (m->kind == SP_ACQUIRED)
                {
                    log_client("acquired", c->client, "grant", m->grant, "generation", m->generation, 0, 0);
                }
                else
                {
                    log_client("acquire_failed", c->client, "grant", m->grant, "errno", m->error, 0, 0);
                }
            }
            apply(&actions);
            return;
        case SP_REVOKED:
            if (!sb_revoked(&broker, c->client, m->grant))
            {
                log_client("revoked", c->client, "grant", m->grant, "errno", EACCES, 0, 0);
            }
            return;
        case SP_DISABLED:
            sb_disabled(&broker, c->client, m->grant, &actions);
            apply(&actions);
            return;
        default:
            /* A registered client sends only lease reports. */
            c->closing = 1;
            return;
    }
}

/* Only after the connection's input: what a client said before it left counts. */
static void drop(struct connection* c, uint64_t now)
{
    const struct sb_client* client = sb_find(&broker, c->client);
    uint32_t id = c->client;
    int unsent = c->enable != 0; /* It cannot act on an ENABLE that we still have. */
    int32_t pid = (int32_t)c->peer.pid;
    reset(c);
    if (client)
    {
        struct sb_actions actions = {0};
        sb_closed(&broker, id, !unsent && alive(pid), now, &actions);
        apply(&actions);
    }
}

/* A control peer has one request. After it only the answer matters, even to a
 * peer that has shut down its side. */
static int listening(const struct connection* c)
{
    return c->fd >= 0 && (c->client || !(c->closing || c->handoff));
}

static void service_input(struct connection* c, uint64_t now)
{
    int open = 1;
    /* All that was there when the pass began, so all of a dead client, but no
     * end of it: one that keeps sending must not keep seatd from its deadlines. */
    for (size_t left = INPUT_PASS; left && open && listening(c);)
    {
        ssize_t count = st_receive(c->fd, c->input + c->used, sizeof(c->input) - c->used);
        if (count <= 0)
        {
            open = count < 0 && (errno == EINTR || errno == EAGAIN);
            left = open && errno == EINTR ? left - 1 : 0;
            continue;
        }
        left -= left < (size_t)count ? left : (size_t)count;
        c->used += (size_t)count;
        int length;
        while ((length = sp_line(c->input, c->used)) > 0)
        {
            struct sp_message m;
            open = open && !sp_parse(c->input, (size_t)length, &m);
            c->used -= (size_t)length;
            memmove(c->input, c->input + length, c->used);
            if (open)
            {
                handle(c, &m, now);
            }
        }
        open = open && !length;
    }
    if (!open || (c->client && c->closing))
    {
        drop(c, now);
    }
}

static void service_output(struct connection* c)
{
    while (c->sent < c->queued)
    {
        ssize_t count = st_send(c->fd, c->output + c->sent, c->queued - c->sent);
        if (count > 0)
        {
            c->sent += (size_t)count;
            c->enable = c->sent < c->enable ? c->enable : 0;
            continue;
        }
        if (count < 0 && (errno == EAGAIN || errno == EINTR))
        {
            return;
        }
        c->closing = 1;
        if (c->client)
        {
            return; /* It may have reported something before it closed: read first. */
        }
        break;
    }
    c->queued = c->sent = 0;
}

/* What the reports and deadlines of this pass mean for one connection. */
static void settle(struct connection* c, uint64_t now)
{
    int late = c->deadline && now >= c->deadline;
    int result = c->handoff ? sb_switch_result(&broker, c->handoff) : 0;
    if (c->handoff && (result || late))
    {
        control_result(c, "SWITCH", result > 0 ? 0 : late ? ETIMEDOUT : EBUSY);
        c->handoff = 0;
        c->deadline = 0;
        c->closing = 1;
    }
    else if (late)
    {
        c->closing = 1;
    }
    service_output(c);
    if (c->client ? !sb_find(&broker, c->client) : c->closing && !c->queued)
    {
        reset(c);
    }
}

static uint64_t accept_after;

static void accept_one(int listener, uint64_t now)
{
    int fd = ok_accept4(listener, 0, 0, OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC);
    if (fd < 0)
    {
        if (errno != EAGAIN && errno != EINTR)
        {
            /* Without descriptors the queued connection keeps the listener readable. */
            accept_after = now + ACCEPT_RETRY_MS;
        }
        return;
    }
    for (int i = 0; i < CONNECTIONS; ++i)
    {
        struct connection* c = &connections[i];
        if (c->fd >= 0)
        {
            continue;
        }
        reset(c);
        c->fd = fd;
        if (st_peer(fd, &c->peer) < 0)
        {
            reset(c);
            return;
        }
        c->deadline = now + CONTROL_MS;
        return;
    }
    close(fd); /* full: the client sees EOF */
}

static int wait_timeout(uint64_t now)
{
    int timeout = sb_timeout(&broker, now);
    if (accept_after > now)
    {
        timeout = poll_until(timeout, now, accept_after);
    }
    for (int i = 0; i < CONNECTIONS; ++i)
    {
        const struct connection* c = &connections[i];
        /* A failed write leaves the last reports to read before closing. */
        if (c->fd >= 0 && c->client && c->closing)
        {
            return 0;
        }
        if (c->fd >= 0 && c->deadline)
        {
            timeout = poll_until(timeout, now, c->deadline);
        }
    }
    return timeout;
}

int main(int argc, char** argv, char** environment)
{
    STARTUP("seatd", "start");
    (void)argv;
    int ready = ready_descriptor(environment);
    if (argc != 1 || geteuid() || getegid() || ready == -2)
    {
        fputs("seatd: invalid service launch\n", stderr);
        return 1;
    }
    sb_init(&broker);
    for (int i = 0; i < CONNECTIONS; ++i)
    {
        connections[i].fd = -1;
        reset(&connections[i]);
    }
    int listener = st_listen();
    if (listener < 0)
    {
        perror("seatd: listen");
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
            perror("seatd: ready");
            return 1;
        }
    }
    STARTUP("seatd", "ready");
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SEATD ready");
    text_kv(&t, "pid", (uint64_t)getpid());
    text_add(&t, " protocols=OKSEAT1-revoked");
    text_add(&t, "\n");
    text_emit(1, &t);
    for (;;)
    {
        struct pollfd wait[1 + CONNECTIONS];
        wait[0] = (struct pollfd){.fd = listener, .events = POLLIN};
        for (int i = 0; i < CONNECTIONS; ++i)
        {
            struct connection* c = &connections[i];
            const int events = (listening(c) ? POLLIN : 0) | (c->queued ? POLLOUT : 0);
            /* An unread end of file would wake us all the time. */
            wait[1 + i] = (struct pollfd){.fd = events ? c->fd : -1, .events = (short)events};
        }
        uint64_t now;
        if (st_clock(&now) < 0)
        {
            perror("seatd: clock");
            return 1;
        }
        if (now < accept_after)
        {
            wait[0].events = 0;
        }
        if (poll(wait, 1 + CONNECTIONS, wait_timeout(now)) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            if ((errno != ENOMEM && errno != EAGAIN) || st_clock(&now) < 0 || server_backoff(wait_timeout(now)) < 0)
            {
                perror("seatd: poll");
                return 1;
            }
            wait[0].revents = POLLIN;
        }
        if (st_clock(&now) < 0)
        {
            perror("seatd: clock");
            return 1;
        }
        /* The dead send nothing more: look first, so that the input below is
         * all there is. Reports come before the deadlines they answer. */
        const struct sb_client* holder = sb_find(&broker, broker.active);
        uint32_t gone = holder && holder->state == SB_KILLING && !alive(holder->pid) ? holder->id : 0;
        if (wait[0].revents & POLLIN)
        {
            accept_one(listener, now);
        }
        /* The poll only ends the wait. What it saw may be old by now. */
        for (int i = 0; i < CONNECTIONS; ++i)
        {
            struct connection* c = &connections[i];
            if (listening(c))
            {
                service_input(c, now);
                if (c->client && (wait[1 + i].revents & (POLLHUP | POLLERR)))
                {
                    drop(c, now);
                }
            }
        }
        struct sb_actions actions = {0};
        sb_gone(&broker, gone, &actions);
        sb_tick(&broker, now, &actions);
        apply(&actions);
        for (int i = 0; i < CONNECTIONS; ++i)
        {
            if (connections[i].fd >= 0)
            {
                settle(&connections[i], now);
            }
        }
    }
}
