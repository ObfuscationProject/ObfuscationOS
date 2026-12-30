/* The real protocol loop, with a device that consumes one period per tick. */
#include <ok/uapi/audio.h>
#include "../idle_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>

#include <assert.h>
#include <string.h>
static int incoming;
static int open_error, active, waited, watched, idle_pass;
static unsigned state, queued;
static uint64_t next;
static uint64_t milliseconds(void);

static int model_open(const char* path, int flags)
{
    if (strcmp(path, "/dev/audio0"))
    {
        return open(path, flags);
    }
    assert(flags == (O_WRONLY | O_NONBLOCK | O_CLOEXEC));
    if (open_error)
    {
        errno = open_error;
        return -1;
    }
    return open("/dev/null", flags);
}

static int model_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    if (count < 2)
    {
        waited = timeout;
        watched = count;
        return 0;
    }
    if (idle_pass)
    {
        if (idle_pass++ == 1)
        {
            assert(count == 2 && timeout == -1 && fds[1].events == POLLIN);
            idle_quiet(timeout);
            fds[0].revents = POLLIN;
        }
        else
        {
            assert(count == 3 && timeout > 0 && timeout <= 2000);
            fds[1].revents = POLLHUP;
        }
        return 1;
    }
    if (queued && (state == OK_AUDIO_RUNNING || state == OK_AUDIO_DRAINING))
    {
        uint64_t now = milliseconds();
        int tick = next > now ? (int)(next - now) : 0;
        if (timeout < 0 || tick <= timeout)
        {
            int result = poll(fds, count, tick);
            if (!result)
            {
                fds[1].revents = POLLIN;
                return 1;
            }
            return result;
        }
    }
    return poll(fds, count, timeout);
}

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
#define poll model_poll
#define open model_open
#define main service_main
#include "../../apps/audiod/main.c"
#undef main
#undef open
#undef poll
#include <sys/ioctl.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static uint64_t completed, submitted, missed, discarded;
static unsigned position_flags;
static int stall, fail;
static FILE* capture;

