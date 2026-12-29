#include "internal.h"

int raster_start(raster* r, unsigned w, unsigned h)
{
    if (!w || !h || w > 16384 || h > 16384 || w * h > (64u << 20))
    {
        return 0;
    }
    image* im = r->im;
    im->width = w;
    im->height = h;
    unsigned step = 1;
    while (((w + step - 1) / step) * ((h + step - 1) / step) > IMAGE_PIXEL_LIMIT)
    {
        step *= 2;
    }
    im->step = step;
    im->cols = (w + step - 1) / step;
    im->rows = (h + step - 1) / step;
    unsigned count = im->cols * im->rows;
    im->pixels = calloc(count, sizeof(*im->pixels));
    if (step > 1)
    {
        r->sum = calloc(count, sizeof(*r->sum));
    }
    return im->pixels && (step == 1 || r->sum);
}

/* Adam7 and GIF interlacing deliver the samples out of order. At most
 * 8 by 8 samples share a bin, so each channel sum fits in 16 bits. */
void raster_put(raster* r, unsigned x, unsigned y, uint32_t color)
{
    image* im = r->im;
    if (!r->sum)
    {
        im->pixels[y * im->cols + x] = color;
        return;
    }
    uint16_t* bin = r->sum[y / im->step * im->cols + x / im->step];
    for (int i = 0; i < 4; i++, color >>= 8)
    {
        bin[i] += color & 255;
    }
}

void raster_finish(raster* r)
{
    if (!r->sum)
    {
        return;
    }
    image* im = r->im;
    unsigned s = im->step;
    for (unsigned y = 0; y < im->rows; y++)
    {
        unsigned h = im->height - y * s;
        for (unsigned x = 0; x < im->cols; x++)
        {
            unsigned w = im->width - x * s;
            unsigned count = (w < s ? w : s) * (h < s ? h : s);
            unsigned index = y * im->cols + x;
            for (unsigned c = 0; c < 4; c++)
            {
                im->pixels[index] |= ((r->sum[index][c] + count / 2) / count) << (8 * c);
            }
        }
    }
    free(r->sum);
    r->sum = NULL;
}

unsigned image_orientation(const byte* p, size_t n)
{
    if (n < 8)
    {
        return 1;
    }
    int little = !memcmp(p, "II*\0", 4);
    if (!little && memcmp(p, "MM\0*", 4))
    {
        return 1;
    }
    unsigned off = little ? le32(p + 4) : be32(p + 4);
    if (off > n - 2)
    {
        return 1;
    }
    unsigned count = little ? le16(p + off) : be16(p + off);
    for (off += 2; count && n - off >= 12; off += 12, count--)
    {
        const byte* q = p + off;
        if ((little ? le16(q) : be16(q)) == 274 && (little ? le16(q + 2) : be16(q + 2)) == 3
            && (little ? le32(q + 4) : be32(q + 4)) == 1)
        {
            unsigned v = little ? le16(q + 8) : be16(q + 8);
            return v >= 1 && v <= 8 ? v : 1;
        }
    }
    return 1;
}

static int space(byte c)
{
    return c == ' ' || (c >= 9 && c <= 13);
}

static int number(const byte** cursor, const byte* end)
{
    const byte* p = *cursor;
    while (p < end)
    {
        if (space(*p))
        {
            p++;
        }
        else if (*p == '#')
        {
            while (p < end && *p != '\n' && *p != '\r')
            {
                p++;
            }
        }
        else
        {
            break;
        }
    }
    if (p == end || *p < '0' || *p > '9')
    {
        return -1;
    }
    int v = 0;
    while (p < end && *p >= '0' && *p <= '9')
    {
        v = v * 10 + *p++ - '0';
        if (v > 65535)
        {
            return -1;
        }
    }
    *cursor = p;
    return v;
}

static int pnm(raster* r, const byte* p, size_t n)
{
    const byte* end = p + n;
    int binary = p[1] >= '5', channels = (p[1] == '3' || p[1] == '6') ? 3 : 1;
    p += 2;
    int w = number(&p, end), h = number(&p, end), max = number(&p, end);
    if (max < 1 || p == end || !space(*p))
    {
        return 0;
    }
    if (*p++ == '\r' && p < end && *p == '\n')
    {
        p++;
    }
    if (w <= 0 || h <= 0 || (uint64_t)w * h * channels * (1 + (binary && max > 255)) > (size_t)(end - p)
        || !raster_start(r, w, h))
    {
        return 0;
    }
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            unsigned c[3];
            for (int i = 0; i < channels; i++)
            {
                int v;
                if (!binary)
                {
                    v = number(&p, end);
                }
                else if (max > 255)
                {
                    v = be16(p);
                    p += 2;
                }
                else
                {
                    v = *p++;
                }
                if (v < 0 || v > max)
                {
                    return 0;
                }
                c[i] = (v * 255 + max / 2) / max;
            }
            if (channels == 1)
            {
                c[1] = c[2] = c[0];
            }
            raster_put(r, x, y, rgba(c[0], c[1], c[2], 255));
        }
    }
    return 1;
}

