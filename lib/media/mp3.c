/* Layer III, ISO/IEC 11172-3 and the low sampling frequency extension in 13818-3. */
#include "internal.h"
#include "layer3.h"

typedef struct granule
{
    unsigned length, pairs, gain, compress, type, mixed, table[3], sub[3], region[2], pre, scale, quad;
    unsigned factors[40], invalid[40];
    int32_t lines[576];
} granule;

typedef struct bank
{
    int32_t overlap[576], v[1024];
    unsigned head;
} bank;

enum
{
    ENTRIES = 1024
};

typedef struct layer3
{
    mp_header h;
    unsigned delay, stored;
    byte data[2048], reservoir[512];
    bank filter[2];
    granule gr[2][2];
    uint64_t index[ENTRIES];
    unsigned entries, stride;
    unsigned roots[8207];
} layer3;

static const unsigned short bands[][23] = {
    {0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162, 196, 238, 288, 342, 418, 576},
    {0, 4, 8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72, 88, 106, 128, 156, 190, 230, 276, 330, 384, 576},
    {0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82, 102, 126, 156, 194, 240, 296, 364, 448, 550, 576},
    {0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576},
    {0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 114, 136, 162, 194, 232, 278, 332, 394, 464, 540, 576},
    {0, 12, 24, 36, 48, 60, 72, 88, 108, 132, 160, 192, 232, 280, 336, 400, 476, 566, 568, 570, 572, 574, 576}
};
static const unsigned short shorts[][14] = {
    {0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192},
    {0, 4, 8, 12, 16, 22, 28, 38, 50, 64, 80, 100, 126, 192},
    {0, 4, 8, 12, 16, 22, 30, 42, 58, 78, 104, 138, 180, 192},
    {0, 4, 8, 12, 18, 24, 32, 42, 56, 74, 100, 132, 174, 192},
    {0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 136, 180, 192},
    {0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 134, 174, 192},
    {0, 8, 16, 24, 36, 52, 72, 96, 124, 160, 162, 164, 166, 192}
};

static const unsigned short* long_bands(unsigned index)
{
    static const byte map[] = {0, 1, 2, 3, 4, 3, 3, 3, 5};
    return bands[map[index]];
}

static const unsigned short* short_bands(unsigned index)
{
    static const byte map[] = {0, 1, 2, 3, 4, 5, 5, 5, 6};
    return shorts[map[index]];
}

static int side(bits* b, granule* g, const mp_header* h)
{
    g->length = take(b, 12);
    g->pairs = take(b, 9);
    g->gain = take(b, 8);
    g->compress = take(b, h->version == 1 ? 4 : 9);
    if (g->pairs > 288)
    {
        return 0;
    }
    unsigned switched = take(b, 1);
    if (switched)
    {
        g->type = take(b, 2);
        g->mixed = take(b, 1);
        if (!g->type)
        {
            return 0;
        }
    }
    for (unsigned i = 0; i < 3 - switched; i++)
    {
        g->table[i] = take(b, 5);
        if (g->table[i] == 4 || g->table[i] == 14)
        {
            return 0;
        }
    }
    if (switched)
    {
        for (int i = 0; i < 3; i++)
        {
            g->sub[i] = take(b, 3);
        }
        g->region[0] = g->type == 2 ? (h->index == 8 ? 72 : 36) : long_bands(h->index)[8];
        g->region[1] = 576;
    }
    else
    {
        unsigned a = take(b, 4) + 1, d = take(b, 3) + a + 1;
        g->region[0] = long_bands(h->index)[a];
        g->region[1] = long_bands(h->index)[d > 22 ? 22 : d];
    }
    g->pre = h->version == 1 ? take(b, 1) : 0;
    g->scale = take(b, 1);
    g->quad = take(b, 1);
    return !b->bad;
}

