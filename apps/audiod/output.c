#include "output.h"

#include <errno.h>
#include <sys/ioctl.h>
#include <unistd.h>

_Static_assert(AUDIO_FRAMES == OK_AUDIO_PERIOD_FRAMES && AUDIO_BYTES == OK_AUDIO_PERIOD_BYTES, "playback period");

static int control(int fd, unsigned op, void* record)
{
    int r;
    do
    {
        r = ioctl(fd, op, record);
    } while (r < 0 && errno == EINTR);
    return r;
}

int output_active(int fd, uint64_t* session)
{
    struct ok_audio_info info = {.size = sizeof info, .version = OK_AUDIO_UAPI_VERSION};
    if (control(fd, OK_AUDIO_IOC_GET_INFO, &info))
    {
        return -1;
    }
    *session = info.session;
    return info.active;
}

int output_open(struct output* o, int fd, uint64_t session)
{
    *o = (struct output){
        .fd = fd,
        .lease = {.size = sizeof o->lease, .version = OK_AUDIO_UAPI_VERSION, .session = session}
    };
    if (control(fd, OK_AUDIO_IOC_ACQUIRE, &o->lease))
    {
        return -1;
    }
    struct ok_audio_config config = {
        sizeof config,
        OK_AUDIO_UAPI_VERSION,
        session,
        o->lease.generation,
        OK_AUDIO_S16LE,
        OK_AUDIO_RATE,
        OK_AUDIO_CHANNELS,
        OK_AUDIO_PERIOD_FRAMES,
        OK_AUDIO_PERIODS,
        0
    };
    return control(fd, OK_AUDIO_IOC_CONFIGURE, &config);
}

int output_step(struct output* o, struct mixer* m)
{
    struct ok_audio_status st = {
        .size = sizeof st,
        .version = OK_AUDIO_UAPI_VERSION,
        .session = o->lease.session,
        .generation = o->lease.generation
    };
    if (control(o->fd, OK_AUDIO_IOC_GET_STATUS, &st)
        || (st.state != OK_AUDIO_XRUN && (st.flags || st.error || st.discarded_frames != o->discarded)))
    {
        return -1;
    }
    o->completed = st.completed_frames;
    o->missed = (uint32_t)st.missed_refills;
    o->running = st.state == OK_AUDIO_RUNNING;
    unsigned queued = st.queued_periods;
    if (st.state == OK_AUDIO_DRAINING)
    {
        return 0;
    }
    if (!o->running)
    {
        /* Clear level-triggered POLLERR even if every producer is stalled. */
        if (st.state == OK_AUDIO_CONFIGURED && !mix_ready(m))
        {
            return 0;
        }
        if (st.state != OK_AUDIO_PREPARED && control(o->fd, OK_AUDIO_IOC_PREPARE, &o->lease))
        {
            return -1;
        }
        if (st.state == OK_AUDIO_XRUN)
        {
            /* Drain targets use the completion timeline, excluding lost periods. */
            int reset = st.flags & OK_AUDIO_POSITION_UNCERTAIN;
            o->discarded = reset ? 0 : st.discarded_frames;
            o->submitted = o->completed = reset ? 0 : st.completed_frames;
            for (unsigned i = 0; i < AUDIO_STREAMS; i++)
            {
                if (reset || m->sources[i].through > o->completed)
                {
                    m->sources[i].through = 0;
                }
            }
        }
        o->filling = mix_ready(m);
        if (!o->filling)
        {
            return 0;
        }
        /* Changes made while silent need no ramp through an old audible gain. */
        m->master.start = m->master.target;
        for (unsigned i = 0; i < AUDIO_STREAMS; i++)
        {
            m->sources[i].gain.start = m->sources[i].gain.target;
        }
    }
    else
    {
        int live = m->tone != 0;
        for (unsigned i = 0; i < AUDIO_STREAMS; i++)
        {
            live |= m->sources[i].level != NULL;
        }
        /* Allow a paused producer three seconds before draining. */
        if (!live || (o->silent >= 3 * OK_AUDIO_RATE / AUDIO_FRAMES && !mix_ready(m)))
        {
            o->filling = 0;
            int r = control(o->fd, OK_AUDIO_IOC_DRAIN, &o->lease);
            return r && errno != EPIPE ? -1 : 0;
        }
        if (queued <= OK_AUDIO_REFILL)
        {
            o->filling = 1;
        }
    }
    while (o->filling && queued < OK_AUDIO_TARGET)
    {
        /* Put the first data period last so a short first write can be followed seamlessly. */
        int lead = !o->running && queued + 1 < OK_AUDIO_TARGET;
        int silent = !lead && !mix_ready(m);
        unsigned char data[AUDIO_BYTES] = {0};
        if (!lead)
        {
            mix_render(m, data);
        }
        ssize_t n = write(o->fd, data, sizeof data);
        if (n < 0 && (errno == EAGAIN || errno == EINTR || errno == EPIPE))
        {
            return 0;
        }
        if (n != sizeof data)
        {
            return -1;
        }
        o->submitted += AUDIO_FRAMES;
        o->silent = silent ? o->silent + 1 : 0;
        if (!lead)
        {
            mix_commit(m, o->submitted);
        }
        ++queued;
    }
    o->filling = 0;
    if (!o->running)
    {
        if (control(o->fd, OK_AUDIO_IOC_START, &o->lease))
        {
            return -1;
        }
        o->running = 1;
    }
    return 0;
}
