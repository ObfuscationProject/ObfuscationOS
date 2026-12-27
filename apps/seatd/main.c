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
 *   OK_SEATD ready pid=P
 *   OK_SEATD event=NAME id=N pid=P grant=G
 *   OK_SEATD open id=N pid=P uid=U
 *   OK_SEATD acquired id=N grant=G generation=L | acquire_failed id=N grant=G errno=E
 *   OK_SEATD control=STATUS|SWITCH|REVOKE pid=P uid=U result=ok|CODE
 */
#include "../lib/server_wait.h"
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
    CONTROL_MS = 1000
};

struct connection
{
    int fd;
    struct ok_ucred peer;
    int slot;          /* broker slot once OPENed, else -1 */
    int closing;       /* close once the output drained */
    uint64_t deadline; /* first request or pending switch */
    uint32_t target;
    uint64_t grant;
    char input[2 * SP_LINE];
    size_t used;
    char output[OUTPUT];
    size_t queued, sent;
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
    c->slot = -1;
}

static struct connection* for_slot(int slot)
{
    for (int i = 0; i < CONNECTIONS; ++i)
    {
        if (connections[i].fd >= 0 && connections[i].slot == slot)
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
        struct connection* c = for_slot(a->slot);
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
            if (c)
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
        else if (c && broker.clients[a->slot].state == SB_FREE)
        {
            /* An inherited socket can outlive the killed holder. */
            reset(c);
        }
    }
    actions->count = 0;
}

static void status_reply(struct connection* c)
{
    struct text_line t;
    const struct sb_client* active = broker.active >= 0 ? &broker.clients[broker.active] : 0;
    text_reset(&t);
    text_add(&t, "OKSEAT1 STATUS");
    text_kv(&t, "active", active && sb_switch_result(&broker, active->id, active->grant) == 1 ? active->id : 0);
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
    int error = 0;
    if (c->closing || c->target)
    {
        return;
    }
    if (c->slot < 0)
    {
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
                int slot = sb_open(&broker, (int32_t)c->peer.pid, c->peer.uid, c->peer.gid, now, &actions);
                if (slot < 0)
                {
                    control_result(c, "OPEN", errno);
                    c->closing = 1;
                    return;
                }
                c->slot = slot;
                struct sp_message opened = {.kind = SP_OPENED, .id = broker.clients[slot].id};
                queue(c, &opened);
                log_client("open", (uint32_t)opened.id, "pid", (uint64_t)c->peer.pid, "uid", c->peer.uid, 0, 0);
                apply(&actions);
                return;
            }
            case SP_STATUS:
                status_reply(c);
                log_control(c, "STATUS", "ok");
                c->closing = 1;
                return;
            case SP_SWITCH:
            case SP_REVOKE:
                /* Authority comes from SO_PEERCRED, never from the request. */
                if (c->peer.uid)
                {
                    error = EPERM;
                }
                else if (m->kind == SP_SWITCH)
                {
                    uint32_t id = (uint32_t)m->id;
                    if (!sb_switch(&broker, id, now, &actions, &error) || error == EALREADY)
                    {
                        c->target = id;
                        c->grant = broker.target >= 0 ? broker.next_grant + 1 : broker.clients[broker.active].grant;
                        c->deadline = now + SB_SWITCH_MS;
                        apply(&actions);
                        return;
                    }
                }
                else
                {
                    sb_revoke(&broker, now, &actions, &error);
                }
                control_result(c, m->kind == SP_SWITCH ? "SWITCH" : "REVOKE", error);
                apply(&actions);
                c->closing = 1;
                return;
            default:
                c->closing = 1;
                return;
        }
    }
    const struct sb_client* client = &broker.clients[c->slot];
    switch (m->kind)
    {
        case SP_ACQUIRED:
        case SP_ACQUIRE_FAILED:
            if (sb_acquired(&broker, c->slot, m->grant, m->generation, (int)m->error) == 0)
            {
                if (m->kind == SP_ACQUIRED)
                {
                    log_client("acquired", client->id, "grant", m->grant, "generation", m->generation, 0, 0);
                }
                else
                {
                    log_client("acquire_failed", client->id, "grant", m->grant, "errno", m->error, 0, 0);
                }
            }
            return;
        case SP_DISABLED:
            sb_disabled(&broker, c->slot, m->grant, now, &actions);
            apply(&actions);
            return;
        default:
            /* A registered client sends only lease reports. */
            c->closing = 1;
            return;
    }
}

