#include "mixer.h"

#include <errno.h>

#include <string.h>

static int valid(const char* name)
{
    for (unsigned i = 0; i < AUDIO_PROGRAM; i++)
    {
        char c = name[i];
        if (!c)
        {
            return i != 0;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'
              || c == '.'))
        {
            return 0;
        }
    }
    return 0;
}

int mix_valid(const struct preferences* p)
{
    if (p->master.name[0] || p->master.volume > 100 || p->master.muted > 1 || p->notices > 1)
    {
        return 0;
    }
    for (unsigned i = 0; i < MIX_PROFILES; i++)
    {
        const struct audio_level* l = &p->programs[i];
        if (l->volume > 100 || l->muted > 1 || (l->name[0] && !valid(l->name)))
        {
            return 0;
        }
        for (unsigned j = 0; j < i; j++)
        {
            if (l->name[0] && !strcmp(l->name, p->programs[j].name))
            {
                return 0;
            }
        }
    }
    return 1;
}

static int target(const struct audio_level* level)
{
    return level->muted ? 0 : level->volume * level->volume;
}

void mix_init(struct mixer* m, const struct preferences* prefs)
{
    memset(m, 0, sizeof *m);
    m->prefs = prefs && mix_valid(prefs) ? *prefs : (struct preferences){.master.volume = 100, .notices = 1};
    m->master.target = m->master.start = target(&m->prefs.master);
}

static struct audio_level* profile(struct mixer* m, const char* name)
{
    if (!*name)
    {
        return &m->prefs.master;
    }
    if (!valid(name))
    {
        return NULL;
    }
    struct audio_level* free_slot = NULL;
    for (unsigned i = 0; i < MIX_PROFILES; i++)
    {
        struct audio_level* l = &m->prefs.programs[i];
        if (!strcmp(name, l->name))
        {
            return l;
        }
        if (!l->name[0] && !free_slot)
        {
            free_slot = l;
        }
    }
    /* A succession of short-lived names must not exhaust playback. */
    if (!free_slot)
    {
        for (unsigned i = 0; i < MIX_PROFILES; i++)
        {
            struct audio_level* l = &m->prefs.programs[i];
            unsigned j = 0;
            while (j < AUDIO_STREAMS && m->sources[j].level != l)
            {
                ++j;
            }
            if (j == AUDIO_STREAMS)
            {
                free_slot = l;
                if (l->volume == 100 && !l->muted)
                {
                    break;
                }
            }
        }
    }
    if (free_slot)
    {
        *free_slot = (struct audio_level){.volume = 100};
        strcpy(free_slot->name, name);
    }
    return free_slot;
}

struct source* mix_open(struct mixer* m, const char* name)
{
    if (!valid(name))
    {
        return NULL;
    }
    for (unsigned i = 0; i < AUDIO_STREAMS; i++)
    {
        struct source* s = &m->sources[i];
        if (!s->level)
        {
            s->level = profile(m, name);
            if (!s->level)
            {
                return NULL;
            }
            s->gain.target = s->gain.start = target(s->level);
            return s;
        }
    }
    return NULL;
}

void mix_close(struct source* s)
{
    memset(s, 0, sizeof *s);
}

void mix_push(struct source* s, const unsigned char* data, unsigned bytes)
{
    unsigned char* p = s->pcm[(s->head + s->count) % MIX_QUEUE];
    memcpy(p, data, bytes);
    memset(p + bytes, 0, AUDIO_BYTES - bytes);
    ++s->count;
}

static int adjust(struct audio_level* level, unsigned action, int value)
{
    if (action == AUDIO_STEP && value >= -100 && value <= 100)
    {
        value += level->volume;
        level->volume = value > 100 ? 100 : value < 0 ? 0 : value;
    }
    else if (action == AUDIO_VOLUME && value >= 0 && value <= 100)
    {
        level->volume = value;
    }
    else if (action == AUDIO_MUTE && value >= -1 && value <= 1)
    {
        level->muted = value < 0 ? !level->muted : value;
    }
    else
    {
        return EINVAL;
    }
    return 0;
}

