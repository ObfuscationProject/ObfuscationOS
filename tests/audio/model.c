/* The real protocol loop, with a device that consumes one period per tick. */
#include <fcntl.h>
#include <sys/socket.h>

#include <assert.h>
static int incoming;

static int accept_model(int listener, struct sockaddr* address, socklen_t* length, int flags)
{
    (void)address;
    (void)length;
    assert(flags == (SOCK_NONBLOCK | SOCK_CLOEXEC));
    char byte;
    if (listener >= 0)
    {
        assert(read(listener, &byte, 1) == 1);
    }
    assert(!fcntl(incoming, F_SETFL, O_NONBLOCK));
    return incoming;
}

#define accept4 accept_model
#define main service_main
#include "../../apps/audiod/main.c"
#undef main
#include <sys/ioctl.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned state, queued;
static uint64_t completed, submitted, missed, next;
static int stall, fail;
static FILE* capture;

static int device_ioctl(int fd, unsigned op, void* record)
{
    (void)fd;
    struct ok_audio_lease* lease = record;
    switch (op)
    {
        case OK_AUDIO_IOC_ACQUIRE:
            if (lease->session != 17)
            {
                return -1;
            }
            lease->generation = 2;
            state = OK_AUDIO_ACQUIRED;
            break;
        case OK_AUDIO_IOC_CONFIGURE:
        {
            struct ok_audio_config* config = record;
            assert(
                state == OK_AUDIO_ACQUIRED && config->generation == 2 && config->rate == 48000
                && config->period_frames == 960
            );
            state = OK_AUDIO_CONFIGURED;
            break;
        }
        case OK_AUDIO_IOC_PREPARE:
            assert(state == OK_AUDIO_CONFIGURED || state == OK_AUDIO_XRUN);
            state = OK_AUDIO_PREPARED;
            break;
        case OK_AUDIO_IOC_START:
            assert(state == OK_AUDIO_PREPARED && queued == 5);
            state = OK_AUDIO_RUNNING;
            next = milliseconds() + 20;
            break;
        case OK_AUDIO_IOC_DRAIN:
            assert(state == OK_AUDIO_RUNNING);
            state = OK_AUDIO_DRAINING;
            break;
        case OK_AUDIO_IOC_GET_STATUS:
        {
            struct ok_audio_status* st = record;
            assert(st->session == 17 && st->generation == 2);
            if (capture && queued && state != OK_AUDIO_PREPARED && milliseconds() >= next)
            {
                next = milliseconds() + 20;
                --queued;
                completed += AUDIO_FRAMES;
                if (!queued)
                {
                    state = state == OK_AUDIO_DRAINING ? OK_AUDIO_CONFIGURED : OK_AUDIO_XRUN;
                }
            }
            st->state = state;
            st->queued_periods = queued;
            st->completed_frames = completed;
            st->submitted_frames = submitted;
            st->missed_refills = missed;
            if (state == OK_AUDIO_XRUN)
            {
                st->error = EPIPE;
            }
            break;
        }
        default:
            abort();
    }
    return 0;
}

static unsigned char last[AUDIO_BYTES];

static ssize_t submit(int fd, const void* p, size_t bytes)
{
    (void)fd;
    assert(bytes == AUDIO_BYTES && queued < 5);
    assert(state == OK_AUDIO_PREPARED || state == OK_AUDIO_RUNNING);
    if (stall)
    {
        --stall;
        errno = EAGAIN;
        return -1;
    }
    if (fail)
    {
        fail = 0;
        state = OK_AUDIO_XRUN;
        ++missed;
        queued = 0;
        completed = submitted;
        errno = EPIPE;
        return -1;
    }
    memcpy(last, p, bytes);
    ++queued;
    submitted += AUDIO_FRAMES;
    if (capture)
    {
        assert(fwrite(p, 1, bytes, capture) == bytes);
        fflush(capture);
    }
    return bytes;
}

#define ioctl device_ioctl
#define write submit
#include "../../apps/audiod/output.c"
#undef ioctl
#undef write

static void period(struct source* s, int l, int r)
{
    unsigned char p[AUDIO_BYTES];
    for (unsigned f = 0; f < AUDIO_FRAMES; f++)
    {
        audio_encode(p + 4 * f, l);
        audio_encode(p + 4 * f + 2, r);
    }
    mix_push(s, p, sizeof p);
}

static void samples(int l, int r)
{
    for (unsigned f = 0; f < AUDIO_FRAMES; f++)
    {
        assert(audio_sample(last + 4 * f) == l);
        assert(audio_sample(last + 4 * f + 2) == r);
    }
}

static void action(struct mixer* m, int op, int value, const char* name)
{
    struct audio_request r = {.action = op, .value = value};
    strcpy(r.program, name);
    assert(!mix_action(m, &r));
}