static void factors(bits* b, granule* g, granule* previous, unsigned reuse, int lsf, int intensity)
{
    static const byte lengths[16][2] = {
        {0, 0},
        {0, 1},
        {0, 2},
        {0, 3},
        {3, 0},
        {1, 1},
        {1, 2},
        {1, 3},
        {2, 1},
        {2, 2},
        {2, 3},
        {3, 1},
        {3, 2},
        {3, 3},
        {4, 2},
        {4, 3}
    };
    static const byte groups[][3][4] = {
        {{6, 5, 5, 5}, {9, 9, 9, 9}, {6, 9, 9, 9}},
        {{6, 5, 7, 3}, {9, 9, 12, 6}, {6, 9, 12, 6}},
        {{11, 10, 0, 0}, {18, 18, 0, 0}, {15, 18, 0, 0}},
        {{7, 7, 7, 0}, {12, 12, 12, 0}, {6, 15, 12, 0}},
        {{6, 6, 6, 3}, {12, 9, 9, 6}, {6, 12, 9, 6}},
        {{8, 8, 5, 0}, {15, 12, 9, 0}, {6, 18, 9, 0}},
        {{6, 5, 5, 5}, {9, 9, 9, 9}, {8, 9, 9, 9}}
    };
    static const byte radix[][4] = {{5, 5, 4, 4}, {5, 5, 4, 1}, {4, 3, 1, 1}, {5, 6, 6, 1}, {4, 4, 4, 1}, {4, 3, 1, 1}};
    unsigned group = 6, kind = g->type == 2 ? 1 + g->mixed : 0, len[4], v = g->compress;
    if (lsf)
    {
        if (intensity)
        {
            v >>= 1;
            group = v < 180 ? 3 : v < 244 ? 4 : 5;
            v -= group == 3 ? 0 : group == 4 ? 180 : 244;
        }
        else
        {
            group = v < 400 ? 0 : v < 500 ? 1 : 2;
            v -= group == 0 ? 0 : group == 1 ? 400 : 500;
            g->pre = group == 2;
        }
        for (int i = 3; i >= 0; i--)
        {
            len[i] = v % radix[group][i];
            v /= radix[group][i];
        }
    }
    else
    {
        for (int i = 0; i < 4; i++)
        {
            len[i] = lengths[v][i / 2];
        }
    }
    unsigned at = 0;
    for (int i = 0; i < 4; i++)
    {
        for (int j = 0; j < groups[group][kind][i]; j++, at++)
        {
            g->factors[at] = !kind && (reuse & (8 >> i)) ? previous->factors[at] : take(b, len[i]);
            g->invalid[at] = lsf ? (len[i] ? (1u << len[i]) - 1 : 64) : 7;
        }
    }
}

static int symbol(bits* b, unsigned table)
{
    const int16_t* p = books[table];
    while (*p >= 0)
    {
        p += take(b, 1) ? *p : 1;
    }
    return -1 - *p;
}

static int huffman(bits* b, granule* g)
{
    static const byte extra[] = {1, 2, 3, 4, 6, 8, 10, 13, 4, 5, 6, 7, 8, 9, 11, 13};
    unsigned i = 0;
    for (; i < g->pairs * 2; i += 2)
    {
        unsigned t = g->table[(i >= g->region[0]) + (i >= g->region[1])];
        if (!t)
        {
            continue;
        }
        unsigned pair = symbol(b, t >= 24 ? 24 : t >= 16 ? 16 : t);
        for (int j = 0; j < 2; j++)
        {
            int x = j ? pair & 15 : pair >> 4;
            if (x == 15 && t >= 16)
            {
                x += take(b, extra[t - 16]);
            }
            g->lines[i + j] = x && take(b, 1) ? -x : x;
        }
    }
    if (b->bad)
    {
        return 0;
    }
    while (i <= 572 && b->at < b->end)
    {
        unsigned quad = g->quad ? 15 - take(b, 4) : (unsigned)symbol(b, 32);
        for (int j = 0; j < 4; j++)
        {
            if (quad & (8 >> j))
            {
                g->lines[i + j] = take(b, 1) ? -1 : 1;
            }
        }
        if (b->bad)
        {
            memset(g->lines + i, 0, 4 * sizeof(int32_t));
            break;
        }
        i += 4;
    }
    return 1;
}

static int32_t product(int32_t x, int32_t q20)
{
    return clamp32(((int64_t)x * q20 + 524288) >> 20);
}

static int32_t quarter(int64_t value, int power)
{
    static const int32_t scale[] = {1048576, 1246974, 1482910, 1763488};
    int shift = 20 - (power >> 2);
    if (shift > 62)
    {
        return 0;
    }
    if (shift < 0)
    {
        return INT32_MAX;
    }
    return clamp32(value * scale[power & 3] >> shift);
}

