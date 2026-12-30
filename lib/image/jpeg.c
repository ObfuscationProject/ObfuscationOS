/* Each scan has its own entropy cursor. Advancing all scans by one MCU
 * row keeps even progressive JPEGs independent of the picture height. */
#include "internal.h"

typedef struct huffman
{
    byte count[16], value[256];
} huffman;

typedef struct scan
{
    const byte *p, *end;
    unsigned bits, left, interval, units, restart, skip;
    unsigned n, id[4], start, stop, high, low;
    int failed, dc[4];
    huffman tables[4][2];
} scan;

typedef struct block
{
    int coeff[64];
    byte samples[64];
} block;

typedef struct plane
{
    unsigned id, h, v, q, stride, cols, rows;
    int level[64];
    unsigned quant[64];
    block* blocks;
} plane;

typedef struct jpeg
{
    plane planes[4];
    huffman tables[2][4];
    unsigned quant[4][64];
    unsigned n, h, v, cols, rows, interval, scans;
    int progressive, adobe;
    scan list[64];
} jpeg;

static const byte zigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static unsigned bits(scan* s, unsigned n)
{
    while (s->left < n)
    {
        if (s->p == s->end)
        {
            s->failed = 1;
            return 0;
        }
        unsigned v = *s->p++;
        if (v == 255 && (s->p == s->end || *s->p++))
        {
            s->failed = 1;
            return 0;
        }
        s->bits = s->bits * 256 + v;
        s->left += 8;
    }
    s->left -= n;
    return (s->bits >> s->left) & ((1u << n) - 1);
}

static unsigned symbol(scan* s, const huffman* t)
{
    unsigned code = 0, index = 0;
    for (unsigned i = 0; i < 16; i++)
    {
        code = 2 * code + bits(s, 1);
        if (code < t->count[i])
        {
            return t->value[index + code];
        }
        code -= t->count[i];
        index += t->count[i];
    }
    s->failed = 1;
    return 0;
}

static int difference(scan* s, unsigned size)
{
    if (!size)
    {
        return 0;
    }
    int v = bits(s, size);
    return v < (1 << (size - 1)) ? v + 1 - (1 << size) : v;
}

static int unit(scan* s)
{
    if (s->interval && s->units == s->interval)
    {
        if (s->p == s->end || *s->p++ != 255)
        {
            return 0;
        }
        while (s->p < s->end && *s->p == 255)
        {
            s->p++;
        }
        if (s->p == s->end || *s->p++ != 208 + (s->restart++ & 7))
        {
            return 0;
        }
        s->left = s->units = s->skip = 0;
        memset(s->dc, 0, sizeof(s->dc));
    }
    s->units++;
    return 1;
}

static void refine(scan* s, int* v, int bit)
{
    if (bits(s, 1) && !(abs(*v) & bit))
    {
        *v += *v < 0 ? -bit : bit;
    }
}

static int coefficients(scan* s, unsigned i, int* b)
{
    unsigned k = s->start;
    int bit = 1 << s->low;
    if (!k)
    {
        if (s->high)
        {
            b[0] |= bits(s, 1) * bit;
        }
        else
        {
            unsigned n = symbol(s, &s->tables[i][0]);
            if (n > 11)
            {
                return 0;
            }
            s->dc[i] += difference(s, n);
            if (s->dc[i] < -2048 || s->dc[i] > 2047)
            {
                return 0;
            }
            b[0] = s->dc[i] * bit;
        }
        k++;
    }
    while (k <= s->stop && !s->skip && !s->failed)
    {
        unsigned v = symbol(s, &s->tables[i][1]), run = v >> 4, n = v & 15;
        if (!n && run != 15)
        {
            s->skip = (1u << run) + bits(s, run);
            break;
        }
        if (n > 10 || (s->high && n > 1))
        {
            return 0;
        }
        int value = difference(s, n) * bit;
        while (k <= s->stop)
        {
            if (b[zigzag[k]])
            {
                refine(s, &b[zigzag[k]], bit);
            }
            else if (!run)
            {
                break;
            }
            else
            {
                run--;
            }
            k++;
        }
        if (k > s->stop)
        {
            return 0;
        }
        b[zigzag[k++]] = value;
    }
    if (s->skip)
    {
        if (s->high)
        {
            for (; k <= s->stop; k++)
            {
                if (b[zigzag[k]])
                {
                    refine(s, &b[zigzag[k]], bit);
                }
            }
        }
        s->skip--;
    }
    return !s->failed;
}

