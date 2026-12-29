#include "internal.h"

typedef struct gif
{
    const byte *p, *end, *start, *global;
    unsigned colors, disposal, x, y, w, h, loops, played, frames;
    uint32_t* saved;
    uint16_t prefix[4096];
    byte suffix[4096], stack[4096];
    unsigned bits, count, left;
} gif;

void gif_free(struct gif* g)
{
    if (g)
    {
        free(g->saved);
    }
    free(g);
}

static const byte* pull(gif* g, unsigned n)
{
    if (n > (size_t)(g->end - g->p))
    {
        return NULL;
    }
    const byte* p = g->p;
    g->p += n;
    return p;
}

static int skip(gif* g)
{
    while (g->p < g->end)
    {
        unsigned n = *g->p++;
        if (!n)
        {
            return 1;
        }
        if (!pull(g, n))
        {
            break;
        }
    }
    return 0;
}

static int next_code(gif* g, unsigned width)
{
    while (g->count < width)
    {
        if (!g->left)
        {
            if (g->p == g->end || !(g->left = *g->p++) || g->left > (size_t)(g->end - g->p))
            {
                return -1;
            }
        }
        g->bits |= (unsigned)*g->p++ << g->count;
        g->count += 8;
        g->left--;
    }
    unsigned code = g->bits & ((1u << width) - 1);
    g->bits >>= width;
    g->count -= width;
    return code;
}

/* Sample the centre of each reduced cell so that partial frames and
 * disposal always update the same points, even for interlaced GIFs. */
static int selected(unsigned pos, unsigned extent, unsigned step)
{
    unsigned centre = pos / step * step + step / 2;
    return pos == (centre < extent ? centre : extent - 1);
}

static int lzw(gif* g, image* im, const byte* palette, unsigned colors, unsigned transparent, int interlace)
{
    if (g->p == g->end)
    {
        return 0;
    }
    unsigned min = *g->p++;
    if (min < 1 || min > 8)
    {
        return 0;
    }
    unsigned clear = 1u << min, next = clear + 2, width = min + 1, prev = 4096, first = 0;
    unsigned x = 0, y = 0, pass = 0, written = 0;
    g->bits = g->count = g->left = 0;
    for (;;)
    {
        int raw = next_code(g, width);
        if (raw < 0)
        {
            return 0;
        }
        unsigned code = raw;
        if (code == clear)
        {
            next = clear + 2;
            width = min + 1;
            prev = 4096;
            continue;
        }
        if (code == clear + 1)
        {
            return written == g->w * g->h && pull(g, g->left) && skip(g);
        }
        if (code > next || (code == next && prev == 4096))
        {
            return 0;
        }
        unsigned used = 0, cur = code;
        if (code == next)
        {
            g->stack[used++] = first;
            cur = prev;
        }
        while (cur >= clear)
        {
            if (cur >= next || used >= 4095)
            {
                return 0;
            }
            g->stack[used++] = g->suffix[cur];
            cur = g->prefix[cur];
        }
        g->stack[used++] = first = cur;
        if (prev != 4096 && next < 4096)
        {
            g->prefix[next] = prev;
            g->suffix[next++] = first;
            if (next == (1u << width) && width < 12)
            {
                width++;
            }
        }
        prev = code;
        while (used)
        {
            unsigned c = g->stack[--used];
            if (written++ >= g->w * g->h || y >= g->h || c >= colors)
            {
                return 0;
            }
            unsigned a = g->x + x, b = g->y + y;
            if (c != transparent && selected(a, im->width, im->step) && selected(b, im->height, im->step))
            {
                const byte* q = palette + 3 * c;
                im->pixels[b / im->step * im->cols + a / im->step] = rgba(q[0], q[1], q[2], 255);
            }
            if (++x == g->w)
            {
                x = 0;
                if (!interlace)
                {
                    y++;
                }
                else
                {
                    static const byte stride[] = {8, 8, 4, 2}, start[] = {0, 4, 2, 1};
                    y += stride[pass];
                    while (y >= g->h && pass < 3)
                    {
                        y = start[++pass];
                    }
                }
            }
        }
    }
}

