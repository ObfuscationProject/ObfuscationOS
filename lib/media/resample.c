/*
 * Conversion to the device rate: a windowed sinc in Q15, 48 taps wide at
 * the lower of the two rates. The pass band reaches 0.8 of the lower
 * Nyquist frequency within 0.1 dB and images stay below -70 dB. Integer
 * only, so every profile plays the same samples.
 */
#include "internal.h"

enum
{
    HALF = 24,
    PHASES = 640, /* Exact for every common rate; others round to the nearest. */
    TAPS = 2 * HALF * (MEDIA_RATE_MAX / MEDIA_RATE),
    CHUNK = 1024
};

struct resampler
{
    unsigned taps, phases;
    unsigned phase, at, have, end;
    int ended;
    int16_t input[2 * (2 * TAPS + CHUNK)];
    int16_t table[];
};

/* Sine in Q30. The angle counts turns in Q32. */
static int64_t sine(uint32_t turn)
{
    uint32_t half = turn & 0x7fffffffu;
    int64_t x = half > 0x40000000u ? 0x80000000u - half : half; /* A quarter turn is 1 in Q30. */
    int64_t square = x * x >> 30;
    /* The odd Taylor terms of sin(x * pi / 2). */
    static const int terms[] = {-3864, 172272, -5026995, 85569306, -693598668, 1686629713};
    int64_t sum = 0;
    for (int i = 0; i < 6; i++)
    {
        sum = (sum * square >> 30) + terms[i];
    }
    sum = sum * x >> 30;
    return turn >> 31 ? -sum : sum;
}

static void phase_taps(int16_t* row, unsigned phase, unsigned phases, unsigned taps, uint64_t step)
{
    int64_t raw[TAPS], sum = 0;
    for (unsigned i = 0; i < taps; i++)
    {
        int64_t offset = ((int64_t)i - (int64_t)taps / 2 + 1) * phases - phase;
        uint64_t distance = offset < 0 ? -offset : offset, turn = step * distance / phases;
        uint32_t window = (uint32_t)((distance << 32) / ((uint64_t)taps * phases));
        int64_t sinc =
            distance ? (sine((uint32_t)turn) * (INT64_C(1) << 32)) / (int64_t)(turn * 411775 >> 16) : 1 << 30;
        /* Blackman, whose cosines are sines a quarter turn later. */
        int64_t shape = 450971566 + sine(window + 0x40000000u) / 2 + sine(2 * window + 0x40000000u) * 2 / 25;
        raw[i] = sinc * shape >> 30;
        sum += raw[i];
    }
    int left = 32768;
    for (unsigned i = 0; i < taps; i++)
    {
        row[i] = (int16_t)(raw[i] * 32768 / sum);
        left -= row[i];
    }
    /* A constant input keeps its value exactly. */
    row[taps / 2 - (phase * 2 < phases)] += left;
}

static struct resampler* create(unsigned rate)
{
    unsigned a = MEDIA_RATE, b = rate;
    while (b)
    {
        unsigned rest = a % b;
        a = b;
        b = rest;
    }
    unsigned phases = MEDIA_RATE / a, taps = 2 * HALF;
    phases = phases < PHASES ? phases : PHASES;
    if (rate > MEDIA_RATE)
    {
        taps = 2 * ((HALF * rate + MEDIA_RATE - 1) / MEDIA_RATE);
    }
    struct resampler* r = malloc(sizeof *r + (size_t)taps * phases * sizeof *r->table);
    if (!r)
    {
        return NULL;
    }
    r->taps = taps;
    r->phases = phases;
    /* The cutoff is 0.92 of the lower Nyquist frequency. */
    uint64_t step = (UINT64_C(23) << 32) / 50;
    if (rate > MEDIA_RATE)
    {
        step = step * MEDIA_RATE / rate;
    }
    for (unsigned i = 0; i < phases; i++)
    {
        phase_taps(r->table + i * taps, i, phases, taps, step);
    }
    return r;
}

void resample_reset(media* m)
{
    struct resampler* r = m->converter;
    if (r)
    {
        r->phase = r->at = r->ended = 0;
        r->have = r->taps / 2 - 1;
        memset(r->input, 0, r->have * 4);
    }
}

static void fill(media* m, struct resampler* r)
{
    r->have -= r->at;
    memmove(r->input, r->input + 2 * r->at, r->have * 4);
    r->at = 0;
    unsigned got = media_read(m, r->input + 2 * r->have, CHUNK);
    r->have += got;
    if (got < CHUNK)
    {
        r->ended = 1;
        r->end = r->have;
        memset(r->input + 2 * r->have, 0, r->taps * 4);
        r->have += r->taps;
    }
}

size_t media_play(media* m, int16_t* out, size_t frames)
{
    unsigned rate = m->info.rate;
    if (rate == MEDIA_RATE)
    {
        return media_read(m, out, frames);
    }
    if (!out || frames > SIZE_MAX / 4)
    {
        return 0;
    }
    if (!m->converter)
    {
        m->converter = create(rate);
        resample_reset(m);
    }
    struct resampler* r = m->converter;
    if (!r)
    {
        return 0;
    }
    for (size_t i = 0; i < frames; i++)
    {
        while (!r->ended && r->at + r->taps > r->have)
        {
            fill(m, r);
        }
        if (r->ended && r->at + r->taps / 2 - 1 >= r->end)
        {
            return i;
        }
        unsigned phase = (r->phase * r->phases + MEDIA_RATE / 2) / MEDIA_RATE;
        const int16_t* row = r->table + (phase < r->phases ? phase : r->phases - 1) * r->taps;
        const int16_t* in = r->input + 2 * r->at;
        int64_t left = 1 << 14, right = 1 << 14;
        for (unsigned k = 0; k < r->taps; k++)
        {
            left += in[2 * k] * row[k];
            right += in[2 * k + 1] * row[k];
        }
        out[2 * i] = clip(left >> 15);
        out[2 * i + 1] = clip(right >> 15);
        r->phase += rate;
        r->at += r->phase / MEDIA_RATE;
        r->phase %= MEDIA_RATE;
    }
    return frames;
}
