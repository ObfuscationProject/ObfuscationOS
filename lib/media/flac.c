/* RFC 9639, sections 8 and 9. */
#include "internal.h"

typedef struct flac
{
    unsigned block, capacity, offset, available;
    uint64_t base;
    int64_t channels[3][BLOCK];

    struct
    {
        uint64_t pos, frame;
    } index[512];

    unsigned entries;
    uint64_t sample;
    byte data[FRAME_LIMIT];
} flac;

static unsigned crc(const byte* p, unsigned n, unsigned width, unsigned poly)
{
    unsigned sum = 0;
    for (unsigned i = 0; i < n; i++)
    {
        sum ^= (unsigned)p[i] << (width - 8);
        for (int j = 0; j < 8; j++)
        {
            sum = (sum << 1) ^ ((sum >> (width - 1) & 1) ? poly : 0);
        }
    }
    return sum & ((1u << width) - 1);
}

static int64_t number(bits* b, unsigned n)
{
    uint64_t x = 0;
    if (n > 32)
    {
        x = (uint64_t)take(b, 1) << 32;
    }
    return signed_value(x | take(b, n > 32 ? 32 : n), n);
}

static unsigned unary(bits* b)
{
    unsigned n = 0;
    while (!b->bad && !take(b, 1))
    {
        if (++n > (1u << 20))
        {
            b->bad = 1;
        }
    }
    return n;
}

static int residual(bits* b, int64_t* x, unsigned n, unsigned order)
{
    unsigned method = take(b, 2), parts = 1u << take(b, 4);
    if (method > 1 || n % parts || n / parts < order)
    {
        return 0;
    }
    unsigned at = order;
    for (unsigned i = 0; i < parts; i++)
    {
        unsigned rice = take(b, 4 + method), escape = rice == ((16u << method) - 1);
        unsigned width = escape ? take(b, 5) : 0;
        while (at < (i + 1) * (n / parts))
        {
            if (escape)
            {
                x[at] = number(b, width);
            }
            else
            {
                uint64_t u = (uint64_t)unary(b) << rice;
                u |= take(b, rice);
                if (u > UINT32_MAX)
                {
                    return 0;
                }
                x[at] = (u & 1) ? -1 - (int64_t)(u >> 1) : (int64_t)(u >> 1);
            }
            if (b->bad)
            {
                return 0;
            }
            at++;
        }
    }
    return 1;
}

static int subframe(bits* b, int64_t* x, unsigned n, unsigned depth)
{
    if (take(b, 1))
    {
        return 0;
    }
    unsigned type = take(b, 6), waste = take(b, 1) ? 1 + unary(b) : 0;
    if (waste >= depth)
    {
        return 0;
    }
    depth -= waste;
    if (type < 2)
    {
        x[0] = number(b, depth);
        for (unsigned i = 1; i < n; i++)
        {
            x[i] = type ? number(b, depth) : x[0];
        }
    }
    else
    {
        static const int fixed[5][4] = {{0}, {1}, {2, -1}, {3, -3, 1}, {4, -6, 4, -1}};
        if (type < 8 || (type > 12 && type < 32))
        {
            return 0;
        }
        unsigned order = type < 32 ? type - 8 : type - 31;
        if (order > n)
        {
            return 0;
        }
        for (unsigned i = 0; i < order; i++)
        {
            x[i] = number(b, depth);
        }
        int coeff[32], shift = 0;
        if (type < 32)
        {
            memcpy(coeff, fixed[order], sizeof fixed[0]);
        }
        else
        {
            unsigned width = take(b, 4) + 1;
            shift = number(b, 5);
            if (width == 16 || shift < 0)
            {
                return 0;
            }
            for (unsigned i = 0; i < order; i++)
            {
                coeff[i] = number(b, width);
            }
        }
        if (!residual(b, x, n, order))
        {
            return 0;
        }
        int64_t limit = INT64_C(1) << (depth - 1);
        for (unsigned i = order; i < n; i++)
        {
            int64_t prediction = 0;
            for (unsigned j = 0; j < order; j++)
            {
                prediction += coeff[j] * x[i - j - 1];
            }
            x[i] += prediction >> shift;
            if (x[i] < -limit || x[i] >= limit)
            {
                return 0;
            }
        }
    }
    if (waste)
    {
        for (unsigned i = 0; i < n; i++)
        {
            x[i] *= INT64_C(1) << waste;
        }
    }
    return !b->bad;
}

