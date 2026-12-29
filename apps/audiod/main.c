#define _GNU_SOURCE
#include "../lib/poll_deadline.h"
#include "../lib/startup.h"
#include "output.h"
#include "store.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <string.h>

enum
{
    CLIENTS = AUDIO_STREAMS + 6
};

struct client
{
    int fd;
    struct source* source;
    struct audio_request request;
    struct audio_reply reply;
    unsigned char data[AUDIO_BYTES];
    size_t used, sent;
    unsigned serial;
    uint64_t deadline;
    int replying, closing, tail, watching;
};

struct server
{
    struct mixer mix;
    struct store store;
    struct output output;
    struct audio_grant grant;
    struct client clients[CLIENTS];
};

static uint64_t milliseconds(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
    {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int listen_audio(void)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    struct sockaddr_un addr = {.sun_family = AF_UNIX, .sun_path = AUDIO_SOCKET};
    unlink(AUDIO_SOCKET);
    mode_t mask = umask(0111);
    int result = bind(fd, (struct sockaddr*)&addr, sizeof addr);
    umask(mask);
    if (result || listen(fd, CLIENTS))
    {
        close(fd);
        return -1;
    }
    return fd;
}

static void disconnect(struct client* c)
{
    if (c->source)
    {
        mix_close(c->source);
    }
    close(c->fd);
    *c = (struct client){.fd = -1};
}

static void admit(struct server* s, int listener, uint64_t now)
{
    int fd = accept4(listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0)
    {
        return;
    }
    struct ucred peer;
    socklen_t size = sizeof peer;
    if (!getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) && size == sizeof peer && peer.uid == s->grant.uid)
    {
        for (unsigned i = 0; i < CLIENTS; i++)
        {
            if (s->clients[i].fd < 0)
            {
                s->clients[i] = (struct client){.fd = fd, .deadline = now + 2000};
                return;
            }
        }
    }
    close(fd);
}

static int header(const struct server* s, const struct client* c)
{
    const struct audio_request* r = &c->request;
    unsigned diff = 0;
    for (unsigned i = 0; i < sizeof r->token; i++)
    {
        diff |= r->token[i] ^ s->grant.token[i];
    }
    if (diff || r->version != AUDIO_VERSION || r->serial != c->serial + 1 || r->program[AUDIO_PROGRAM - 1])
    {
        return -1;
    }
    if (r->action == AUDIO_DATA)
    {
        return c->source && !c->tail && r->bytes && r->bytes <= AUDIO_BYTES && !(r->bytes % 4) ? 0 : -1;
    }
    if (r->bytes || (c->source != NULL) != (r->action == AUDIO_DRAIN))
    {
        return -1;
    }
    return 0;
}

static int blocked(const struct server* s, const struct client* c)
{
    if (c->replying || !c->source || c->used < sizeof c->request)
    {
        return 0;
    }
    if (c->request.action == AUDIO_DATA)
    {
        return c->source->count == MIX_QUEUE;
    }
    return c->source->count || (c->source->through && s->output.completed < c->source->through);
}

static void execute(struct server* s, struct client* c, uint64_t now)
{
    const struct audio_request* r = &c->request;
    int error = 0;
    switch (r->action)
    {
        case AUDIO_WATCH:
            /* Reserve at most one client slot for the panel. */
            for (unsigned i = 0; i < CLIENTS; i++)
            {
                if (s->clients[i].watching)
                {
                    error = EBUSY;
                }
            }
            c->watching = !error;
            break;
        case AUDIO_OPEN:
            c->source = mix_open(&s->mix, r->program);
            if (!c->source)
            {
                error = EBUSY;
            }
            break;
        case AUDIO_DATA:
            mix_push(c->source, c->data, r->bytes);
            c->tail = r->bytes < AUDIO_BYTES;
            break;
        case AUDIO_DRAIN:
            c->closing = 1;
            break;
        default:
            error = mix_action(&s->mix, r);
            if (!error && r->action >= AUDIO_VOLUME && r->action <= AUDIO_NOTICES)
            {
                s->store.dirty = 1;
                s->store.due = now + 500;
            }
            c->closing = 1;
            break;
    }
    c->reply = (struct audio_reply){.version = AUDIO_VERSION, .serial = ++c->serial, .error = (uint32_t)error};
    if (r->action != AUDIO_DATA)
    {
        mix_state(&s->mix, &c->reply.state);
    }
    c->reply.state.missed = s->output.missed;
    c->replying = 1;
    c->closing |= error != 0;
    c->sent = 0;
    c->deadline = now + 2000;
}