static unsigned channel(unsigned pixel, unsigned mask)
{
    if (!mask)
    {
        return 255;
    }
    while (!(mask & 1))
    {
        pixel >>= 1;
        mask >>= 1;
    }
    return ((uint64_t)(pixel & mask) * 255 + mask / 2) / mask;
}

static int bmp(raster* r, const byte* p, size_t n)
{
    if (n < 26)
    {
        return 0;
    }
    unsigned offset = le32(p + 10), header = le32(p + 14);
    int core = header == 12;
    if ((!core && header < 40) || header > n - 14 || offset > n || offset < header + 14)
    {
        return 0;
    }
    unsigned w = core ? le16(p + 18) : le32(p + 18), h = core ? le16(p + 20) : le32(p + 22);
    int top = h > 0x7fffffff;
    if (top)
    {
        h = 0u - h;
    }
    unsigned depth = le16(p + (core ? 24 : 28)), type = core ? 0 : le32(p + 30);
    if (le16(p + (core ? 22 : 26)) != 1
        || (depth != 1 && depth != 4 && depth != 8 && depth != 16 && depth != 24 && depth != 32))
    {
        return 0;
    }
    unsigned stride = ((w * depth + 31) / 32) * 4;
    if (!stride || h > (n - offset) / stride)
    {
        return 0;
    }
    unsigned masks[4] = {0x7c00, 0x3e0, 31, 0};
    if (type)
    {
        if ((type != 3 && type != 6) || (depth != 16 && depth != 32) || offset < 66 || (type == 6 && offset < 70))
        {
            return 0;
        }
        for (unsigned i = 0; i < 3u + (header >= 56 || type == 6); i++)
        {
            masks[i] = le32(p + 54 + i * 4);
        }
    }
    unsigned colors = core ? 0 : le32(p + 46), entry = core ? 3 : 4;
    if (depth <= 8)
    {
        if (!colors)
        {
            colors = 1u << depth;
        }
        if (colors > (offset - 14 - header) / entry)
        {
            return 0;
        }
    }
    if (!raster_start(r, w, h))
    {
        return 0;
    }
    for (unsigned y = 0; y < h; y++)
    {
        const byte* line = p + offset + (top ? y : h - 1 - y) * stride;
        for (unsigned x = 0; x < w; x++)
        {
            const byte* q = line + x * depth / 8;
            uint32_t pixel;
            if (depth == 16 || type)
            {
                unsigned v = depth == 16 ? le16(q) : le32(q);
                pixel = rgba(channel(v, masks[0]), channel(v, masks[1]), channel(v, masks[2]), channel(v, masks[3]));
            }
            else
            {
                if (depth <= 8)
                {
                    unsigned index = (*q >> (8 - depth - x * depth % 8)) & ((1u << depth) - 1);
                    if (index >= colors)
                    {
                        return 0;
                    }
                    q = p + 14 + header + index * entry;
                }
                pixel = rgba(q[2], q[1], q[0], 255);
            }
            raster_put(r, x, y, pixel);
        }
    }
    return 1;
}

void image_free(image* out)
{
    gif_free(out->animation);
    free(out->pixels);
    *out = (image){0};
}

int image_decode(image* out, const void* bytes, size_t n)
{
    *out = (image){.orientation = 1};
    if (!bytes || n > IMAGE_FILE_LIMIT)
    {
        return -1;
    }
    raster r = {.im = out};
    int ok = 0;
    switch (image_probe(bytes, n))
    {
        case IMAGE_PNG:
            ok = read_png(&r, bytes, n);
            break;
        case IMAGE_JPEG:
            ok = read_jpeg(&r, bytes, n);
            break;
        case IMAGE_GIF:
            ok = read_gif(&r, bytes, n);
            break;
        case IMAGE_PNM:
            ok = pnm(&r, bytes, n);
            break;
        case IMAGE_BMP:
            ok = bmp(&r, bytes, n);
            break;
        default:
            break;
    }
    if (!ok)
    {
        free(r.sum);
        image_free(out);
        return -1;
    }
    raster_finish(&r);
    return 0;
}

int image_icon(image* out, const void* bytes, size_t size, unsigned side)
{
    const byte* p = bytes;
    if (!p || size < 33 || image_probe(p, size) != IMAGE_PNG || be32(p + 16) > side || be32(p + 20) > side)
    {
        return -1;
    }
    return image_decode(out, p, size);
}