static void dispose(gif* g, image* im)
{
    if (g->disposal == 3 && g->saved)
    {
        memcpy(im->pixels, g->saved, im->rows * im->cols * 4);
    }
    if (g->disposal == 2)
    {
        for (unsigned y = g->y; y < g->y + g->h; y++)
        {
            if (selected(y, im->height, im->step))
            {
                for (unsigned x = g->x; x < g->x + g->w; x++)
                {
                    if (selected(x, im->width, im->step))
                    {
                        im->pixels[y / im->step * im->cols + x / im->step] = 0;
                    }
                }
            }
        }
    }
}

int image_next(image* im)
{
    gif* g = im->animation;
    if (!g)
    {
        return 0;
    }
    unsigned transparent = 256, delay = 100, disposal = 0;
    int restarted = 0;
    for (;;)
    {
        /* Many files end without the trailer. Stay on it, a finished picture may be asked again. */
        if (g->p == g->end || *g->p == 0x3b)
        {
            if (restarted || !g->frames)
            {
                return -1;
            }
            /* Repeating a single frame would only burn time. */
            if (g->frames == 1 || (g->loops && ++g->played >= g->loops))
            {
                return 0;
            }
            g->p = g->start;
            g->disposal = g->frames = 0;
            memset(im->pixels, 0, im->rows * im->cols * 4);
            restarted = 1;
            continue;
        }
        unsigned tag = *g->p++;
        if (tag == 0x21)
        {
            if (g->p == g->end)
            {
                return -1;
            }
            unsigned label = *g->p++;
            if (label == 0xf9)
            {
                const byte* p = pull(g, 6);
                if (!p || p[0] != 4 || p[5])
                {
                    return -1;
                }
                transparent = p[1] & 1 ? p[4] : 256;
                disposal = (p[1] >> 2) & 7;
                delay = le16(p + 2) * 10;
            }
            else
            {
                const byte* p = g->p;
                if (label == 255 && g->end - p >= 17 && p[0] == 11
                    && (!memcmp(p + 1, "NETSCAPE2.0", 11) || !memcmp(p + 1, "ANIMEXTS1.0", 11)) && p[12] == 3
                    && p[13] == 1)
                {
                    unsigned repeats = le16(p + 14);
                    g->loops = repeats ? repeats + 1 : 0;
                }
                if (!skip(g))
                {
                    return -1;
                }
            }
            continue;
        }
        if (tag != 0x2c)
        {
            return -1;
        }
        const byte* p = pull(g, 9);
        if (!p)
        {
            return -1;
        }
        dispose(g, im);
        g->x = le16(p);
        g->y = le16(p + 2);
        g->w = le16(p + 4);
        g->h = le16(p + 6);
        if (!g->w || !g->h || g->x + g->w > im->width || g->y + g->h > im->height)
        {
            return -1;
        }
        g->disposal = disposal;
        if (disposal == 3)
        {
            if (!g->saved)
            {
                g->saved = malloc(im->cols * im->rows * 4);
            }
            if (!g->saved)
            {
                return -1;
            }
            memcpy(g->saved, im->pixels, im->cols * im->rows * 4);
        }
        unsigned colors = g->colors;
        const byte* palette = g->global;
        if (p[8] & 128)
        {
            colors = 2u << (p[8] & 7);
            palette = pull(g, 3 * colors);
        }
        if (!palette || !lzw(g, im, palette, colors, transparent, p[8] & 64))
        {
            return -1;
        }
        g->frames++;
        int last = g->p == g->end || *g->p == 0x3b;
        im->delay_ms = last && (g->loops == 1 || g->frames == 1) ? 0 : delay < 20 ? 100 : delay;
        return 1;
    }
}

int read_gif(raster* r, const byte* p, size_t n)
{
    if (n < 13 || !raster_start(r, le16(p + 6), le16(p + 8)))
    {
        return 0;
    }
    free(r->sum);
    r->sum = NULL;
    gif* g = r->im->animation = calloc(1, sizeof(*g));
    if (!g)
    {
        return 0;
    }
    g->loops = 1;
    g->p = p + 13;
    g->end = p + n;
    if (p[10] & 128)
    {
        g->colors = 2u << (p[10] & 7);
        g->global = pull(g, 3 * g->colors);
        if (!g->global)
        {
            return 0;
        }
    }
    g->start = g->p;
    return image_next(r->im) == 1;
}