static void mixing(void)
{
    static struct mixer m;
    mix_init(&m, NULL);
    struct source *a = mix_open(&m, "a"), *b = mix_open(&m, "b");
    assert(a && b && !mix_open(&m, "/bad"));
    for (int i = 2; i < 8; i++)
    {
        assert(mix_open(&m, "b"));
    }
    assert(!mix_open(&m, "overflow"));
    for (int i = 0; i < 64; i++)
    {
        char name[32];
        snprintf(name, sizeof name, "p%d", i);
        mix_close(m.sources + 7);
        assert(mix_open(&m, name));
        assert(!strcmp(a->level->name, "a") && !strcmp(b->level->name, "b"));
    }
    mix_close(m.sources + 7);
    assert(mix_open(&m, "b"));
    struct audio_state snapshot;
    mix_state(&m, &snapshot);
    assert(snapshot.count == 2);
    for (int i = 0; i < 8; i++)
    {
        period(&m.sources[i], 32767, -32768);
    }
    mix_render(&m, last);
    samples(32767, -32768);
    action(&m, AUDIO_VOLUME, 25, "");
    mix_commit(&m, 1);
    for (int i = 0; i < 8; i++)
    {
        period(&m.sources[i], 32000, -32000);
    }
    mix_render(&m, last);
    samples(16000, -16000);
    mix_commit(&m, 2);
    action(&m, AUDIO_VOLUME, 100, "");
    action(&m, AUDIO_VOLUME, 50, "a");
    mix_commit(&m, 3);
    period(a, -8000, 24000);
    period(b, 1000, -2000);
    mix_render(&m, last);
    samples(-1000, 4000);
    mix_commit(&m, 4);
    action(&m, AUDIO_MUTE, 1, "a");
    period(a, 24000, -24000);
    mix_render(&m, last);
    assert(audio_sample(last) == 5976 && audio_sample(last + 4 * 239) == 0);
    mix_commit(&m, 5);
    assert(a->level->volume == 50 && a->level->muted);
    action(&m, AUDIO_MUTE, 0, "a");
    action(&m, AUDIO_MUTE, 1, "");
    mix_commit(&m, 6);
    period(a, 24000, -24000);
    mix_render(&m, last);
    samples(0, 0);
    mix_commit(&m, 7);
    action(&m, AUDIO_MUTE, -1, "");
    mix_commit(&m, 8);
    for (int i = 0; i < 60; i++)
    {
        period(b, i, -i);
        if (i % 7 == 0)
        {
            period(a, 4000, -4000);
        }
        mix_render(&m, last);
        int expected = i + (i % 7 == 0 ? 1000 : 0);
        samples(expected, -expected);
        mix_commit(&m, 9 + i);
    }
    period(a, 32000, 32000);
    mix_close(a);
    assert(!mix_ready(&m));
    mix_render(&m, last);
    samples(0, 0);
    action(&m, AUDIO_NOTICES, 0, "");
    action(&m, AUDIO_NOTICE, 0, "");
    assert(!mix_ready(&m));
    action(&m, AUDIO_TEST, 0, "");
    mix_render(&m, last);
    assert(audio_sample(last + 480) != 0);
    for (int i = 0; i < 4; i++)
    {
        mix_commit(&m, 100 + i);
    }
    assert(!mix_ready(&m));
    action(&m, AUDIO_NOTICES, 1, "");
    action(&m, AUDIO_NOTICE, 0, "");
    assert(mix_ready(&m));
}

static void device(void)
{
    static struct mixer m;
    mix_init(&m, NULL);
    struct output out;
    assert(output_open(&out, 5, 16));
    assert(!output_open(&out, 5, 17));
    struct source* a = mix_open(&m, "a");
    for (int i = 1; i <= 4; i++)
    {
        period(a, i, -i);
    }
    stall = 1;
    assert(!output_step(&out, &m) && a->count == 4 && !queued);
    assert(!output_step(&out, &m) && a->count == 3 && queued == 5);
    samples(1, -1);
    queued = 3;
    completed = 1920;
    stall = 1;
    assert(!output_step(&out, &m) && queued == 3 && a->count == 3);
    fail = 1;
    assert(!output_step(&out, &m) && !queued && a->count == 3);
    assert(!output_step(&out, &m) && queued == 5 && a->count == 2 && out.missed == 1);
    samples(2, -2);
    queued = 3;
    assert(!output_step(&out, &m) && !a->count && queued == 5);
    samples(4, -4);
    queued = 3;
    stall = 1;
    assert(!output_step(&out, &m) && out.filling);
    mix_close(a);
    assert(!output_step(&out, &m) && state == OK_AUDIO_DRAINING && !out.filling);
    state = OK_AUDIO_XRUN;
    queued = 0;
    completed = submitted;
    assert(!output_step(&out, &m) && state == OK_AUDIO_PREPARED);
    action(&m, AUDIO_MUTE, 1, "");
    period(mix_open(&m, "b"), 16000, -16000);
    assert(!output_step(&out, &m) && state == OK_AUDIO_RUNNING);
    samples(0, 0);
}