static int receive_request(struct server* s, struct client* c, uint64_t now)
{
    if (c->used < sizeof c->request)
    {
        ssize_t n = recv(c->fd, (unsigned char*)&c->request + c->used, sizeof c->request - c->used, 0);
        if (n <= 0)
        {
            return n < 0 && (errno == EAGAIN || errno == EINTR) ? 0 : -1;
        }
        if (!c->used && !c->source)
        {
            c->deadline = now + 2000;
        }
        c->used += (size_t)n;
        if (c->used < sizeof c->request)
        {
            return 0;
        }
        if (header(s, c))
        {
            return -1;
        }
    }
    if (blocked(s, c))
    {
        return 0;
    }
    size_t offset = c->used - sizeof c->request;
    if (offset < c->request.bytes)
    {
        ssize_t n = recv(c->fd, c->data + offset, c->request.bytes - offset, 0);
        if (n <= 0)
        {
            return n < 0 && (errno == EAGAIN || errno == EINTR) ? 0 : -1;
        }
        c->used += (size_t)n;
        if (c->used < sizeof c->request + c->request.bytes)
        {
            return 0;
        }
    }
    execute(s, c, now);
    return 0;
}

static int step_client(struct server* s, struct client* c, short events, uint64_t now)
{
    if ((events & (POLLHUP | POLLERR | POLLNVAL)) || (c->deadline && now >= c->deadline))
    {
        return -1;
    }
    if (c->watching && !c->replying)
    {
        return events ? -1 : 0;
    }
    if (!c->replying && ((events & POLLIN) || c->used >= sizeof c->request) && receive_request(s, c, now))
    {
        return -1;
    }
    if (c->replying)
    {
        ssize_t n = send(c->fd, (unsigned char*)&c->reply + c->sent, sizeof c->reply - c->sent, MSG_NOSIGNAL);
        if (n <= 0)
        {
            return n < 0 && (errno == EAGAIN || errno == EINTR) ? 0 : -1;
        }
        c->sent += (size_t)n;
        if (c->sent == sizeof c->reply)
        {
            if (c->closing)
            {
                return -1;
            }
            c->replying = 0;
            c->used = 0;
            c->deadline = 0;
        }
    }
    return 0;
}

/* Finish a partial snapshot before signalling a change. Compare after
 * processing the whole batch, including requests later in poll order. */
static void notify_panel(struct server* s)
{
    for (unsigned i = 0; i < CLIENTS; i++)
    {
        struct client* c = &s->clients[i];
        if (c->watching && !c->replying
            && (c->reply.state.master.volume != s->mix.prefs.master.volume
                || c->reply.state.master.muted != s->mix.prefs.master.muted))
        {
            disconnect(c);
        }
    }
}

static int timeout_ms(const struct server* s, uint64_t now)
{
    int timeout = -1;
    if (s->store.dirty || s->store.running)
    {
        timeout = poll_until(timeout, now, s->store.due);
    }
    for (unsigned i = 0; i < CLIENTS; i++)
    {
        const struct client* c = &s->clients[i];
        if (c->fd < 0)
        {
            continue;
        }
        if (c->deadline)
        {
            timeout = poll_until(timeout, now, c->deadline);
        }
        /* A complete drain request needs no more input from the socket. */
        if (!c->replying && c->used >= sizeof c->request && c->request.action == AUDIO_DRAIN)
        {
            timeout = poll_until(timeout, now, now + (blocked(s, c) ? 20 : 0));
        }
    }
    return timeout;
}

