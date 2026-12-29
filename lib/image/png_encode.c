/* RGB8, Sub filter and one fixed-Huffman block. Flat colours become runs of zero bytes. */
#include "png_encode.h"

#include <errno.h>

#include <stdlib.h>
#include <string.h>

static void big(unsigned char* out, uint32_t word)
{
    for (int i = 3; i >= 0; --i)
    {
        out[i] = (unsigned char)word;
        word >>= 8;
    }
}

static unsigned char* chunk(unsigned char* out, const char* type, size_t length)
{
    big(out, (uint32_t)length);
    memcpy(out + 4, type, 4);
    uint32_t crc = UINT32_MAX;
    for (size_t i = 4; i < 8 + length; ++i)
    {
        crc ^= out[i];
        for (int bit = 0; bit < 8; ++bit)
        {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        }
    }
    big(out + 8 + length, ~crc);
    return out + 12 + length;
}

struct stream
{
    unsigned char* next;
    unsigned pending, bits;
    unsigned a, b;
};

static void put(struct stream* s, unsigned value, unsigned count)
{
    s->pending |= value << s->bits;
    s->bits += count;
    while (s->bits >= 8)
    {
        *s->next++ = (unsigned char)s->pending;
        s->pending >>= 8;
        s->bits -= 8;
    }
}

static void symbol(struct stream* s, unsigned n)
{
    unsigned code = n < 144 ? n + 48 : n < 256 ? n + 256 : n < 280 ? n - 256 : n - 88;
    unsigned bits = n < 144 ? 8 : n < 256 ? 9 : n < 280 ? 7 : 8;
    unsigned reverse = 0;
    for (unsigned i = 0; i < bits; ++i)
    {
        reverse = (reverse << 1) | (code & 1);
        code >>= 1;
    }
    put(s, reverse, bits);
}

static void row(struct stream* s, const unsigned char* bytes, int length)
{
    static const unsigned base[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    for (int i = 0; i < length; ++i)
    {
        s->a = (s->a + bytes[i]) % 65521;
        s->b = (s->b + s->a) % 65521;
    }
    for (int i = 0; i < length;)
    {
        unsigned run = 0;
        if (i)
        {
            while (run < 258 && run < (unsigned)(length - i) && bytes[i + run] == bytes[i - 1])
            {
                ++run;
            }
        }
        if (run < 3)
        {
            symbol(s, bytes[i++]);
            continue;
        }
        unsigned index = 0;
        while (index < 28 && base[index + 1] <= run)
        {
            ++index;
        }
        symbol(s, 257 + index);
        put(s, run - base[index], index < 8 || index == 28 ? 0 : index / 4 - 1);
        put(s, 0, 5); /* distance one */
        i += (int)run;
    }
}

int png_encode(const uint32_t* pixels, int width, int height, int stride, unsigned char** data, size_t* size)
{
    if (!pixels || !data || !size || width < 1 || height < 1 || stride < width)
    {
        return EINVAL;
    }
    if (width > 8192 || height > 8192 || (size_t)stride > SIZE_MAX / sizeof(*pixels) / height)
    {
        return EOVERFLOW;
    }
    int line = 3 * width + 1;
    /* At most nine bits per literal. Every match saves bits. */
    unsigned char* out = malloc(80 + ((size_t)line * height * 9 + 7) / 8);
    unsigned char* scan = malloc(line);
    if (!out || !scan)
    {
        free(scan);
        free(out);
        return ENOMEM;
    }
    memcpy(out, "\211PNG\r\n\032\n", 8);
    big(out + 16, width);
    big(out + 20, height);
    memcpy(out + 24, "\010\002\000\000\000", 5);
    unsigned char* idat = chunk(out + 8, "IHDR", 13);
    idat[8] = 0x78;
    idat[9] = 0x01;
    struct stream s = {.next = idat + 10, .a = 1};
    put(&s, 3, 3);
    scan[0] = 1;
    for (int y = 0; y < height; ++y)
    {
        uint32_t last = 0;
        for (int x = 0; x < width; ++x)
        {
            uint32_t pixel = pixels[(size_t)y * stride + x];
            for (int c = 0; c < 3; ++c)
            {
                int shift = 16 - c * 8;
                scan[1 + x * 3 + c] = (unsigned char)((pixel >> shift) - (last >> shift));
            }
            last = pixel;
        }
        row(&s, scan, line);
    }
    free(scan);
    symbol(&s, 256);
    put(&s, 0, (8 - s.bits) % 8);
    big(s.next, (s.b << 16) | s.a);
    unsigned char* end = chunk(idat, "IDAT", (size_t)(s.next + 4 - (idat + 8)));
    *size = (size_t)(chunk(end, "IEND", 0) - out);
    *data = out;
    return 0;
}