int mix_action(struct mixer* m, const struct audio_request* r)
{
    switch (r->action)
    {
        case AUDIO_GET:
            return 0;
        case AUDIO_TEST:
        case AUDIO_NOTICE:
            if (r->action == AUDIO_TEST || m->prefs.notices)
            {
                m->tone = 4;
            }
            return 0;
        case AUDIO_NOTICES:
            if (r->value < -1 || r->value > 1)
            {
                return EINVAL;
            }
            m->prefs.notices = r->value < 0 ? !m->prefs.notices : r->value;
            return 0;
        default:
            break;
    }
    struct audio_level check = {0};
    if (adjust(&check, r->action, r->value))
    {
        return EINVAL;
    }
    struct audio_level* l = profile(m, r->program);
    if (!l)
    {
        return EINVAL;
    }
    adjust(l, r->action, r->value);
    m->master.target = target(&m->prefs.master);
    for (unsigned i = 0; i < AUDIO_STREAMS; i++)
    {
        struct source* s = &m->sources[i];
        if (s->level == l)
        {
            s->gain.target = target(l);
        }
    }
    return 0;
}

void mix_state(const struct mixer* m, struct audio_state* state)
{
    *state = (struct audio_state){.master = m->prefs.master, .notices = m->prefs.notices};
    for (unsigned i = 0; i < AUDIO_STREAMS; i++)
    {
        const struct audio_level* l = m->sources[i].level;
        if (!l)
        {
            continue;
        }
        unsigned j = 0;
        while (j < state->count && strcmp(state->programs[j].name, l->name))
        {
            ++j;
        }
        if (j == state->count)
        {
            state->programs[state->count++] = *l;
        }
    }
}

int mix_ready(const struct mixer* m)
{
    for (unsigned i = 0; i < AUDIO_STREAMS; i++)
    {
        if (m->sources[i].count)
        {
            return 1;
        }
    }
    return m->tone != 0;
}

static int scale(struct gain g, unsigned frame)
{
    return frame >= MIX_RAMP ? g.target : g.start + (g.target - g.start) * (int)(frame + 1) / MIX_RAMP;
}

/* A soft triangle with a short attack and linear decay. */
static int bell(unsigned frame)
{
    int phase = (int)(frame % 60);
    int sample = (phase < 30 ? phase : 60 - phase) - 15;
    int envelope = frame < 120 ? (int)frame * 31 : 4 * AUDIO_FRAMES - (int)frame;
    return sample * envelope / 10;
}

/* Render is speculative. Even a refill racing an XRUN may fail. */
void mix_render(const struct mixer* m, unsigned char* out)
{
    for (unsigned f = 0; f < AUDIO_FRAMES; f++)
    {
        int tone = m->tone ? bell((4 - m->tone) * AUDIO_FRAMES + f) : 0;
        int64_t sum[2] = {tone * 10000, tone * 10000};
        for (unsigned i = 0; i < AUDIO_STREAMS; i++)
        {
            const struct source* s = &m->sources[i];
            if (!s->count)
            {
                continue;
            }
            const unsigned char* p = s->pcm[s->head] + 4 * f;
            int gain = scale(s->gain, f);
            sum[0] += audio_sample(p) * gain;
            sum[1] += audio_sample(p + 2) * gain;
        }
        for (unsigned c = 0; c < 2; c++)
        {
            int v = (int)(sum[c] * scale(m->master, f) / 100000000);
            audio_encode(out + 4 * f + 2 * c, v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    }
}

void mix_commit(struct mixer* m, uint64_t through)
{
    m->master.start = m->master.target;
    if (m->tone)
    {
        --m->tone;
    }
    for (unsigned i = 0; i < AUDIO_STREAMS; i++)
    {
        struct source* s = &m->sources[i];
        s->gain.start = s->gain.target;
        if (s->count)
        {
            s->head = (s->head + 1) % MIX_QUEUE;
            --s->count;
            s->through = through;
        }
    }
}