static unsigned header(media* m, bits* b, unsigned* assignment)
{
    static const unsigned depth[] = {0, 8, 12, 0, 16, 20, 24, 32};
    static const unsigned rates[] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
    if (take(b, 15) != 0x7ffc)
    {
        return 0;
    }
    unsigned variable = take(b, 1), block = take(b, 4), rate = take(b, 4), mode = take(b, 4), width = take(b, 3);
    if (take(b, 1) || !block || rate == 15 || mode > 10 || (mode < 8 ? mode + 1 : 2) != m->info.channels
        || (width && depth[width] != m->info.bits))
    {
        return 0;
    }
    unsigned code = take(b, 8), length = 0;
    uint64_t number = code;
    while (code & 128)
    {
        length++;
        code <<= 1;
    }
    if (length == 1 || length > 6 + variable)
    {
        return 0;
    }
    number &= 127u >> length;
    for (unsigned i = 1; i < length; i++)
    {
        unsigned part = take(b, 8);
        number = (number << 6) | (part & 63);
        if ((part & 192) != 128)
        {
            return 0;
        }
    }
    unsigned n = block == 1  ? 192
                 : block < 6 ? 576u << (block - 2)
                 : block < 8 ? take(b, block == 6 ? 8 : 16) + 1
                             : 256u << (block - 8);
    unsigned hz = rate < 12 ? rates[rate] : rate == 12 ? 1000 * take(b, 8) : take(b, 16) * (rate == 14 ? 10 : 1);
    take(b, 8);
    flac* f = m->state;
    if (b->bad || (rate && hz != m->info.rate) || n > f->block || crc(b->p, b->at / 8, 8, 7))
    {
        return 0;
    }
    f->sample = variable ? number : number * f->block;
    *assignment = mode;
    return n;
}

static int unpack(media* m, bits* b, unsigned mode, unsigned n)
{
    flac* f = m->state;
    for (unsigned c = 0; c < m->info.channels; c++)
    {
        unsigned extra = mode == 9 ? !c : mode >= 8 && c;
        if (!subframe(b, f->channels[c < 2 ? c : 2], n, m->info.bits + extra))
        {
            return 0;
        }
    }
    if (take(b, (8 - b->at % 8) % 8))
    {
        return 0;
    }
    take(b, 16);
    if (b->bad || crc(b->p, b->at / 8, 16, 0x8005))
    {
        return 0;
    }
    int64_t scale = INT64_C(1) << (32 - m->info.bits);
    for (unsigned i = 0; i < n; i++)
    {
        int64_t l = f->channels[0][i], r = m->info.channels == 1 ? l : f->channels[1][i];
        if (mode == 8)
        {
            r = l - r;
        }
        if (mode == 9)
        {
            l += r;
        }
        if (mode == 10)
        {
            l += (r + 1) >> 1;
            r = l - r;
        }
        m->pcm[2 * i] = clip(l * scale >> 16);
        m->pcm[2 * i + 1] = clip(r * scale >> 16);
    }
    return 1;
}

static int refill(media* m)
{
    flac* f = m->state;
    if (m->pos >= m->size)
    {
        return 0;
    }
    if (m->pos >= f->base && m->pos < f->base + f->available)
    {
        f->offset = m->pos - f->base;
        if (f->available - f->offset >= f->capacity || f->base + f->available == m->size)
        {
            return 1;
        }
        f->available -= f->offset;
        memmove(f->data, f->data + f->offset, f->available);
    }
    else
    {
        f->available = 0;
    }
    f->offset = 0;
    f->base = m->pos;
    unsigned target = f->capacity * 2;
    if (target > FRAME_LIMIT)
    {
        target = FRAME_LIMIT;
    }
    if (target > m->size - m->pos)
    {
        target = m->size - m->pos;
    }
    if (!fetch(m, m->pos + f->available, f->data + f->available, target - f->available))
    {
        return 0;
    }
    f->available = target;
    return 1;
}