static void persistence(void)
{
    struct store store;
    static struct mixer m;
    store_open(&store, &m, 1001);
    action(&m, AUDIO_VOLUME, 35, "player");
    action(&m, AUDIO_MUTE, 1, "");
    action(&m, AUDIO_NOTICES, 0, "");
    store.dirty = 1;
    store_update(&store, &m, 0, 0);
    action(&m, AUDIO_VOLUME, 40, "player");
    store.dirty = 1;
    store_update(&store, &m, 1, 1);
    store_open(&store, &m, 1002);
    assert(!m.prefs.master.muted && m.prefs.notices && mix_open(&m, "player")->level->volume == 100);
    store_open(&store, &m, 1001);
    assert(m.prefs.master.muted && !m.prefs.notices && mix_open(&m, "player")->level->volume == 40);
    struct preferences p = m.prefs;
    p.programs[0].volume = 101;
    mix_init(&m, &p);
    assert(!m.prefs.master.muted && m.prefs.notices);
}

static void backpressure(void)
{
    static struct server s;
    mix_init(&s.mix, NULL);
    struct client* c = s.clients;
    c->source = mix_open(&s.mix, "first");
    struct source* other = mix_open(&s.mix, "second");
    c->used = sizeof c->request;
    c->request.action = AUDIO_DATA;
    for (int i = 0; i < MIX_QUEUE; i++)
    {
        assert(!blocked(&s, c));
        period(c->source, i, -i);
    }
    assert(blocked(&s, c));
    mix_commit(&s.mix, AUDIO_FRAMES);
    assert(!blocked(&s, c));
    c->request.action = AUDIO_DRAIN;
    for (int i = 2; i <= MIX_QUEUE; i++)
    {
        assert(blocked(&s, c));
        mix_commit(&s.mix, i * AUDIO_FRAMES);
    }
    period(other, 100, -100);
    period(other, 200, -200);
    mix_commit(&s.mix, (MIX_QUEUE + 1) * AUDIO_FRAMES);
    s.output.completed = (MIX_QUEUE - 1) * AUDIO_FRAMES;
    assert(blocked(&s, c));
    s.output.completed += AUDIO_FRAMES;
    assert(!blocked(&s, c) && other->count == 1);
}

static void protocol(void)
{
    static struct server s;
    for (int i = 0; i < CLIENTS; i++)
    {
        s.clients[i].fd = -1;
    }
    mix_init(&s.mix, NULL);

    for (int i = 0; i < 4; i++)
    {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
        int fd = pair[0];
        incoming = pair[1];
        s.grant.uid = geteuid() + (i == 0);
        admit(&s, -1, 1);
        struct client* c = s.clients;
        if (!i)
        {
            assert(c->fd == -1);
            close(fd);
            continue;
        }
        assert(c->fd >= 0);
        struct audio_request r = {.version = AUDIO_VERSION, .action = AUDIO_OPEN, .serial = 1, .program = "player"};
        if (i == 1)
        {
            r.token[3] = 42;
        }
        if (i == 2)
        {
            r.bytes = UINT32_MAX;
        }
        assert(write(fd, &r, 5) == 5 && !step_client(&s, c, POLLIN, 2) && !c->source);
        assert(write(fd, (char*)&r + 5, sizeof r - 5) == sizeof r - 5);
        int result = step_client(&s, c, POLLIN, 3);
        if (i == 3)
        {
            assert(!result && c->source);
            while (c->replying)
            {
                assert(!step_client(&s, c, POLLOUT, 3));
            }
            r.action = AUDIO_DATA;
            r.bytes = 4;
            r.serial = 2;
            assert(write(fd, &r, sizeof r) == sizeof r && write(fd, "ab", 2) == 2);
            assert(!step_client(&s, c, POLLIN, 4) && !mix_ready(&s.mix));
            assert(write(fd, "cd", 2) == 2 && !step_client(&s, c, POLLIN, 30005) && mix_ready(&s.mix));
            while (c->replying)
            {
                assert(!step_client(&s, c, POLLOUT, 5));
            }
            assert(write(fd, &r, sizeof r) == sizeof r && step_client(&s, c, POLLIN, 6) < 0);
            assert(step_client(&s, c, POLLHUP, 7) < 0);
        }
        else
        {
            assert(result < 0 && !c->source);
        }
        disconnect(c);
        assert(!mix_ready(&s.mix));
        close(fd);
    }
}

int main(int argc, char** argv)
{
    (void)argv;
    if (argc == 1)
    {
        mixing();
        device();
        persistence();
        backpressure();
        protocol();
        return 0;
    }
    static struct server s;
    s.grant.uid = geteuid();
    memcpy(s.grant.token, "example grant v1", 16);
    int device_pipe[2];
    assert(!pipe(device_pipe));
    assert(!output_open(&s.output, device_pipe[0], 17));
    capture = fopen("capture", "wb");
    assert(capture);
    incoming = atoi(argv[1]);
    int listener[2];
    assert(!pipe(listener));
    assert(write(listener[1], "c", 1) == 1);
    serve(&s, listener[0]);
    return 1;
}