static int scan_row(jpeg* j, scan* s, unsigned row)
{
    if (s->n == 1)
    {
        plane* c = &j->planes[s->id[0]];
        for (unsigned y = 0; y < c->v && row * c->v + y < c->rows; y++)
        {
            for (unsigned x = 0; x < c->cols; x++)
            {
                if (!unit(s) || !coefficients(s, 0, c->blocks[y * c->stride + x].coeff))
                {
                    return 0;
                }
            }
        }
        return 1;
    }
    for (unsigned x = 0; x < j->cols; x++)
    {
        if (!unit(s))
        {
            return 0;
        }
        for (unsigned i = 0; i < s->n; i++)
        {
            plane* c = &j->planes[s->id[i]];
            for (unsigned y = 0; y < c->v; y++)
            {
                for (unsigned a = 0; a < c->h; a++)
                {
                    if (!coefficients(s, i, c->blocks[y * c->stride + x * c->h + a].coeff))
                    {
                        return 0;
                    }
                }
            }
        }
    }
    return 1;
}

static byte clamp(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* cos((2x+1)u*pi/16) in units of 1/1024, with the DC normalization. */
static void transform(block* b, const unsigned* quant)
{
    static const int basis[8][8] = {
        {724, 1004, 946, 851, 724, 569, 392, 200},
        {724, 851, 392, -200, -724, -1004, -946, -569},
        {724, 569, -392, -1004, -724, 200, 946, 851},
        {724, 200, -946, -569, 724, 851, -392, -1004},
        {724, -200, -946, 569, 724, -851, -392, 1004},
        {724, -569, -392, 1004, -724, -200, 946, -851},
        {724, -851, 392, 200, -724, 1004, -946, 569},
        {724, -1004, 946, -851, 724, -569, 392, -200}
    };
    int temp[64];
    unsigned used[8], count = 0;
    for (unsigned y = 0; y < 8; y++)
    {
        int line[8], any = 0;
        for (unsigned u = 0; u < 8; u++)
        {
            /* Far above what 8-bit samples need, and small enough that no sum below overflows. */
            int64_t v = (int64_t)b->coeff[8 * y + u] * quant[8 * y + u];
            line[u] = v < -65535 ? -65535 : v > 65535 ? 65535 : (int)v;
            any |= line[u];
        }
        if (!any)
        {
            continue;
        }
        used[count++] = y;
        for (unsigned x = 0; x < 8; x++)
        {
            int v = 0;
            for (unsigned u = 0; u < 8; u++)
            {
                v += line[u] * basis[x][u];
            }
            temp[8 * y + x] = v;
        }
    }
    for (unsigned y = 0; y < 8; y++)
    {
        for (unsigned x = 0; x < 8; x++)
        {
            int64_t v = 1 << 21;
            for (unsigned i = 0; i < count; i++)
            {
                v += (int64_t)temp[8 * used[i] + x] * basis[y][used[i]];
            }
            v >>= 22;
            b->samples[8 * y + x] = v > 127 ? 255 : v < -128 ? 0 : (int)v + 128;
        }
    }
}

static uint32_t color(const jpeg* j, int* v)
{
    if (j->n == 1)
    {
        return rgba(v[0], v[0], v[0], 255);
    }
    int r = v[0], g = v[1], b = v[2];
    if (j->adobe != 0 && !(j->n == 4 && j->adobe < 0) && j->planes[0].id != 'R')
    {
        int cb = g - 128, cr = b - 128;
        g = clamp(r - ((22554 * cb + 46802 * cr + 32768) >> 16));
        b = clamp(r + ((116130 * cb + 32768) >> 16));
        r = clamp(r + ((91881 * cr + 32768) >> 16));
    }
    if (j->n == 4)
    {
        if (j->adobe != 0)
        {
            r = 255 - r;
            g = 255 - g;
            b = 255 - b;
        }
        int k = j->adobe < 0 ? 255 - v[3] : v[3];
        r = r * k / 255;
        g = g * k / 255;
        b = b * k / 255;
    }
    return rgba(r, g, b, 255);
}

static int render(jpeg* j, raster* r)
{
    for (unsigned i = 0; i < j->n; i++)
    {
        plane* c = &j->planes[i];
        if (c->level[0] < 0)
        {
            return 0;
        }
        c->blocks = calloc(c->stride * c->v, sizeof(block));
        if (!c->blocks)
        {
            return 0;
        }
    }
    for (unsigned row = 0; row < j->rows; row++)
    {
        for (unsigned i = 0; i < j->n; i++)
        {
            plane* c = &j->planes[i];
            memset(c->blocks, 0, c->stride * c->v * sizeof(block));
        }
        for (unsigned i = 0; i < j->scans; i++)
        {
            if (!scan_row(j, &j->list[i], row))
            {
                return 0;
            }
        }
        for (unsigned i = 0; i < j->n; i++)
        {
            plane* c = &j->planes[i];
            for (unsigned k = 0; k < c->stride * c->v; k++)
            {
                transform(&c->blocks[k], c->quant);
            }
        }
        for (unsigned y = 0; y < 8 * j->v && row * 8 * j->v + y < r->im->height; y++)
        {
            for (unsigned x = 0; x < r->im->width; x++)
            {
                int samples[4] = {0};
                for (unsigned i = 0; i < j->n; i++)
                {
                    plane* c = &j->planes[i];
                    unsigned a = x * c->h / j->h, b = y * c->v / j->v;
                    samples[i] = c->blocks[b / 8 * c->stride + a / 8].samples[b % 8 * 8 + a % 8];
                }
                raster_put(r, x, row * 8 * j->v + y, color(j, samples));
            }
        }
    }
    return 1;
}

static int frame(jpeg* j, raster* r, const byte* p, unsigned length, int progressive)
{
    if (j->n || length < 6 || p[0] != 8)
    {
        return 0;
    }
    unsigned n = p[5], w = be16(p + 3), h = be16(p + 1), units = 0;
    if ((n != 1 && n != 3 && n != 4) || length != 6 + 3 * n || !raster_start(r, w, h))
    {
        return 0;
    }
    j->n = n;
    j->progressive = progressive;
    p += 6;
    for (unsigned i = 0; i < n; i++, p += 3)
    {
        plane* c = &j->planes[i];
        c->id = p[0];
        c->h = p[1] >> 4;
        c->v = p[1] & 15;
        c->q = p[2];
        if (!c->h || c->h > 4 || !c->v || c->v > 4 || c->q >= 4)
        {
            return 0;
        }
        if (c->h > j->h)
        {
            j->h = c->h;
        }
        if (c->v > j->v)
        {
            j->v = c->v;
        }
        units += c->h * c->v;
        for (int k = 0; k < 64; k++)
        {
            c->level[k] = -1;
        }
    }
    j->cols = (w + 8 * j->h - 1) / (8 * j->h);
    j->rows = (h + 8 * j->v - 1) / (8 * j->v);
    for (unsigned i = 0; i < n; i++)
    {
        plane* c = &j->planes[i];
        c->stride = j->cols * c->h;
        c->cols = (w * c->h + 8 * j->h - 1) / (8 * j->h);
        c->rows = (h * c->v + 8 * j->v - 1) / (8 * j->v);
    }
    return units <= 10;
}

static int begin_scan(jpeg* j, scan* s, const byte* p, unsigned length)
{
    if (!length || !*p || *p > j->n || length != 4 + 2u * p[0])
    {
        return 0;
    }
    s->n = p[0];
    s->interval = j->interval;
    s->start = p[length - 3];
    s->stop = p[length - 2];
    s->high = p[length - 1] >> 4;
    s->low = p[length - 1] & 15;
    if (s->stop > 63 || s->start > s->stop || s->low > 13 || (s->high && s->high != s->low + 1))
    {
        return 0;
    }
    if (j->progressive ? (s->start ? s->n != 1 : s->stop != 0) : (s->start || s->stop != 63 || s->high || s->low))
    {
        return 0;
    }
    for (unsigned i = 0; i < s->n; i++)
    {
        unsigned id = 0, dc = p[2 * i + 2] >> 4, ac = p[2 * i + 2] & 15;
        while (id < j->n && j->planes[id].id != p[2 * i + 1])
        {
            id++;
        }
        if (id == j->n || dc > 3 || ac > 3)
        {
            return 0;
        }
        plane* c = &j->planes[id];
        if (!j->quant[c->q][0])
        {
            return 0;
        }
        if (!c->quant[0])
        {
            memcpy(c->quant, j->quant[c->q], sizeof(c->quant));
        }
        for (unsigned k = s->start; k <= s->stop; k++)
        {
            if (c->level[k] != (s->high ? (int)s->high : -1))
            {
                return 0;
            }
            c->level[k] = s->low;
        }
        s->id[i] = id;
        s->tables[i][0] = j->tables[0][dc];
        s->tables[i][1] = j->tables[1][ac];
    }
    return 1;
}

static int tables(jpeg* j, const byte* p, unsigned length, int quant)
{
    while (length)
    {
        unsigned kind = *p >> 4, index = *p++ & 15;
        length--;
        if (index > 3 || kind > 1)
        {
            return 0;
        }
        if (quant)
        {
            if (length < 64 * (kind + 1))
            {
                return 0;
            }
            for (int k = 0; k < 64; k++)
            {
                unsigned value = kind ? be16(p) : *p;
                if (!value)
                {
                    return 0;
                }
                j->quant[index][zigzag[k]] = value;
                p += kind + 1;
            }
            length -= 64 * (kind + 1);
        }
        else
        {
            if (length < 16)
            {
                return 0;
            }
            huffman* t = &j->tables[kind][index];
            unsigned count = 0, room = 1;
            for (unsigned k = 0; k < 16; k++)
            {
                if (p[k] >= 2 * room)
                {
                    return 0;
                }
                room = 2 * room - p[k];
                count += p[k];
            }
            if (count > 256 || length < 16 + count)
            {
                return 0;
            }
            memcpy(t->count, p, 16);
            memcpy(t->value, p + 16, count);
            p += 16 + count;
            length -= 16 + count;
        }
    }
    return 1;
}

static int decode(jpeg* j, raster* r, const byte* p, size_t n)
{
    const byte* end = p + n;
    p += 2;
    j->adobe = -1;
    while (p < end)
    {
        if (*p != 255)
        {
            return 0;
        }
        while (p < end && *p == 255)
        {
            p++;
        }
        if (p == end)
        {
            return 0;
        }
        unsigned tag = *p++;
        if (tag == 0xd9)
        {
            return j->scans && render(j, r);
        }
        if (end - p < 2)
        {
            return 0;
        }
        unsigned size = be16(p);
        if (size < 2 || size > (size_t)(end - p))
        {
            return 0;
        }
        const byte* data = p + 2;
        p += size;
        size -= 2;
        switch (tag)
        {
            case 0xc0:
            case 0xc1:
            case 0xc2:
                if (!frame(j, r, data, size, tag == 0xc2))
                {
                    return 0;
                }
                break;
            case 0xdb:
            case 0xc4:
                if (!tables(j, data, size, tag == 0xdb))
                {
                    return 0;
                }
                break;
            case 0xdd:
                if (size != 2)
                {
                    return 0;
                }
                j->interval = be16(data);
                break;
            case 0xe1:
                if (size >= 6 && !memcmp(data, "Exif\0\0", 6))
                {
                    r->im->orientation = image_orientation(data + 6, size - 6);
                }
                break;
            case 0xee:
                if (size >= 12 && !memcmp(data, "Adobe", 5))
                {
                    j->adobe = data[11];
                }
                break;
            case 0xda:
            {
                if (j->scans >= 64)
                {
                    return 0;
                }
                scan* s = &j->list[j->scans++];
                if (!begin_scan(j, s, data, size))
                {
                    return 0;
                }
                s->p = p;
                while (end - p >= 2)
                {
                    if (p[0] != 255)
                    {
                        p++;
                        continue;
                    }
                    if (!p[1] || (p[1] >= 208 && p[1] <= 215))
                    {
                        p += 2;
                        continue;
                    }
                    break;
                }
                s->end = p;
                break;
            }
            default:
                if (tag != 0xfe && (tag < 0xe0 || tag > 0xef))
                {
                    return 0;
                }
        }
    }
    return 0;
}

int read_jpeg(raster* r, const byte* p, size_t n)
{
    jpeg* j = calloc(1, sizeof(*j));
    if (!j)
    {
        return 0;
    }
    int ok = decode(j, r, p, n);
    for (unsigned i = 0; i < 4; i++)
    {
        free(j->planes[i].blocks);
    }
    free(j);
    return ok;
}
