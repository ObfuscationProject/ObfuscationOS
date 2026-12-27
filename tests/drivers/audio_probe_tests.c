/* Run the native acceptance client against a nonblocking node model. */
#define _POSIX_C_SOURCE 200809L
#include <poll.h>
static int model_poll(struct pollfd*, nfds_t, int);
#define open model_open
#define close model_close
#define write model_write
#define poll model_poll
#define clock_gettime model_time
#define main probe_main
#include "../../apps/audio-probe/main.c"
#undef main
#include <assert.h>

enum failure
{
    healthy,
    missing,
    incompatible,
    busy,
    refused,
    short_write,
    stalled,
    frozen,
    backwards,
    disconnected,
    xrun,
    uncertain,
    incomplete
};
static enum failure fault;
static unsigned state, active, queued, submitted, completed, prepared, released, opens, waits, retried;
static FILE* capture;

int model_open(const char* path, int flags, ...)
{
    assert(!strcmp(path, "/dev/audio0"));
    if (fault == missing)
    {
        errno = ENOENT;
        return -1;
    }
    if (flags == O_RDONLY)
    {
        assert(!opens);
        ++opens;
        return 11;
    }
    assert(flags == (O_WRONLY | O_NONBLOCK) && active);
    ++opens;
    return 12;
}

int model_close(int fd)
{
    assert(opens && (fd == 11 || fd == 12));
    --opens;
    return 0;
}

long ok_syscall_ret(long result)
{
    return result;
}

long ok_syscall3(long number, long fd, long request, long address)
{
    assert(number == OK_SYS_IOCTL && address);
    void* record = (void*)address;
    if (request == OK_AUDIO_IOC_GET_INFO)
    {
        struct ok_audio_info* info = record;
        assert(fd == 11 && info->size == 104 && info->version == 1);
        *info = (struct ok_audio_info){
            104,
            1,
            8,
            fault == busy,
            1,
            fault == incompatible ? 44100 : 48000,
            2,
            960,
            6,
            5,
            3,
            "virtio-snd0",
            {0}
        };
        return 0;
    }
    if (request == OK_AUDIO_IOC_SESSION)
    {
        const struct ok_audio_session* session = record;
        assert(fd == 11 && session->size == 24 && session->version == 1 && !session->reserved);
        assert(session->active == !active && session->generation == 9 + active);
        active = session->active;
        return 0;
    }
    assert(active && fd == 12);
    if (request == OK_AUDIO_IOC_CONFIGURE)
    {
        const struct ok_audio_config* config = record;
        assert(config->size == 48 && config->version == 1 && config->session == 9 && config->generation == 19);
        assert(config->format == 1 && config->channels == 2 && config->rate == 48000);
        assert(config->period_frames == 960 && config->periods == 6 && !config->reserved && state == OK_AUDIO_ACQUIRED);
        state = OK_AUDIO_CONFIGURED;
        return 0;
    }
    if (request == OK_AUDIO_IOC_GET_STATUS)
    {
        struct ok_audio_status* status = record;
        assert(status->size == 104 && status->version == 1 && status->session == 9 && status->generation == 19);
        status->queued_periods = queued;
        status->submitted_frames = submitted * 960;
        status->completed_frames = completed * 960;
        status->state = state;
        if (fault == xrun && completed)
        {
            status->missed_refills = 1;
        }
        if (fault == uncertain && state == OK_AUDIO_CONFIGURED)
        {
            status->flags = OK_AUDIO_POSITION_UNCERTAIN;
        }
        if (fault == incomplete && state == OK_AUDIO_CONFIGURED)
        {
            --status->completed_frames;
        }
        return 0;
    }
    struct ok_audio_lease* lease = record;
    assert(lease->size == 32 && lease->version == 1 && lease->session == 9);
    if (request == OK_AUDIO_IOC_ACQUIRE)
    {
        assert(!lease->generation && !state);
        if (fault == refused)
        {
            return -1;
        }
        state = OK_AUDIO_ACQUIRED;
        lease->generation = 19;
        return 0;
    }
    assert(lease->generation == 19);
    switch (request)
    {
        case OK_AUDIO_IOC_PREPARE:
            assert(state == OK_AUDIO_CONFIGURED);
            state = OK_AUDIO_PREPARED;
            ++prepared;
            break;
        case OK_AUDIO_IOC_DROP:
            assert(state == OK_AUDIO_PREPARED);
            state = OK_AUDIO_CONFIGURED;
            break;
        case OK_AUDIO_IOC_START:
            assert(state == OK_AUDIO_PREPARED && queued == 5);
            state = OK_AUDIO_RUNNING;
            break;
        case OK_AUDIO_IOC_DRAIN:
            assert(state == OK_AUDIO_RUNNING && submitted == 25);
            state = OK_AUDIO_DRAINING;
            break;
        case OK_AUDIO_IOC_RELEASE:
            ++released;
            state = 0;
            break;
        default:
            assert(0);
    }
    return 0;
}

ssize_t model_write(int fd, const void* data, size_t count)
{
    assert(fd == 12 && count == 3840 && queued < 5 && prepared == 2);
    assert(state == OK_AUDIO_PREPARED || state == OK_AUDIO_RUNNING);
    if (fault == short_write)
    {
        return 4;
    }
    if (submitted == 3 && !retried++)
    {
        errno = EAGAIN;
        return -1;
    }
    const unsigned char* bytes = data;
    if (!submitted)
    {
        assert(bytes[0] == 0xe0 && bytes[1] == 0xe3 && bytes[2] == 0 && bytes[3] == 0xe7);
    }
    if (capture)
    {
        assert(fwrite(data, 1, count, capture) == count);
    }
    ++submitted;
    ++queued;
    return count;
}

int model_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    assert(count == 1 && fds->fd == 12 && timeout > 0 && ++waits < 200);
    if (fault == disconnected)
    {
        fds->revents = POLLHUP;
        return 1;
    }
    if (fault == stalled || fault == frozen)
    {
        return 0;
    }
    if (state == OK_AUDIO_DRAINING)
    {
        assert(fds->events == POLLIN);
        completed += queued;
        queued = 0;
        state = OK_AUDIO_CONFIGURED;
        fds->revents = POLLIN;
        return 1;
    }
    if (state == OK_AUDIO_RUNNING)
    {
        assert(queued == 5);
        queued -= 2;
        completed += 2;
    }
    assert(fds->events & POLLOUT);
    fds->revents = POLLOUT;
    return 1;
}

int model_time(clockid_t clock, struct timespec* ts)
{
    assert(clock == CLOCK_MONOTONIC);
    *ts = (struct timespec){fault == frozen ? 0 : waits, 0};
    if (fault == backwards && waits == 2)
    {
        ts->tv_sec = 0;
    }
    return 0;
}

int main(int argc, char** argv)
{
    char* args[] = {"audio-probe", "--absent", NULL};
    for (fault = healthy; fault <= incomplete; ++fault)
    {
        state = active = queued = submitted = completed = prepared = released = opens = waits = retried = 0;
        if (fault == healthy && argc == 2)
        {
            capture = fopen(argv[1], "wb");
            assert(capture);
        }
        assert(probe_main(1, args) == (fault != healthy));
        if (capture)
        {
            assert(!fclose(capture));
            capture = NULL;
        }
        assert(!active && !opens);
        assert(released == (fault == healthy || fault > refused));
        assert(probe_main(2, args) == (fault != missing));
        assert(!opens);
    }
}
