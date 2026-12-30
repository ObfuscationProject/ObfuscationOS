#include "inflate.h"

typedef struct png
{
    inflater z;
    const byte *palette, *alpha;
    unsigned colors, alphas, type, depth, channels;
} png;

static unsigned crc(const byte* p, size_t n)
{
    unsigned v = 0xffffffff;
    while (n--)
    {
        v ^= *p++;
        for (int i = 0; i < 8; i++)
        {
            v = (v >> 1) ^ ((v & 1) ? 0xedb88320u : 0);
        }
    }
    return ~v;
}

static int sample(png* s, raster* r, const byte* row, unsigned i, unsigned x, unsigned y)
{
    unsigned v[4] = {0}, max = (1u << s->depth) - 1;
    int transparent = s->alpha != NULL;
    for (unsigned c = 0; c < s->channels; c++)
    {
        unsigned bit = (i * s->channels + c) * s->depth;
        const byte* p = row + bit / 8;
        v[c] = s->depth == 16 ? be16(p) : (*p >> (8 - s->depth - bit % 8)) & max;
        if (s->type != 3 && transparent && v[c] != be16(s->alpha + 2 * c))
        {
            transparent = 0;
        }
    }
    uint32_t color;
    if (s->type == 3)
    {
        if (v[0] >= s->colors)
        {
            return 0;
        }
        const byte* p = s->palette + 3 * v[0];
        color = rgba(p[0], p[1], p[2], v[0] < s->alphas ? s->alpha[v[0]] : 255);
    }
    else
    {
        for (unsigned c = 0; c < s->channels; c++)
        {
            v[c] = (v[c] * 255 + max / 2) / max;
        }
        unsigned a = (s->type & 4) ? v[s->channels - 1] : transparent ? 0 : 255;
        if (!(s->type & 2))
        {
            v[1] = v[2] = v[0];
        }
        color = rgba(v[0], v[1], v[2], a);
    }
    raster_put(r, x, y, color);
    return 1;
}

static int paeth(int a, int b, int c)
{
    int da = abs(b - c), db = abs(a - c), dc = abs(a + b - 2 * c);
    return da <= db && da <= dc ? a : db <= dc ? b : c;
}

static int rows(png* s, raster* r, byte* buf, int interlace)
{
    static const byte passes[][4] = {
        {0, 0, 1, 1},
        {0, 0, 8, 8},
        {4, 0, 8, 8},
        {0, 4, 4, 8},
        {2, 0, 4, 4},
        {0, 2, 2, 4},
        {1, 0, 2, 2},
        {0, 1, 1, 2}
    };
    unsigned bits = s->channels * s->depth, bpp = (bits + 7) / 8, w = r->im->width, h = r->im->height;
    for (int pass = interlace; pass <= (interlace ? 7 : 0); pass++)
    {
        const byte* d = passes[pass];
        if (w <= d[0] || h <= d[1])
        {
            continue;
        }
        unsigned count = (w - d[0] + d[2] - 1) / d[2], length = (count * bits + 7) / 8;
        byte *previous = buf, *line = buf + length;
        memset(previous, 0, length);
        for (unsigned y = d[1]; y < h; y += d[3])
        {
            int filter = inflate_byte(&s->z);
            if (filter < 0 || filter > 4)
            {
                return 0;
            }
            for (unsigned i = 0; i < length; i++)
            {
                int value = inflate_byte(&s->z);
                if (value < 0)
                {
                    return 0;
                }
                int a = i < bpp ? 0 : line[i - bpp], b = previous[i], c = i < bpp ? 0 : previous[i - bpp];
                line[i] = value
                          + (filter == 0   ? 0
                             : filter == 1 ? a
                             : filter == 2 ? b
                             : filter == 3 ? (a + b) / 2
                                           : paeth(a, b, c));
            }
            for (unsigned i = 0; i < count; i++)
            {
                if (!sample(s, r, line, i, d[0] + i * d[2], y))
                {
                    return 0;
                }
            }
            byte* tmp = line;
            line = previous;
            previous = tmp;
        }
    }
    return inflate_end(&s->z);
}

static int decode(png* s, raster* r, const byte* p, size_t n)
{
    if (n < 33 || be32(p + 8) != 13 || memcmp(p + 12, "IHDR", 4) || crc(p + 12, 17) != be32(p + 29))
    {
        return 0;
    }
    unsigned w = be32(p + 16), h = be32(p + 20), depth = p[24], type = p[25], interlace = p[28];
    if (p[26] || p[27] || interlace > 1 || (type != 0 && type != 2 && type != 3 && type != 4 && type != 6))
    {
        return 0;
    }
    if (depth != 8 && !(depth == 16 && type != 3)
        && !((type == 0 || type == 3) && (depth == 1 || depth == 2 || depth == 4)))
    {
        return 0;
    }
    s->type = type;
    s->depth = depth;
    s->channels = type == 0 || type == 3 ? 1 : type == 2 ? 3 : type == 4 ? 2 : 4;
    const byte *first = NULL, *last = NULL, *end = p + n;
    for (p += 33; end - p >= 12;)
    {
        unsigned len = be32(p);
        if (len > (size_t)(end - p) - 12 || crc(p + 4, len + 4) != be32(p + 8 + len))
        {
            return 0;
        }
        const byte *tag = p + 4, *data = p + 8;
        if (!memcmp(tag, "IDAT", 4))
        {
            if (last && last != p)
            {
                return 0;
            }
            if (!first)
            {
                first = p;
            }
            last = p + len + 12;
        }
        else if (!memcmp(tag, "PLTE", 4))
        {
            if (!len || len % 3 || len > 768 || first)
            {
                return 0;
            }
            s->palette = data;
            s->colors = len / 3;
        }
        else if (!memcmp(tag, "tRNS", 4))
        {
            if (first || (type & 4) || (type == 3 ? len > s->colors : len != 2 * s->channels))
            {
                return 0;
            }
            s->alpha = data;
            s->alphas = len;
        }
        else if (!memcmp(tag, "eXIf", 4))
        {
            r->im->orientation = image_orientation(data, len);
        }
        else if (!memcmp(tag, "IEND", 4))
        {
            if (len || !first || !inflate_start(&s->z, first, last) || !raster_start(r, w, h))
            {
                return 0;
            }
            byte* buf = malloc(2 * ((w * depth * s->channels + 7) / 8));
            int ok = buf && rows(s, r, buf, interlace);
            free(buf);
            return ok;
        }
        else if (!(tag[0] & 32))
        {
            return 0;
        }
        p += len + 12;
    }
    return 0;
}

int read_png(raster* r, const byte* p, size_t n)
{
    png* s = calloc(1, sizeof(*s));
    int ok = s && decode(s, r, p, n);
    free(s);
    return ok;
}