static void drop(struct connection* c, uint64_t now)
{
    int slot = c->slot;
    int32_t pid = (int32_t)c->peer.pid;
    reset(c);
    if (slot >= 0)
    {
        struct sb_actions actions = {0};
        sb_closed(&broker, slot, alive(pid), now, &actions);
        apply(&actions);
    }
}

static void expire_connection(struct connection* c, uint64_t now)
{
    if (c->fd < 0 || c->slot >= 0 || !c->deadline || now < c->deadline)
    {
        return;
    }
    if (!c->target)
    {
        drop(c, now);
        return;
    }
    control_result(c, "SWITCH", ETIMEDOUT);
    c->target = 0;
    c->deadline = 0;
    c->closing = 1;
}

static void finish_switch(struct connection* c, uint64_t now)
{
    /* A later client's read can advance the clock past this request. */
    if (c->fd < 0 || !c->target)
    {
        return;
    }
    expire_connection(c, now);
    if (c->target)
    {
        int result = sb_switch_result(&broker, c->target, c->grant);
        if (result)
        {
            control_result(c, "SWITCH", result < 0 ? EBUSY : 0);
            c->deadline = 0;
            c->target = 0;
            c->closing = 1;
        }
    }
}

static int check_deadlines(uint64_t* now)
{
    if (st_clock(now) < 0)
    {
        return -1;
    }
    struct sb_actions actions = {0};
    sb_tick(&broker, *now, &actions);
    apply(&actions);
    return 0;
}

static int service_input(struct connection* c, uint64_t* now, int terminal)
{
    if (terminal)
    {
        /* A departing holder must not be enabled again on release. */
        broker.clients[c->slot].connected = 0;
        c->queued = c->sent = 0;
    }
    /* One receive per pass lets other clients and deadlines run. */
    ssize_t count = st_receive(c->fd, c->input + c->used, sizeof(c->input) - c->used);
    int error = errno;
    if (check_deadlines(now) < 0)
    {
        return -1;
    }
    expire_connection(c, *now);
    if (c->fd < 0 || c->closing)
    {
        return 0;
    }
    if (!count || (count < 0 && error != EINTR && (terminal || error != EAGAIN)))
    {
        drop(c, *now);
        return 0;
    }
    if (count < 0)
    {
        return 0;
    }
    c->used += (size_t)count;
    for (;;)
    {
        int length = sp_line(c->input, c->used);
        if (length < 0)
        {
            drop(c, *now);
            return 0;
        }
        if (!length)
        {
            break;
        }
        struct sp_message m;
        int parsed = sp_parse(c->input, (size_t)length, &m);
        memmove(c->input, c->input + length, c->used - (size_t)length);
        c->used -= (size_t)length;
        if (parsed < 0)
        {
            drop(c, *now);
            return 0;
        }
        handle(c, &m, *now);
        if (c->fd < 0 || c->closing)
        {
            break;
        }
    }
    /* A final DISABLED may span more than one receive. */
    if (terminal && c->fd >= 0 && (c->closing || broker.clients[c->slot].state != SB_DISABLING))
    {
        drop(c, *now);
    }
    return 0;
}