static int32_t requantize(layer3* s, int x, int power)
{
    if (!x)
    {
        return 0;
    }
    unsigned v = x < 0 ? -x : x;
    if (!s->roots[v])
    {
        /* Cube root in Q12. The largest escape magnitude is 8206. */
        unsigned r = 0;
        for (unsigned bit = 65536; bit; bit >>= 1)
        {
            uint64_t a = r + bit;
            if (a * a * a <= ((uint64_t)v << 36))
            {
                r += bit;
            }
        }
        s->roots[v] = r;
    }
    int32_t mag = quarter((int64_t)v * s->roots[v], power + 48);
    return x < 0 ? -mag : mag;
}

static void stereo(granule* l, granule* r, unsigned at, int intensity, unsigned pos, int lsf, unsigned mask)
{
    int32_t a = l->lines[at], b = r->lines[at];
    if (intensity)
    {
        static const int ratio[] = {0, 221590, 383818, 524288, 664758, 826986, 1048576};
        int left = 1048576, right = 1048576;
        if (lsf)
        {
            int k = quarter(1048576, -(int)((pos + 1) / 2) * (1 + (int)(r->compress & 1)));
            if (pos & 1)
            {
                left = k;
            }
            else
            {
                right = k;
            }
        }
        else
        {
            left = ratio[pos];
            right = 1048576 - left;
        }
        l->lines[at] = product(a, left);
        r->lines[at] = product(a, right);
    }
    else if (mask & 2)
    {
        l->lines[at] = clamp32(((int64_t)a + b) * 741455 >> 20);
        r->lines[at] = clamp32(((int64_t)a - b) * 741455 >> 20);
    }
}

typedef struct segment
{
    unsigned start, size, step, window, band;
} segment;

static unsigned reorder(layer3* s, granule* g, segment* parts)
{
    static const byte pre[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0};
    unsigned longs = g->type == 2 ? (g->mixed ? (s->h.version == 1 ? 8 : 6) : 0) : 22;
    const unsigned short* a = long_bands(s->h.index);
    const unsigned short* b = short_bands(s->h.index);
    unsigned count = 0;
    for (unsigned i = 0; i < longs; i++)
    {
        parts[count++] = (segment){a[i], a[i + 1] - a[i], 1, 3, i};
    }
    if (g->type == 2)
    {
        for (unsigned i = longs ? 3 : 0; i < 13; i++)
        {
            for (unsigned j = 0; j < 3; j++)
            {
                parts[count++] = (segment){3 * b[i] + j, b[i + 1] - b[i], 3, j, i};
            }
        }
    }
    int32_t tmp[576] = {0};
    unsigned line = 0;
    for (unsigned i = 0; i < count; i++)
    {
        segment p = parts[i];
        int gain = (int)g->gain - 210;
        unsigned scale = g->factors[i];
        if (p.step == 3)
        {
            gain -= 8 * g->sub[p.window];
        }
        else if (g->pre)
        {
            scale += pre[p.band];
        }
        gain -= (int)(scale * (2 + 2 * g->scale));
        for (unsigned j = 0; j < p.size; j++)
        {
            tmp[p.start + j * p.step] = requantize(s, g->lines[line++], gain);
        }
    }
    memcpy(g->lines, tmp, sizeof tmp);
    return count;
}

static void joint(layer3* s, granule* g, segment* parts, unsigned count)
{
    unsigned seen = 0;
    while (count)
    {
        unsigned i = --count;
        segment p = parts[i];
        for (unsigned j = 0; j < p.size; j++)
        {
            if (g[1].lines[p.start + j * p.step])
            {
                seen |= 1u << p.window;
            }
        }
        if (p.step == 1 && seen)
        {
            seen |= 8;
        }
        unsigned k = p.band == (p.step == 1 ? 21u : 12u) ? i - p.step : i;
        unsigned pos = g[1].factors[k];
        int lsf = s->h.version != 1;
        int intensity = (s->h.stereo & 1) && !(seen & (1u << p.window)) && pos != g[1].invalid[k] && (lsf || pos < 7);
        for (unsigned j = 0; j < p.size; j++)
        {
            stereo(g, g + 1, p.start + j * p.step, intensity, pos, lsf, s->h.stereo);
        }
    }
}

static int32_t cos_grid(unsigned x)
{
    x %= 576;
    return cosine[x > 288 ? 576 - x : x];
}

