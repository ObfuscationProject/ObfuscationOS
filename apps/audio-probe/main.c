/* Native acceptance only. Exercise the exclusive node before a mixer is installed. */
#include <ok/syscall.h>
#include <ok/uapi/audio.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

enum
{
    tone_periods = 20,
    total_periods = tone_periods + OK_AUDIO_TARGET
};

static int control(int fd, unsigned request, void* record)
{
    /* okcrt's variadic ioctl only forwards known request arguments. */
    return (int)ok_syscall_ret(ok_syscall3(OK_SYS_IOCTL, fd, request, (long)record));
}

static int triangle(unsigned frame, unsigned cycle)
{
    int phase = (int)(frame % cycle);
    if (phase > (int)cycle / 2)
    {
        phase = (int)cycle - phase;
    }
    return phase - (int)cycle / 4;
}

static void sample(unsigned char* bytes, int value)
{
    bytes[0] = (unsigned char)value;
    bytes[1] = (unsigned char)((uint16_t)value >> 8);
}

/* Distinct cycles and a different gain each period expose swaps and repeats. */
static void fill(unsigned char* bytes, unsigned period)
{
    for (unsigned i = 0; i < OK_AUDIO_PERIOD_FRAMES; ++i)
    {
        sample(bytes + 4 * i, period < tone_periods ? triangle(i, 96) * (300 + (int)period) : 0);
        sample(bytes + 4 * i + 2, period < tone_periods ? triangle(i, 64) * (400 - (int)period) : 0);
    }
}

static int play(int fd, struct ok_audio_lease* lease)
{
    struct ok_audio_config config = {
        sizeof(config),
        OK_AUDIO_UAPI_VERSION,
        lease->session,
        lease->generation,
        OK_AUDIO_S16LE,
        OK_AUDIO_RATE,
        OK_AUDIO_CHANNELS,
        OK_AUDIO_PERIOD_FRAMES,
        OK_AUDIO_PERIODS,
        0
    };
    if (control(fd, OK_AUDIO_IOC_CONFIGURE, &config) || control(fd, OK_AUDIO_IOC_PREPARE, lease)
        || control(fd, OK_AUDIO_IOC_DROP, lease) || control(fd, OK_AUDIO_IOC_PREPARE, lease))
    {
        return 1;
    }
    static unsigned char pcm[OK_AUDIO_PERIOD_BYTES];
    struct timespec begin;
    if (clock_gettime(CLOCK_MONOTONIC, &begin))
    {
        return 1;
    }
    unsigned sent = 0;
    int started = 0, draining = 0;
    struct timespec previous = begin;
    /* Bound retries even on a frozen clock or repeated spurious wakes. */
    for (unsigned pass = 0; pass < 128; ++pass)
    {
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now) || now.tv_sec < previous.tv_sec
            || (now.tv_sec == previous.tv_sec && now.tv_nsec < previous.tv_nsec) || now.tv_sec - begin.tv_sec >= 15)
        {
            return 1;
        }
        previous = now;
        struct ok_audio_status status = {
            .size = sizeof(status),
            .version = OK_AUDIO_UAPI_VERSION,
            .session = lease->session,
            .generation = lease->generation
        };
        if (control(fd, OK_AUDIO_IOC_GET_STATUS, &status) || status.error || status.underruns || status.missed_refills
            || status.flags || status.discarded_frames || status.submitted_frames != sent * OK_AUDIO_PERIOD_FRAMES)
        {
            return 1;
        }
        if (draining && status.state == OK_AUDIO_CONFIGURED)
        {
            return status.queued_periods || status.completed_frames != total_periods * OK_AUDIO_PERIOD_FRAMES;
        }
        if (status.state != (draining ? OK_AUDIO_DRAINING : started ? OK_AUDIO_RUNNING : OK_AUDIO_PREPARED))
        {
            return 1;
        }
        unsigned queued = status.queued_periods;
        while (!draining && sent < total_periods && queued < OK_AUDIO_TARGET)
        {
            fill(pcm, sent);
            ssize_t n = write(fd, pcm, sizeof(pcm));
            if (n < 0 && (errno == EAGAIN || errno == EINTR))
            {
                break;
            }
            if (n != (ssize_t)sizeof(pcm))
            {
                return 1;
            }
            ++queued;
            ++sent;
        }
        if (!started && sent == OK_AUDIO_TARGET)
        {
            if (control(fd, OK_AUDIO_IOC_START, lease))
            {
                return 1;
            }
            started = 1;
        }
        if (!draining && sent == total_periods)
        {
            if (control(fd, OK_AUDIO_IOC_DRAIN, lease))
            {
                return 1;
            }
            draining = 1;
        }
        struct pollfd wait = {fd, draining ? POLLIN : POLLIN | POLLOUT, 0};
        int result = poll(&wait, 1, 125);
        if ((result < 0 && errno != EINTR) || (result > 0 && (wait.revents & (POLLHUP | POLLERR | POLLNVAL))))
        {
            return 1;
        }
    }
    return 1;
}