static int decode(media* m)
{
    flac* f = m->state;
    unsigned lost = 0;
    for (unsigned scan = 0; scan < FRAME_LIMIT && refill(m); scan++)
    {
        bits b = {f->data + f->offset, 0, (f->available - f->offset) * 8, 0};
        unsigned mode, n = header(m, &b, &mode);
        if (n && scan)
        {
            unsigned silent = lost ? lost : f->block;
            memset(m->pcm, 0, silent * 4);
            m->errors++;
            return silent;
        }
        if (n && unpack(m, &b, mode, n))
        {
            if (!m->skip && f->entries < 512
                && (!f->entries || m->done > f->index[f->entries - 1].frame + 5 * m->info.rate))
            {
                f->index[f->entries].frame = m->done;
                f->index[f->entries++].pos = m->pos;
            }
            m->pos += b.at / 8;
            return n;
        }
        if (n)
        {
            lost = n;
        }
        m->pos++;
    }
    if (lost)
    {
        m->errors++;
        memset(m->pcm, 0, lost * 4);
    }
    return lost;
}

static uint64_t restart(media* m, uint64_t frame)
{
    flac* f = m->state;
    uint64_t best = 0, base = m->start;
    for (unsigned i = f->entries; i; i--)
    {
        if (f->index[i - 1].frame <= frame)
        {
            base = f->index[i - 1].pos;
            best = f->index[i - 1].frame;
            break;
        }
    }
    uint64_t high = m->size;
    for (unsigned iteration = 0; iteration < 24 && frame - best > f->block * 2 && high - base > 64; iteration++)
    {
        uint64_t mid = base + (high - base) / 2;
        int found = 0;
        for (uint64_t pos = mid; pos + 16 <= high && pos - mid < FRAME_LIMIT; pos++)
        {
            byte p[16];
            if (!fetch(m, pos, p, 2))
            {
                break;
            }
            if (p[0] != 255 || (p[1] & 254) != 248 || !fetch(m, pos, p, sizeof p))
            {
                continue;
            }
            bits b = {p, 0, 128, 0};
            unsigned mode;
            if (!header(m, &b, &mode))
            {
                continue;
            }
            if (f->sample > best && f->sample <= frame)
            {
                base = pos;
                best = f->sample;
                found = 1;
            }
            break;
        }
        if (!found)
        {
            high = mid;
        }
    }
    m->pos = base;
    return frame - best;
}

int flac_open(media* m)
{
    flac* f = m->state = calloc(1, sizeof(flac));
    if (!f)
    {
        return 0;
    }
    m->pos += 4;
    unsigned budget = TAG_LIMIT;
    for (unsigned i = 0; i < 4096; i++)
    {
        byte p[34];
        if (!fetch(m, m->pos, p, 4))
        {
            return 0;
        }
        unsigned type = p[0] & 127, last = p[0] & 128, n = be24(p + 1);
        m->pos += 4;
        if (n > m->size - m->pos)
        {
            return 0;
        }
        if (!i)
        {
            if (type || n != 34 || !fetch(m, m->pos, p, n))
            {
                return 0;
            }
            f->block = be16(p + 2);
            m->info.rate = be24(p + 10) >> 4;
            m->info.channels = 1 + ((p[12] >> 1) & 7);
            m->info.bits = 1 + ((be16(p + 12) >> 4) & 31);
            m->info.frames = ((uint64_t)(p[13] & 15) << 32) | be32(p + 14);
            if (f->block < 16 || m->info.bits < 4)
            {
                return 0;
            }
            f->capacity = be24(p + 7);
            if (!f->capacity)
            {
                f->capacity = f->block * m->info.channels * 5 + 4096;
            }
            if (f->capacity > FRAME_LIMIT / 2)
            {
                f->capacity = FRAME_LIMIT / 2;
            }
            if (f->capacity < 4096)
            {
                f->capacity = 4096;
            }
        }
        else if (!m->audio_only && (type == 4 || type == 6) && n <= budget)
        {
            budget -= n;
            byte* data = n > FRAME_LIMIT ? malloc(n) : f->data;
            if (data && fetch(m, m->pos, data, n))
            {
                if (type == 4)
                {
                    comments(m, data, n);
                }
                else
                {
                    picture(m, data, n);
                }
            }
            if (data != f->data)
            {
                free(data);
            }
        }
        m->pos += n;
        if (last)
        {
            m->start = m->pos;
            m->decode = decode;
            m->restart = restart;
            return m->pos < m->size;
        }
    }
    return 0;
}