static void transform(const int32_t* input, int32_t* out, int type)
{
    int step = type == 2 ? 3 : 1, n = 36 / step;
    for (int w = 0; w < step; w++)
    {
        for (int j = 0; j < n; j++)
        {
            int64_t sum = 0;
            for (int k = 0; k < n / 2; k++)
            {
                sum += (int64_t)input[w + k * step] * cos_grid((2 * j + 1 + n / 2) * (2 * k + 1) * 4 * step);
            }
            int window = cos_grid(144 + 4 * step * (2 * j + 1));
            if (window < 0)
            {
                window = -window;
            }
            if (type == 1 && j >= 18)
            {
                window = j < 24 ? 1048576 : j < 30 ? cos_grid((j - 24) * 24 + 12) : 0;
            }
            if (type == 3 && j < 18)
            {
                window = j < 6 ? 0 : j < 12 ? cos_grid((j - 12) * 24 + 12 + 576) : 1048576;
            }
            int pos = step == 3 ? 6 + 6 * w + j : j;
            out[pos] = clamp32((int64_t)out[pos] + product(clamp32(sum >> 20), window));
        }
    }
}

static void synthesize(bank* f, int32_t* samples, int16_t* out)
{
    for (int t = 0; t < 18; t++)
    {
        f->head = (f->head - 64) & 1023;
        for (int j = 0; j < 64; j++)
        {
            int64_t sum = 0;
            for (int k = 0; k < 32; k++)
            {
                sum += (int64_t)samples[18 * k + t] * matrix[((16 + j) * (2 * k + 1)) & 127];
            }
            f->v[f->head + j] = clamp32(sum >> 20);
        }
        for (int j = 0; j < 32; j++)
        {
            int64_t sum = 0;
            for (int i = 0; i < 16; i++)
            {
                unsigned index = (f->head + (i / 2) * 128 + (i % 2) * 96 + j) & 1023;
                sum += (int64_t)f->v[index] * synthesis[i * 32 + j];
            }
            out[2 * (32 * t + j)] = clip((sum + (1 << 24)) >> 25);
        }
    }
}

static void hybrid(bank* f, granule* g, int16_t* out, unsigned index)
{
    static const int cs[] = {899147, 924573, 995758, 1031080, 1043876, 1047696, 1048470, 1048569};
    static const int ca[] = {-539488, -494647, -328600, -190750, -99168, -42956, -14888, -3880};
    unsigned longs = g->type == 2 ? (g->mixed ? (index == 8 ? 4 : 2) : 0) : 32;
    for (unsigned band = 1; band < longs; band++)
    {
        int32_t* x = g->lines + band * 18;
        for (int i = 0; i < 8; i++)
        {
            int32_t a = x[-1 - i], b = x[i];
            x[-1 - i] = clamp32(((int64_t)a * cs[i] - (int64_t)b * ca[i]) >> 20);
            x[i] = clamp32(((int64_t)b * cs[i] + (int64_t)a * ca[i]) >> 20);
        }
    }
    for (unsigned k = 0; k < 32; k++)
    {
        int32_t temp[36] = {0};
        int32_t* x = g->lines + 18 * k;
        int active = 0;
        for (int i = 0; i < 18; i++)
        {
            active |= x[i];
        }
        if (active)
        {
            transform(x, temp, g->type == 2 && k < longs ? 0 : g->type);
        }
        for (int i = 0; i < 18; i++)
        {
            int64_t v = (int64_t)f->overlap[18 * k + i] + temp[i];
            x[i] = clamp32((k & i & 1) ? -v : v);
            f->overlap[18 * k + i] = temp[i + 18];
        }
    }
    synthesize(f, g->lines, out);
}

static unsigned side_length(const mp_header* h)
{
    return h->version == 1 ? (h->channels == 1 ? 17 : 32) : (h->channels == 1 ? 9 : 17);
}

static unsigned checksum(unsigned value, const byte* p, unsigned n)
{
    while (n--)
    {
        value ^= (unsigned)*p++ << 8;
        for (int i = 0; i < 8; i++)
        {
            value = (value << 1) ^ ((value & 32768) ? 0x8005 : 0);
        }
    }
    return value & 65535;
}

