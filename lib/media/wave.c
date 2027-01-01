#include "internal.h"

typedef struct wave
{
    unsigned width, stride, format;
} wave;

/* Unpack IEEE fields directly, including on soft-float profiles. */
static int sample(uint64_t v, unsigned width, unsigned format)
{
    unsigned n = width * 8;
    if (format == 1)
    {
        if (n == 8)
        {
            return ((int)v - 128) * 256;
        }
        if (n == 64)
        {
            return (int)signed_value(v >> 48, 16);
        }
        return (int)(signed_value(v, n) >> (n - 16));
    }
    unsigned frac = n == 32 ? 23 : 52, mask = n == 32 ? 255 : 2047;
    int exponent = (int)((v >> frac) & mask) - (int)(mask >> 1);
    if (exponent < -15 || exponent == (int)(mask + 1) / 2)
    {
        return 0;
    }
    uint64_t unit = UINT64_C(1) << frac;
    int x = exponent >= 0 ? 32768 : (int)(((v & (unit - 1)) | unit) >> (frac - 15 - exponent));
    return clip(v >> (n - 1) ? -x : x);
}

static int decode(media* m)
{
    wave* w = m->state;
    byte data[8192];
    uint64_t left = m->info.frames - m->done;
    unsigned count = sizeof data / w->stride;
    if (left < count)
    {
        count = left;
    }
    if (!fetch(m, m->pos, data, count * w->stride))
    {
        return 0;
    }
    m->pos += count * w->stride;
    for (unsigned i = 0; i < count; i++)
    {
        for (unsigned c = 0; c < 2; c++)
        {
            const byte* p = data + i * w->stride + (m->info.channels == 1 ? 0 : c * w->width);
            uint64_t v = 0;
            for (unsigned j = w->width; j; j--)
            {
                v = v * 256 + p[j - 1];
            }
            m->pcm[i * 2 + c] = sample(v, w->width, w->format);
        }
    }
    return count;
}

static uint64_t restart(media* m, uint64_t frame)
{
    wave* w = m->state;
    m->pos = m->start + frame * w->stride;
    return 0;
}

int wave_open(media* m)
{
    byte p[40];
    if (!fetch(m, 0, p, 12))
    {
        return 0;
    }
    uint64_t end = 8 + (uint64_t)le32(p + 4), length = 0;
    if (end > m->size || end < 12 + 8)
    {
        end = m->size; /* A cut or streamed file has no true length. */
    }
    wave* w = m->state = calloc(1, sizeof(wave));
    if (!w)
    {
        return 0;
    }
    unsigned budget = TAG_LIMIT;
    uint64_t pos = 12;
    for (unsigned chunk = 0; chunk < 4096 && pos + 8 <= end; chunk++)
    {
        if (!fetch(m, pos, p, 8))
        {
            return 0;
        }
        pos += 8;
        unsigned n = le32(p + 4);
        if (n > end - pos)
        {
            if (memcmp(p, "data", 4))
            {
                return 0;
            }
            n = (unsigned)(end - pos);
        }
        if (!memcmp(p, "fmt ", 4))
        {
            if (n < 16 || !fetch(m, pos, p, n < 40 ? n : 40))
            {
                return 0;
            }
            w->format = le16(p);
            m->info.channels = le16(p + 2);
            m->info.rate = le32(p + 4);
            w->stride = le16(p + 12);
            unsigned bits = le16(p + 14);
            w->width = (bits + 7) / 8;
            if (w->format == 65534)
            {
                static const byte guid[] = {0, 0, 0, 0, 16, 0, 128, 0, 0, 170, 0, 56, 155, 113};
                if (n < 40 || le16(p + 16) < 22 || le16(p + 18) > bits || memcmp(p + 26, guid, 14))
                {
                    return 0;
                }
                w->format = le16(p + 24);
            }
            if (!bits || bits > 64 || !m->info.channels || m->info.channels > 8
                || w->stride != w->width * m->info.channels
                || (w->format != 1 && (w->format != 3 || (bits != 32 && bits != 64))))
            {
                return 0;
            }
            m->info.bits = bits;
        }
        else if (!m->audio_only && !memcmp(p, "LIST", 4) && n >= 4 && n <= budget)
        {
            budget -= n;
            byte* data = malloc(n);
            if (data && fetch(m, pos, data, n))
            {
                wave_info(m, data, n);
            }
            free(data);
        }
        else if (!memcmp(p, "data", 4))
        {
            length = n;
            m->start = pos;
        }
        pos += n + (uint64_t)(n & 1);
    }
    if (!w->stride || length < w->stride)
    {
        return 0;
    }
    m->info.frames = length / w->stride;
    m->pos = m->start;
    m->restart = restart;
    m->decode = decode;
    return 1;
}
