#include "encoding.h"

#include "gb18030.h"
#include "gui.h"

#include <errno.h>

#include <stdlib.h>
#include <string.h>

static unsigned unit(const unsigned char* p, int big)
{
    return p[big] | (p[!big] << 8);
}

static size_t utf16(const unsigned char* p, size_t left, int big, uint32_t* c)
{
    if (left < 2)
    {
        return 0;
    }
    unsigned high = unit(p, big);
    if (high < 0xd800 || high > 0xdfff)
    {
        *c = high;
        return 2;
    }
    if (high >= 0xdc00 || left < 4)
    {
        return 0;
    }
    unsigned low = unit(p + 2, big);
    if (low < 0xdc00 || low >= 0xe000)
    {
        return 0;
    }
    *c = 0x10000 + ((high - 0xd800) << 10) + low - 0xdc00;
    return 4;
}

static size_t gb18030(const unsigned char* p, size_t left, uint32_t* c)
{
    if (*p < 128)
    {
        *c = *p;
        return 1;
    }
    if (*p < 129 || *p > 254 || left < 2)
    {
        return 0;
    }
    unsigned lead = *p - 129, b = p[1];
    if (b >= 64 && b != 127 && b <= 254)
    {
        *c = gb_decode[39420 + lead * 190 + b - 64 - (b > 127)];
        return 2;
    }
    if (b < '0' || b > '9' || left < 4 || p[2] < 129 || p[2] > 254 || p[3] < '0' || p[3] > '9')
    {
        return 0;
    }
    unsigned i = (lead * 10 + b - '0') * 1260 + (p[2] - 129) * 10 + p[3] - '0';
    if (i < 39420)
    {
        *c = gb_decode[i];
    }
    else if (i >= 189000 && i < 189000 + 0x100000)
    {
        *c = 0x10000 + i - 189000;
    }
    else
    {
        return 0;
    }
    return 4;
}

static int valid_utf8(const char* text, size_t length)
{
    for (size_t i = 0; i < length;)
    {
        if ((unsigned char)text[i] < 128)
        {
            if (!text[i++])
            {
                return 0;
            }
            continue;
        }
        uint32_t c;
        size_t n = gui_utf8_next(text + i, length - i, &c);
        if (c == GUI_REPLACEMENT && (n != 3 || memcmp(text + i, "\xef\xbf\xbd", 3)))
        {
            return 0;
        }
        i += n;
    }
    return 1;
}

int gui_decode_document(char** data, size_t* length, size_t limit, enum gui_encoding* encoding, int reload)
{
    const unsigned char* p = (const unsigned char*)*data;
    size_t n = *length;
    if (n > limit)
    {
        return EFBIG;
    }
    enum gui_encoding kind;
    if (n >= 2 && (unit(p, 0) == 0xfeff || unit(p, 0) == 0xfffe))
    {
        kind = p[0] == 0xff ? GUI_UTF16_LE : GUI_UTF16_BE;
    }
    else if (n >= 3 && !memcmp(p, "\xef\xbb\xbf", 3))
    {
        if (!valid_utf8(*data + 3, n - 3))
        {
            return EILSEQ;
        }
        *encoding = GUI_UTF8_BOM;
        memmove(*data, *data + 3, n - 3);
        *length -= 3;
        return 0;
    }
    else if (reload && *encoding == GUI_GB18030)
    {
        kind = GUI_GB18030;
    }
    else if (valid_utf8(*data, n))
    {
        *encoding = GUI_UTF8;
        return 0;
    }
    else if (reload)
    {
        return EILSEQ;
    }
    else
    {
        kind = GUI_GB18030;
    }

    size_t capacity = n > limit / 2 ? limit : n * 2;
    char* out = malloc(capacity + 1);
    if (!out)
    {
        return ENOMEM;
    }
    size_t used = 0;
    for (size_t i = kind == GUI_GB18030 ? 0 : 2; i < n;)
    {
        uint32_t c;
        size_t step = kind == GUI_GB18030 ? gb18030(p + i, n - i, &c) : utf16(p + i, n - i, kind == GUI_UTF16_BE, &c);
        if (!step || !c)
        {
            free(out);
            return EILSEQ;
        }
        char bytes[4];
        size_t count = gui_utf8_encode(c, bytes);
        if (used + count > capacity)
        {
            free(out);
            return EFBIG;
        }
        memcpy(out + used, bytes, count);
        used += count;
        i += step;
    }
    out[used] = 0;
    free(*data);
    *data = out;
    *length = used;
    *encoding = kind;
    return 0;
}

static void put_unit(unsigned char* p, unsigned c, int big)
{
    p[big] = c;
    p[!big] = c >> 8;
}

static size_t put_gb(unsigned char* p, uint32_t c)
{
    if (c < 128)
    {
        *p = c;
        return 1;
    }
    unsigned i = c < 65536 ? gb_encode[c] : 189000 + c - 65536;
    if (c < 65536 && i >= 39420)
    {
        i -= 39420;
        p[0] = 129 + i / 190;
        p[1] = 64 + i % 190 + (i % 190 >= 63);
        return 2;
    }
    p[0] = 129 + i / 12600;
    p[1] = '0' + i / 1260 % 10;
    p[2] = 129 + i / 10 % 126;
    p[3] = '0' + i % 10;
    return 4;
}

int gui_encode_document(
    const char* text,
    size_t length,
    size_t limit,
    enum gui_encoding encoding,
    char** encoded,
    size_t* size
)
{
    *encoded = NULL;
    *size = length;
    if (length > limit)
    {
        return EFBIG;
    }
    if (encoding == GUI_UTF8)
    {
        return 0;
    }
    size_t capacity = length * 2 + 3;
    if (capacity > limit)
    {
        capacity = limit;
    }
    unsigned char* out = malloc(capacity + 4);
    if (!out)
    {
        return ENOMEM;
    }
    int big = encoding == GUI_UTF16_BE;
    size_t used = 0;
    if (encoding == GUI_UTF8_BOM)
    {
        used = length + 3;
        if (used <= limit)
        {
            memcpy(out, "\xef\xbb\xbf", 3);
            memcpy(out + 3, text, length);
        }
    }
    else
    {
        if (encoding != GUI_GB18030)
        {
            put_unit(out, 0xfeff, big);
            used = 2;
        }
        for (size_t i = 0; i < length && used <= capacity;)
        {
            uint32_t c;
            i += gui_utf8_next(text + i, length - i, &c);
            if (encoding == GUI_GB18030)
            {
                used += put_gb(out + used, c);
            }
            else
            {
                if (c >= 65536)
                {
                    c -= 65536;
                    put_unit(out + used, 0xd800 + (c >> 10), big);
                    used += 2;
                    c = 0xdc00 + (c & 1023);
                }
                put_unit(out + used, c, big);
                used += 2;
            }
        }
    }
    if (used > capacity)
    {
        free(out);
        return EFBIG;
    }
    *size = used;
    *encoded = (char*)out;
    return 0;
}