static int unpack(layer3* s, const byte* frame, int16_t* pcm)
{
    mp_header* h = &s->h;
    unsigned size = side_length(h), offset = 4 + 2 * h->crc, bytes = h->size - offset - size;
    int lsf = h->version != 1;
    bits b = {frame + offset, 0, size * 8, 0};
    unsigned back = take(&b, lsf ? 8 : 9);
    unsigned missing = back > s->stored;
    if (!missing)
    {
        memcpy(s->data, s->reservoir + s->stored - back, back);
    }
    memcpy(s->data + back, frame + offset + size, bytes);
    if (bytes >= 512)
    {
        memcpy(s->reservoir, frame + h->size - 512, 512);
        s->stored = 512;
    }
    else
    {
        if (s->stored > 512 - bytes)
        {
            memmove(s->reservoir, s->reservoir + s->stored + bytes - 512, 512 - bytes);
            s->stored = 512 - bytes;
        }
        memcpy(s->reservoir + s->stored, frame + offset + size, bytes);
        s->stored += bytes;
    }
    if (missing || (h->crc && checksum(checksum(65535, frame + 2, 2), frame + 6, size) != be16(frame + 4)))
    {
        return 0;
    }
    take(&b, lsf ? h->channels : h->channels == 1 ? 5 : 3);
    unsigned reuse[2] = {0};
    if (!lsf)
    {
        for (unsigned c = 0; c < h->channels; c++)
        {
            reuse[c] = take(&b, 4);
        }
    }
    memset(s->gr, 0, sizeof s->gr);
    for (int i = 0; i < 2 - lsf; i++)
    {
        for (unsigned c = 0; c < h->channels; c++)
        {
            if (!side(&b, &s->gr[i][c], h))
            {
                return 0;
            }
        }
    }
    unsigned at = 0;
    for (int i = 0; i < 2 - lsf; i++)
    {
        segment parts[40];
        unsigned count = 0;
        for (unsigned c = 0; c < h->channels; c++)
        {
            granule* g = &s->gr[i][c];
            if (at + g->length > (back + bytes) * 8)
            {
                return 0;
            }
            bits data = {s->data, at, at + g->length, 0};
            at += g->length;
            factors(&data, g, &s->gr[0][c], i ? reuse[c] : 0, lsf, c && (h->stereo & 1));
            if (!huffman(&data, g))
            {
                return 0;
            }
            count = reorder(s, g, parts);
        }
        if (h->stereo)
        {
            joint(s, s->gr[i], parts, count);
        }
        for (unsigned c = 0; c < h->channels; c++)
        {
            hybrid(&s->filter[c], &s->gr[i][c], pcm + 1152 * i + c, h->index);
        }
    }
    if (h->channels == 1)
    {
        for (unsigned i = 0; i < h->samples; i++)
        {
            pcm[2 * i + 1] = pcm[2 * i];
        }
    }
    return 1;
}

static int frame_at(media* m, uint64_t pos, mp_header* h)
{
    byte p[4];
    mp_header candidate;
    if (!fetch(m, pos, p, 4) || !mp_parse(p, &candidate) || candidate.rate != m->info.rate
        || candidate.channels != m->info.channels || pos + candidate.size > m->size)
    {
        return 0;
    }
    *h = candidate;
    return 1;
}

/* Finds the frame at or after pos. After a gap two headers in a row must agree. */
static int locate(media* m, uint64_t* pos, mp_header* h)
{
    if (frame_at(m, *pos, h))
    {
        return 1;
    }
    for (unsigned scan = 0; scan < 65536 && *pos + 4 < m->size; scan++)
    {
        mp_header next;
        ++*pos;
        if (frame_at(m, *pos, h) && (*pos + h->size == m->size || frame_at(m, *pos + h->size, &next)))
        {
            return 2;
        }
    }
    return 0;
}

static int decode(media* m)
{
    layer3* s = m->state;
    byte frame[1441];
    int found = locate(m, &m->pos, &s->h);
    if (!found)
    {
        return 0;
    }
    int lost = found == 2;
    if (lost)
    {
        s->stored = 0;
    }
    else
    {
        if (!fetch(m, m->pos, frame, s->h.size))
        {
            return 0;
        }
        m->pos += s->h.size;
        lost = !unpack(s, frame, m->pcm);
    }
    if (lost)
    {
        memset(s->filter, 0, sizeof s->filter);
        memset(m->pcm, 0, s->h.samples * 4);
        /* The first frames after a seek may lack their reservoir. Nobody hears them. */
        m->errors += !m->skip;
    }
    return s->h.samples;
}

