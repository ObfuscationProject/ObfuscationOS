/* Pull one filtered byte at a time across previously checked PNG chunks. */
#include "inflate.h"

static unsigned input(inflater* z)
{
    if (z->raw)
    {
        if (z->p == z->end)
        {
            z->failed = 1;
            return 0;
        }
        return *z->p++;
    }
    while (!z->left)
    {
        if (z->end - z->p < 12 || memcmp(z->p + 4, "IDAT", 4))
        {
            z->failed = 1;
            return 0;
        }
        z->left = be32(z->p);
        z->p += 8;
        if (!z->left)
        {
            z->p += 4;
        }
    }
    unsigned v = *z->p++;
    if (!--z->left)
    {
        z->p += 4;
    }
    return v;
}

static unsigned take(inflater* z, unsigned n)
{
    while (z->nbits < n)
    {
        z->bits |= input(z) << z->nbits;
        z->nbits += 8;
    }
    unsigned v = z->bits & ((1u << n) - 1);
    z->bits >>= n;
    z->nbits -= n;
    return v;
}

static int table(codes* t, const byte* lengths, unsigned n)
{
    unsigned offset[16] = {0};
    memset(t->count, 0, sizeof(t->count));
    for (unsigned i = 0; i < n; i++)
    {
        if (lengths[i])
        {
            t->count[lengths[i]]++;
        }
    }
    unsigned room = 1;
    for (unsigned i = 1; i <= 15; i++)
    {
        room *= 2;
        if (room < t->count[i])
        {
            return 0;
        }
        room -= t->count[i];
        offset[i] = offset[i - 1] + t->count[i - 1];
    }
    for (unsigned i = 0; i < n; i++)
    {
        if (lengths[i])
        {
            t->values[offset[lengths[i]]++] = i;
        }
    }
    return 1;
}

static unsigned symbol(inflater* z, const codes* t)
{
    unsigned code = 0, index = 0;
    for (unsigned len = 1; len <= 15; len++)
    {
        code = code * 2 + take(z, 1);
        if (code < t->count[len])
        {
            return t->values[index + code];
        }
        code -= t->count[len];
        index += t->count[len];
    }
    z->failed = 1;
    return 0;
}

static int block(inflater* z)
{
    z->final = take(z, 1);
    unsigned type = take(z, 2);
    z->stored = type == 0;
    if (!type)
    {
        z->bits = z->nbits = 0;
        z->run = take(z, 16);
        return take(z, 16) == (65535 ^ z->run);
    }
    if (type == 3)
    {
        return 0;
    }
    byte sizes[320] = {0};
    unsigned nl = 288, nd = 32;
    if (type == 1)
    {
        for (unsigned i = 0; i < nl; i++)
        {
            sizes[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        }
        memset(sizes + nl, 5, nd);
    }
    else
    {
        static const byte order[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        nl = take(z, 5) + 257;
        nd = take(z, 5) + 1;
        unsigned nc = take(z, 4) + 4;
        for (unsigned i = 0; i < nc; i++)
        {
            sizes[order[i]] = take(z, 3);
        }
        if (nl > 286 || !table(&z->literal, sizes, 19))
        {
            return 0;
        }
        for (unsigned i = 0; i < nl + nd;)
        {
            unsigned v = symbol(z, &z->literal);
            if (v < 16)
            {
                sizes[i++] = v;
                continue;
            }
            if (v == 16 && !i)
            {
                return 0;
            }
            unsigned repeat = v == 16 ? take(z, 2) + 3 : v == 17 ? take(z, 3) + 3 : take(z, 7) + 11;
            if (repeat > nl + nd - i)
            {
                return 0;
            }
            memset(sizes + i, v == 16 ? sizes[i - 1] : 0, repeat);
            i += repeat;
        }
    }
    return sizes[256] && table(&z->literal, sizes, nl) && table(&z->distance, sizes + nl, nd);
}

int inflate_start(inflater* z, const byte* first, const byte* end)
{
    z->p = first;
    z->end = end;
    z->a = 1;
    unsigned cm = input(z), fl = input(z);
    return (cm & 15) == 8 && cm < 128 && !(fl & 32) && (cm * 256 + fl) % 31 == 0 && block(z) && !z->failed;
}

int inflate_raw(inflater* z, const byte* first, size_t length)
{
    memset(z, 0, sizeof(*z));
    z->raw = 1;
    z->p = first;
    z->end = first + length;
    return block(z) && !z->failed;
}

int inflate_byte(inflater* z)
{
    unsigned v;
    for (;;)
    {
        if (z->failed)
        {
            return -1;
        }
        if (z->run)
        {
            z->run--;
            v = z->stored ? input(z) : z->history[(z->total - z->back) & 32767];
            break;
        }
        unsigned code = z->stored ? 256 : symbol(z, &z->literal);
        if (code < 256)
        {
            v = code;
            break;
        }
        if (code == 256)
        {
            if (z->final || !block(z))
            {
                return -1;
            }
            continue;
        }
        if (code > 285)
        {
            return -1;
        }
        unsigned len = code - 257, extra = len < 8 ? 0 : len / 4 - 1;
        z->run = len < 8 ? len + 3 : len == 28 ? 258 : ((4 + len % 4) << extra) + 3 + take(z, extra);
        unsigned d = symbol(z, &z->distance);
        if (d >= 30)
        {
            return -1;
        }
        extra = d < 4 ? 0 : d / 2 - 1;
        z->back = d < 4 ? d + 1 : ((2 + d % 2) << extra) + 1 + take(z, extra);
        if (z->back > z->total)
        {
            return -1;
        }
    }
    if (z->failed)
    {
        return -1;
    }
    z->history[z->total++ & 32767] = v;
    z->a = (z->a + v) % 65521;
    z->b = (z->b + z->a) % 65521;
    return (int)v;
}

int inflate_end(inflater* z)
{
    for (;;)
    {
        if (z->failed || z->run || (!z->stored && symbol(z, &z->literal) != 256))
        {
            return 0;
        }
        if (z->final)
        {
            break;
        }
        if (!block(z))
        {
            return 0;
        }
    }
    if (z->raw)
    {
        return !z->failed && z->p == z->end;
    }
    unsigned adler = 0;
    for (int i = 0; i < 4; i++)
    {
        adler = adler * 256 + input(z);
    }
    return !z->failed && !z->left && adler == (z->b << 16 | z->a);
}