static const char* playback_name;

static int probe(int controller)
{
    struct ok_audio_info info = {.size = sizeof(info), .version = OK_AUDIO_UAPI_VERSION};
    if (control(controller, OK_AUDIO_IOC_GET_INFO, &info) || info.active || info.session >= UINT64_MAX - 1
        || info.format != OK_AUDIO_S16LE || info.rate != OK_AUDIO_RATE || info.channels != OK_AUDIO_CHANNELS
        || info.period_frames != OK_AUDIO_PERIOD_FRAMES || info.periods != OK_AUDIO_PERIODS
        || info.target != OK_AUDIO_TARGET || info.refill != OK_AUDIO_REFILL)
    {
        return 1;
    }
    if (!strcmp(info.name, "virtio-snd0"))
    {
        playback_name = "virtio-snd0";
    }
    else if (!strcmp(info.name, "intel-hda0"))
    {
        playback_name = "intel-hda0";
    }
    else if (!strcmp(info.name, "pc-sound0"))
    {
        playback_name = "pc-sound0";
    }
    else
    {
        return 1;
    }
    struct ok_audio_session session = {sizeof(session), OK_AUDIO_UAPI_VERSION, info.session + 1, 1, 0};
    if (control(controller, OK_AUDIO_IOC_SESSION, &session))
    {
        return 1;
    }
    int failed = 1;
    int fd = open("/dev/audio0", O_WRONLY | O_NONBLOCK);
    if (fd >= 0)
    {
        struct ok_audio_lease lease =
            {.size = sizeof(lease), .version = OK_AUDIO_UAPI_VERSION, .session = session.generation};
        if (!control(fd, OK_AUDIO_IOC_ACQUIRE, &lease))
        {
            failed = play(fd, &lease);
            if (control(fd, OK_AUDIO_IOC_RELEASE, &lease))
            {
                failed = 1;
            }
        }
        close(fd);
    }
    ++session.generation;
    session.active = 0;
    return control(controller, OK_AUDIO_IOC_SESSION, &session) || failed;
}

int main(int argc, char** argv)
{
    int absent = argc == 2 && !strcmp(argv[1], "--absent");
    if (argc != 1 && !absent)
    {
        return 1;
    }
    int fd = open("/dev/audio0", O_RDONLY);
    if (fd < 0 && absent && errno == ENOENT)
    {
        puts("OK_AUDIO_PROBE absent=pass");
        return 0;
    }
    int failed = fd < 0 || absent || probe(fd);
    if (fd >= 0)
    {
        close(fd);
    }
    if (failed)
    {
        printf("OK_AUDIO_PROBE fail errno=%d\n", errno);
        return 1;
    }
    printf(
        "OK_AUDIO_PROBE device=%s frames=%u drain=pass release=pass\n",
        playback_name,
        total_periods * OK_AUDIO_PERIOD_FRAMES
    );
    return 0;
}