/* One step for one block of decode(), a gap included. */
static int step(media* m, uint64_t* pos, mp_header* h)
{
    int found = locate(m, pos, h);
    if (found == 1)
    {
        *pos += h->size;
    }
    return found;
}

static void note(layer3* s, uint64_t number, uint64_t pos)
{
    if (number != (uint64_t)s->entries * s->stride)
    {
        return;
    }
    if (s->entries == ENTRIES)
    {
        /* A long file keeps the same table with half the resolution. */
        for (unsigned i = 0; i < ENTRIES / 2; i++)
        {
            s->index[i] = s->index[2 * i];
        }
        s->entries /= 2;
        s->stride *= 2;
    }
    s->index[s->entries++] = pos;
}

static uint64_t restart(media* m, uint64_t frame)
{
    layer3* s = m->state;
    mp_header h = s->h;
    uint64_t ring[64], target = (frame + s->delay) / h.samples, first = 0, pos = m->start;
    /* These frames rebuild the reservoir, the overlap and the synthesis history. */
    target -= target < 63 ? target : 63;
    if (s->entries)
    {
        first = target / s->stride;
        first = first < s->entries ? first : s->entries - 1;
        pos = s->index[first];
        first *= s->stride;
    }
    while (first < target)
    {
        note(s, first, pos);
        if (!step(m, &pos, &h))
        {
            break;
        }
        first++;
    }
    /* Start as late as the reservoir allows: 511 bytes and two whole frames. */
    uint64_t wanted = (frame + s->delay) / h.samples, last = first;
    ring[0] = pos;
    while (last < wanted && last - first < 63 && step(m, &pos, &h))
    {
        ring[++last - first] = pos;
    }
    uint64_t at = last - first;
    unsigned overhead = 6 + side_length(&h), kept = 0;
    for (unsigned i = 0; at && (i < 2 || kept < 511); i++)
    {
        at--;
        uint64_t size = ring[at + 1] - ring[at];
        kept += i >= 2 && size > overhead && size <= 1441 ? size - overhead : 0;
    }
    m->pos = ring[at];
    s->stored = 0;
    memset(s->filter, 0, sizeof s->filter);
    return frame + s->delay - (first + at) * h.samples;
}

int mp_open(media* m)
{
    layer3* s = m->state = calloc(1, sizeof(layer3));
    byte data[1441];
    if (!s || !fetch(m, m->pos, data, 4) || !mp_parse(data, &s->h) || !fetch(m, m->pos, data, s->h.size))
    {
        return 0;
    }
    s->stride = 128;
    mp_header h = s->h;
    m->info.rate = h.rate;
    m->info.channels = h.channels;
    unsigned pos = 4 + side_length(&h), frames = 0, padding = 0;
    if (pos + 8 <= h.size && (!memcmp(data + pos, "Xing", 4) || !memcmp(data + pos, "Info", 4)))
    {
        unsigned flags = be32(data + pos + 4);
        pos += 8;
        if ((flags & 1) && pos + 4 <= h.size)
        {
            frames = be32(data + pos);
            pos += 4;
        }
        if (flags & 2)
        {
            pos += 4;
        }
        if (flags & 4)
        {
            pos += 100;
        }
        if (flags & 8)
        {
            pos += 4;
        }
        if (pos + 24 <= h.size
            && (!memcmp(data + pos, "LAME", 4) || !memcmp(data + pos, "Lav", 3) || !memcmp(data + pos, "GOGO", 4)))
        {
            unsigned gap = be24(data + pos + 21);
            if ((gap & 4095) >= 529)
            {
                s->delay = (gap >> 12) + 529;
                padding = (gap & 4095) - 529;
            }
        }
        m->pos += h.size;
    }
    m->start = m->pos;
    if (frames > (m->size - m->start) / 24)
    {
        frames = 0;
    }
    if (!frames)
    {
        uint64_t end = m->pos;
        for (note(s, 0, end); frames < (1u << 20) && step(m, &end, &h); note(s, frames, end))
        {
            frames++;
        }
        if (frames == 1u << 20)
        {
            frames = 0;
        }
    }
    if (frames)
    {
        uint64_t total = (uint64_t)frames * h.samples;
        if (total <= s->delay + padding)
        {
            return 0;
        }
        m->info.frames = total - s->delay - padding;
    }
    m->skip = s->delay;
    m->decode = decode;
    m->restart = restart;
    return m->start < m->size;
}