static void service_output(struct connection* c, uint64_t now)
{
    while (c->sent < c->queued)
    {
        ssize_t count = st_send(c->fd, c->output + c->sent, c->queued - c->sent);
        if (count > 0)
        {
            c->sent += (size_t)count;
            continue;
        }
        if (count < 0 && (errno == EAGAIN || errno == EINTR))
        {
            return;
        }
        drop(c, now);
        return;
    }
    c->queued = c->sent = 0;
    if (c->closing)
    {
        drop(c, now);
    }
}

static void accept_one(int listener)
{
    int fd = ok_accept4(listener, 0, 0, OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC);
    if (fd < 0)
    {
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
        uint64_t now;
        if (st_clock(&now) < 0 || st_peer(fd, &c->peer) < 0)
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
    for (int i = 0; i < CONNECTIONS; ++i)
    {
        const struct connection* c = &connections[i];
        if (c->fd >= 0 && c->deadline)
        {
            timeout = poll_until(timeout, now, c->deadline);
        }
    }
    return timeout;
}

int main(int argc, char** argv, char** environment)
{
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
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SEATD ready");
    text_kv(&t, "pid", (uint64_t)getpid());
    text_add(&t, "\n");
    text_emit(1, &t);
    for (;;)
    {
        uint64_t now;
        if (st_clock(&now) < 0)
        {
            perror("seatd: clock");
            return 1;
        }
        /* Dropping a holder may queue an event for an earlier slot. */
        for (int i = 0; i < CONNECTIONS;)
        {
            struct connection* c = &connections[i];
            if (c->fd >= 0 && c->closing && !c->queued)
            {
                drop(c, now);
                i = 0;
                continue;
            }
            ++i;
        }
        struct pollfd wait[1 + CONNECTIONS];
        wait[0] = (struct pollfd){.fd = listener, .events = POLLIN};
        for (int i = 0; i < CONNECTIONS; ++i)
        {
            struct connection* c = &connections[i];
            wait[1 + i] =
                (struct pollfd){.fd = c->fd, .events = (short)((c->closing ? 0 : POLLIN) | (c->queued ? POLLOUT : 0))};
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
            /* Probe nonblocking sockets even under sustained pressure. */
            for (int i = 0; i <= CONNECTIONS; ++i)
            {
                wait[i].revents = wait[i].events;
            }
        }
        if (check_deadlines(&now) < 0)
        {
            perror("seatd: clock");
            return 1;
        }
        for (int i = 0; i < CONNECTIONS; ++i)
        {
            struct connection* c = &connections[i];
            if (c->fd < 0 || c->fd != wait[1 + i].fd)
            {
                continue;
            }
            short events = wait[1 + i].revents;
            int terminal = events & (POLLERR | POLLHUP);
            expire_connection(c, now);
            if (c->fd < 0)
            {
                continue;
            }
            if ((events & POLLNVAL) || (terminal && (c->slot < 0 || c->closing || !(events & POLLIN))))
            {
                drop(c, now);
                continue;
            }
            if (!c->closing && (events & POLLIN) && service_input(c, &now, terminal) < 0)
            {
                perror("seatd: clock");
                return 1;
            }
            if (c->fd >= 0 && c->queued)
            {
                service_output(c, now);
            }
        }
        /* Consume old events before accept can reuse a retired descriptor. */
        if (wait[0].revents & POLLIN)
        {
            accept_one(listener);
        }
        for (int slot = 0; slot < SB_CLIENTS; ++slot)
        {
            if (broker.clients[slot].state == SB_KILLING && !alive(broker.clients[slot].pid))
            {
                struct sb_actions actions = {0};
                sb_gone(&broker, slot, now, &actions);
                apply(&actions);
            }
        }
        /* Flush events queued by actions this pass. */
        for (int i = 0; i < CONNECTIONS; ++i)
        {
            struct connection* c = &connections[i];
            finish_switch(c, now);
            if (connections[i].fd >= 0 && connections[i].queued)
            {
                service_output(&connections[i], now);
            }
        }
    }
}