static int device_ioctl(int fd, unsigned op, void* record)
{
    (void)fd;
    struct ok_audio_lease* lease = record;
    switch (op)
    {
        case OK_AUDIO_IOC_GET_INFO:
        {
            struct ok_audio_info* info = record;
            assert(info->size == sizeof *info && info->version == OK_AUDIO_UAPI_VERSION);
            info->session = 17;
            info->active = active;
            break;
        }
        case OK_AUDIO_IOC_ACQUIRE:
            if (lease->session != 17)
            {
                return -1;
            }
            lease->generation = 2;
            submitted = completed = discarded = missed = queued = position_flags = 0;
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
            if (position_flags & OK_AUDIO_POSITION_UNCERTAIN)
            {
                submitted = completed = discarded = position_flags = 0;
            }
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
            assert(!idle_pass);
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
            st->discarded_frames = discarded;
            st->flags = position_flags;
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

static void recovery(void)
{
    static struct server s;
    struct output* o = &s.output;
    struct mixer* m = &s.mix;
    assert(!output_open(o, 5, 17));
    mix_init(m, NULL);
    struct client* c = s.clients;
    c->source = mix_open(m, "first");
    c->used = sizeof c->request;
    c->request.action = AUDIO_DRAIN;
    struct source* other = mix_open(m, "second");
    period(c->source, 1, 2);
    assert(!output_step(o, m) && blocked(&s, c));
    state = OK_AUDIO_XRUN;
    queued = 0;
    discarded = AUDIO_FRAMES;
    completed = submitted - discarded;
    assert(!output_step(o, m) && state == OK_AUDIO_PREPARED);
    assert(o->completed == 4 * AUDIO_FRAMES && !blocked(&s, c));
    period(c->source, 3, 4);
    period(other, 5, 6);
    assert(!output_step(o, m) && state == OK_AUDIO_RUNNING);
    samples(8, 10);
    assert(c->source->through == submitted - discarded);
    queued = 1;
    completed = submitted - discarded - AUDIO_FRAMES;
    assert(!output_step(o, m) && blocked(&s, c));
    --queued;
    completed += AUDIO_FRAMES;
    assert(!output_step(o, m) && !blocked(&s, c));

    period(c->source, 7, 8);
    period(other, 9, 10);
    queued = 3;
    completed = submitted - discarded - queued * AUDIO_FRAMES;
    assert(!output_step(o, m) && blocked(&s, c));
    state = OK_AUDIO_XRUN;
    queued = 0;
    position_flags = OK_AUDIO_POSITION_UNCERTAIN;
    assert(!output_step(o, m) && state == OK_AUDIO_PREPARED);
    assert(!o->submitted && !o->completed && !c->source->through && !other->through && !blocked(&s, c));
    period(other, 11, 12);
    assert(!output_step(o, m) && other->through == 5 * AUDIO_FRAMES);
    samples(11, 12);
    position_flags = OK_AUDIO_POSITION_UNCERTAIN;
    assert(output_step(o, m) < 0);
}

static void idle(void)
{
    struct audio_grant g = {.session = 16};
    open_error = ENOENT;
    assert(wait_grant(&g) < 0 && waited == -1 && !watched);
    open_error = ENXIO;
    waited = 0;
    assert(wait_grant(&g) < 0 && waited == -1 && !watched);
    open_error = 0;
    assert(wait_grant(&g) < 0 && watched && waited == -1);
    active = 1;
    assert(wait_grant(&g) < 0 && watched && waited > 0 && waited < 500);
    FILE* f = fopen(AUDIO_GRANT, "wb");
    assert(f && fwrite(&g, sizeof g, 1, f) == 1 && !fclose(f));
    assert(wait_grant(&g) < 0);
    g.session = 17;
    f = fopen(AUDIO_GRANT, "wb");
    assert(f && fwrite(&g, sizeof g, 1, f) == 1 && !fclose(f));
    int fd = wait_grant(&g);
    assert(fd >= 0 && !close(fd) && !unlink(AUDIO_GRANT));

    static struct server s;
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    incoming = pair[1];
    s.grant.uid = geteuid();
    idle_pass = 1;
    serve(&s, -1);
    assert(idle_pass == 3);
    idle_pass = 0;
    close(pair[0]);
    s.clients[0].fd = s.clients[1].fd = 1;
    assert(timeout_ms(&s, 100) == -1);
    s.clients[0].deadline = 2000;
    s.clients[1].deadline = 1000;
    assert(timeout_ms(&s, 100) == 900);
    s.store.dirty = 1;
    s.store.due = 500;
    assert(timeout_ms(&s, 100) == 400 && !timeout_ms(&s, 501));
    s.store.dirty = 0;
    s.store.running = 1;
    assert(timeout_ms(&s, 100) == 400);
    s.store.running = 0;
    s.clients[0].deadline = s.clients[1].deadline = 0;
    struct output* o = &s.output;
    assert(!output_open(o, 5, 17));
    mix_init(&s.mix, NULL);
    struct client* c = s.clients;
    c->source = mix_open(&s.mix, "paused");
    period(c->source, 1, 2);
    assert(!output_step(o, &s.mix) && timeout_ms(&s, 100) == -1);
    c->used = sizeof c->request;
    c->request.action = AUDIO_DRAIN;
    assert(timeout_ms(&s, 100) == 20);
    for (int i = 0; i < 100 && state == OK_AUDIO_RUNNING; i++)
    {
        queued -= 2;
        completed += 2 * AUDIO_FRAMES;
        assert(!output_step(o, &s.mix));
        if (i < 50)
        {
            assert(state == OK_AUDIO_RUNNING);
        }
    }
    assert(state == OK_AUDIO_DRAINING && !timeout_ms(&s, 100));
    c->used = 0;
    completed = submitted;
    queued = 0;
    state = OK_AUDIO_CONFIGURED;
    assert(!output_step(o, &s.mix) && timeout_ms(&s, 100) == -1);
    period(c->source, 3, 4);
    assert(!output_step(o, &s.mix) && state == OK_AUDIO_RUNNING);
    samples(3, 4);
}

static void persistence(void)
{
    struct store store = {0};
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
    assert(!mkdir("1001.v1.new", 0700));
    action(&m, AUDIO_VOLUME, 17, "");
    action(&m, AUDIO_VOLUME, 21, "player");
    action(&m, AUDIO_TEST, 0, "");
    store.dirty = 1;
    store_update(&store, &m, 0, 1);
    assert(store.failed);
    store_open(&store, &m, 1001);
    assert(store.dirty && m.prefs.master.muted && m.prefs.master.volume == 17 && !m.prefs.notices);
    assert(!mix_ready(&m) && !m.sources[0].level && mix_open(&m, "player")->level->volume == 21);
    store_update(&store, &m, 0, 1);
    store_open(&store, &m, 1002);
    assert(!store.dirty && !m.prefs.master.muted && m.prefs.master.volume == 100);
    assert(!rmdir("1001.v1.new"));
    store_open(&store, &m, 1001);
    assert(m.prefs.master.volume == 100 && m.prefs.master.muted);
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

static void panel_watch(void)
{
    static struct server s;
    for (int i = 0; i < CLIENTS; ++i)
    {
        s.clients[i].fd = -1;
    }
    mix_init(&s.mix, NULL);
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    struct client* panel = s.clients;
    panel->fd = pair[0];
    struct audio_request request = {.version = AUDIO_VERSION, .action = AUDIO_WATCH, .serial = 1};
    assert(write(pair[1], &request, sizeof request) == sizeof request);
    assert(!step_client(&s, panel, POLLIN, 1) && panel->watching);
    while (panel->replying)
    {
        assert(!step_client(&s, panel, POLLOUT, 2));
    }
    struct audio_reply snapshot;
    assert(read(pair[1], &snapshot, sizeof snapshot) == sizeof snapshot && !snapshot.error);
    assert(snapshot.state.master.volume == s.mix.prefs.master.volume);
    idle_quiet(timeout_ms(&s, 2));
    action(&s.mix, AUDIO_VOLUME, 40, "player");
    notify_panel(&s);
    assert(panel->fd >= 0);
    action(&s.mix, AUDIO_MUTE, -1, "");
    notify_panel(&s);
    assert(panel->fd < 0 && !read(pair[1], &snapshot, sizeof snapshot));
    close(pair[1]);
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
        recovery();
        idle();
        persistence();
        backpressure();
        panel_watch();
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