static void serve(struct server* s, int listener)
{
    for (unsigned i = 0; i < CLIENTS; i++)
    {
        s->clients[i].fd = -1;
    }
    store_open(&s->store, &s->mix, s->grant.uid);
    STARTUP_ONCE("audiod", "ready");
    for (;;)
    {
        struct pollfd fds[CLIENTS + 2] = {{listener, POLLIN, 0}, {s->output.fd, POLLIN, 0}};
        if (s->output.running || s->output.filling)
        {
            fds[1].events |= POLLOUT;
        }
        struct client* owners[CLIENTS];
        unsigned count = 0;
        for (unsigned i = 0; i < CLIENTS; i++)
        {
            struct client* c = &s->clients[i];
            if (c->fd < 0)
            {
                continue;
            }
            owners[count] = c;
            fds[2 + count++] = (struct pollfd){c->fd, c->replying ? POLLOUT : blocked(s, c) ? 0 : POLLIN, 0};
        }
        int result = poll(fds, count + 2, timeout_ms(s, milliseconds()));
        if (result < 0 && errno == EINTR)
        {
            continue;
        }
        if (result < 0 || (fds[1].revents & (POLLHUP | POLLNVAL)) || (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)))
        {
            break;
        }
        uint64_t now = milliseconds();
        for (unsigned i = 0; i < count; i++)
        {
            if (step_client(s, owners[i], fds[i + 2].revents, now))
            {
                disconnect(owners[i]);
            }
        }
        notify_panel(s);
        if ((fds[1].revents || s->output.running || mix_ready(&s->mix)) && output_step(&s->output, &s->mix))
        {
            break;
        }
        if (fds[0].revents & POLLIN)
        {
            admit(s, listener, now);
        }
        store_update(&s->store, &s->mix, now, 0);
    }
    for (unsigned i = 0; i < CLIENTS; i++)
    {
        if (s->clients[i].fd >= 0)
        {
            disconnect(&s->clients[i]);
        }
    }
}

static int granted(struct audio_grant* grant)
{
    int fd = open(AUDIO_GRANT, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return 0;
    }
    int ok = read(fd, grant, sizeof *grant) == sizeof *grant && grant->session && !grant->reserved;
    close(fd);
    return ok;
}

static int wait_grant(struct audio_grant* grant)
{
    int fd = open("/dev/audio0", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
    {
        /* The node is published at boot. Device loss is permanent. */
        poll(NULL, 0, errno == ENOENT || errno == ENXIO ? -1 : 250);
        return -1;
    }
    uint64_t session;
    int active = output_active(fd, &session);
    if (active > 0 && granted(grant) && grant->session == session)
    {
        return fd;
    }
    /* SESSION hangs up this open before sessiond publishes the grant. */
    struct pollfd wait = {fd, POLLIN, 0};
    poll(&wait, 1, active == 0 ? -1 : 100);
    close(fd);
    return -1;
}

int main(void)
{
    STARTUP("audiod", "start");
    static struct server server;
    if (geteuid() != AUDIO_UID)
    {
        return 1;
    }
    STARTUP_WAIT("audiod", "sessiond");
    for (;;)
    {
        int fd = wait_grant(&server.grant);
        if (fd < 0)
        {
            continue;
        }
        STARTUP_ONCE("audiod", "grant");
        if (!output_open(&server.output, fd, server.grant.session))
        {
            int listener = listen_audio();
            if (listener >= 0)
            {
                serve(&server, listener);
                close(listener);
                unlink(AUDIO_SOCKET);
                close(fd);
                store_update(&server.store, &server.mix, 0, 1);
                continue;
            }
        }
        close(fd);
        poll(NULL, 0, 250);
    }
}
