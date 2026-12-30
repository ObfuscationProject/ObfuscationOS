#define _GNU_SOURCE
#include "protocol.h"

#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

struct connection
{
    int fd;
    struct audio_request request;
};

struct audio_stream
{
    struct connection link;
    unsigned rate, channels, phase, used;
    int have, failed;
    int16_t last[2];
    unsigned char data[AUDIO_BYTES];
};

static int error(int code)
{
    errno = code;
    return -1;
}

static int connect_mixer(struct connection* c, const char* name)
{
    const char* number = getenv(AUDIO_CHANNEL);
    if (!number || !*number)
    {
        return error(EACCES);
    }
    char* end;
    long fd = strtol(number, &end, 10);
    if (*end || fd < 3 || fd > INT_MAX || pread((int)fd, c->request.token, 16, 0) != 16)
    {
        return error(EACCES);
    }
    if (name)
    {
        if (!*name || strlen(name) >= AUDIO_PROGRAM)
        {
            return error(EINVAL);
        }
        strcpy(c->request.program, name);
    }
    const struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = AUDIO_SOCKET};
    int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (sock < 0)
    {
        return -1;
    }
    struct ucred peer;
    socklen_t length = sizeof peer;
    if (connect(sock, (const struct sockaddr*)&address, sizeof address)
        || getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof peer || peer.uid != AUDIO_UID)
    {
        close(sock);
        return error(ENODEV);
    }
    c->fd = sock;
    c->request.version = AUDIO_VERSION;
    return 0;
}

static int64_t milliseconds(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
    {
        return -1;
    }
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int transfer(int fd, void* buffer, size_t size, int sending, int64_t deadline)
{
    unsigned char* p = buffer;
    while (size)
    {
        ssize_t n = sending ? send(fd, p, size, MSG_NOSIGNAL) : recv(fd, p, size, 0);
        if (n > 0)
        {
            p += n;
            size -= (size_t)n;
            continue;
        }
        if (!n)
        {
            return error(EPIPE);
        }
        if (errno != EAGAIN && errno != EINTR)
        {
            return -1;
        }
        int64_t now = milliseconds();
        if (now < 0 || now >= deadline)
        {
            return error(ETIMEDOUT);
        }
        struct pollfd wait = {fd, sending ? POLLOUT : POLLIN, 0};
        int r = poll(&wait, 1, (int)(deadline - now));
        if (!r)
        {
            return error(ETIMEDOUT);
        }
        if (r < 0 && errno != EINTR)
        {
            return -1;
        }
    }
    return 0;
}

static int exchange(
    struct connection* c,
    unsigned action,
    int value,
    unsigned char* data,
    unsigned bytes,
    struct audio_state* state
)
{
    struct audio_reply reply;
    c->request.action = action;
    c->request.value = value;
    c->request.bytes = bytes;
    ++c->request.serial;
    int64_t deadline = milliseconds() + (action >= AUDIO_OPEN ? 5000 : 100);
    if (transfer(c->fd, &c->request, sizeof c->request, 1, deadline) || transfer(c->fd, data, bytes, 1, deadline)
        || transfer(c->fd, &reply, sizeof reply, 0, deadline))
    {
        return -1;
    }
    if (reply.version != AUDIO_VERSION || reply.serial != c->request.serial || reply.state.count > AUDIO_STREAMS)
    {
        return error(EPROTO);
    }
    if (reply.error)
    {
        return error((int)reply.error);
    }
    if (state)
    {
        *state = reply.state;
    }
    return 0;
}

int audio_watch(struct audio_state* state)
{
    struct connection c = {0};
    if (connect_mixer(&c, NULL))
    {
        return -1;
    }
    if (exchange(&c, AUDIO_WATCH, 0, NULL, 0, state))
    {
        close(c.fd);
        return -1;
    }
    return c.fd;
}

int audio_control(enum audio_action action, const char* program, int value, struct audio_state* state)
{
    struct connection c = {0};
    if (connect_mixer(&c, program))
    {
        return -1;
    }
    int r = exchange(&c, action, value, NULL, 0, state);
    int saved = errno;
    close(c.fd);
    errno = saved;
    return r;
}

int audio_key(unsigned code, int pressed)
{
    if (code < 113 || code > 115 || !getenv(AUDIO_CHANNEL))
    {
        return 0;
    }
    if (pressed == 1)
    {
        audio_control(code == 113 ? AUDIO_MUTE : AUDIO_STEP, NULL, code == 113 ? -1 : code == 114 ? -5 : 5, NULL);
    }
    return 1;
}

struct audio_stream* audio_open(const char* program, unsigned rate, unsigned channels)
{
    if (!program || rate < 8000 || rate > 192000 || (channels != 1 && channels != 2))
    {
        errno = EINVAL;
        return NULL;
    }
    struct audio_stream* s = calloc(1, sizeof *s);
    if (!s)
    {
        return NULL;
    }
    s->link.fd = -1;
    if (connect_mixer(&s->link, program) || exchange(&s->link, AUDIO_OPEN, 0, NULL, 0, NULL))
    {
        audio_drop(s);
        return NULL;
    }
    s->rate = rate;
    s->channels = channels;
    return s;
}

static int flush(struct audio_stream* s)
{
    if (s->used && exchange(&s->link, AUDIO_DATA, 0, s->data, s->used, NULL))
    {
        s->failed = errno;
        return -1;
    }
    s->used = 0;
    return 0;
}

/* Phase is an exact numerator over 48000, including across write boundaries. */
static int interval(struct audio_stream* s, const int16_t next[2])
{
    while (s->phase < 48000)
    {
        for (unsigned i = 0; i < 2; i++)
        {
            int v = (s->last[i] * (48000 - (int)s->phase) + next[i] * (int)s->phase) / 48000;
            audio_encode(s->data + s->used, v);
            s->used += 2;
        }
        if (s->used == AUDIO_BYTES && flush(s))
        {
            return -1;
        }
        s->phase += s->rate;
    }
    s->phase -= 48000;
    return 0;
}

int audio_write(struct audio_stream* s, const int16_t* pcm, size_t frames)
{
    if (!s || (!pcm && frames) || frames > SIZE_MAX / sizeof(*pcm) / s->channels)
    {
        return error(EINVAL);
    }
    if (s->failed)
    {
        return error(s->failed);
    }
    while (frames--)
    {
        int16_t next[] = {pcm[0], pcm[s->channels - 1]};
        if (s->rate == 48000)
        {
            /* No lookahead for an exact period at device rate. */
            audio_encode(s->data + s->used, next[0]);
            audio_encode(s->data + s->used + 2, next[1]);
            s->used += 4;
            if (s->used == AUDIO_BYTES && flush(s))
            {
                return -1;
            }
        }
        else
        {
            if (s->have && interval(s, next))
            {
                return -1;
            }
            memcpy(s->last, next, sizeof next);
            s->have = 1;
        }
        pcm += s->channels;
    }
    return 0;
}

void audio_drop(struct audio_stream* s)
{
    int saved = errno;
    if (s && s->link.fd >= 0)
    {
        close(s->link.fd);
    }
    free(s);
    errno = saved;
}

int audio_drain(struct audio_stream* s)
{
    if (!s)
    {
        return error(EINVAL);
    }
    int r = s->failed ? error(s->failed) : 0;
    if (!r && s->have)
    {
        r = interval(s, s->last);
    }
    if (!r)
    {
        r = flush(s);
    }
    if (!r)
    {
        r = exchange(&s->link, AUDIO_DRAIN, 0, NULL, 0, NULL);
    }
    audio_drop(s);
    return r;
}
