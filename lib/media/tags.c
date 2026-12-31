#include "internal.h"

#include <strings.h>

static void cover(media* m, const byte* p, unsigned n)
{
    if (!n || n > TAG_LIMIT || m->tried_cover)
    {
        return;
    }
    m->tried_cover = 1;
    image im = {0};
    if (!image_decode(&im, p, n))
    {
        /* An animated cover retains its input. Keep only the first raster. */
        m->info.cover = im;
        if (im.animation)
        {
            size_t size = im.rows * im.cols * sizeof *im.pixels;
            m->info.cover.animation = NULL;
            m->info.cover.pixels = malloc(size);
            if (m->tried_cover)
            {
                memcpy(m->info.cover.pixels, im.pixels, size);
            }
            image_free(&im);
        }
    }
}

void picture(media* m, const byte* p, unsigned n)
{
    if (n < 4)
    {
        return;
    }
    p += 4;
    n -= 4;
    for (int i = 0; i < 2; i++)
    {
        if (n < 4)
        {
            return;
        }
        unsigned k = be32(p);
        if (k > n - 4)
        {
            return;
        }
        p += 4 + k;
        n -= 4 + k;
    }
    if (n >= 20 && be32(p + 16) <= n - 20)
    {
        cover(m, p + 20, be32(p + 16));
    }
}

static void base64_picture(media* m, byte* p, unsigned n, int raw)
{
    unsigned value = 0, bits = 0, used = 0;
    for (unsigned i = 0; i < n && p[i] != '='; i++)
    {
        unsigned c = p[i];
        if (c >= 'A' && c <= 'Z')
        {
            c -= 'A';
        }
        else if (c >= 'a' && c <= 'z')
        {
            c = c - 'a' + 26;
        }
        else if (c >= '0' && c <= '9')
        {
            c = c - '0' + 52;
        }
        else if (c == '+')
        {
            c = 62;
        }
        else if (c == '/')
        {
            c = 63;
        }
        else
        {
            return;
        }
        value = value * 64 + c;
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            p[used++] = value >> bits;
        }
    }
    if (raw)
    {
        cover(m, p, used);
    }
    else
    {
        picture(m, p, used);
    }
}

static void label(char* dst, const byte* p, unsigned n, unsigned enc)
{
    int little = enc == 1 && n >= 2 && le16(p) == 0xfeff;
    if (enc == 1 && n >= 2 && (little || be16(p) == 0xfeff))
    {
        n -= 2;
        p += 2;
    }
    unsigned i = 0;
    while (n && i + 4 < MEDIA_TEXT)
    {
        unsigned c = *p;
        if (enc == 1 || enc == 2)
        {
            if (n < 2)
            {
                break;
            }
            c = little ? le16(p) : be16(p);
            p += 2;
            n -= 2;
            if (c >= 0xd800 && c < 0xe000)
            {
                unsigned lo = n < 2 ? 0 : little ? le16(p) : be16(p);
                if (c >= 0xdc00 || lo < 0xdc00 || lo >= 0xe000)
                {
                    c = 0xfffd;
                }
                else
                {
                    c = 65536 + 1024 * (c - 0xd800) + lo - 0xdc00;
                    p += 2;
                    n -= 2;
                }
            }
        }
        else
        {
            p++;
            n--;
            if (enc == 3 && c >= 128)
            {
                unsigned k = c < 194 || c > 244 ? 0 : c < 224 ? 1 : c < 240 ? 2 : 3;
                if (!k || k > n)
                {
                    break;
                }
                c &= 63 >> k;
                for (unsigned j = 0; j < k; j++)
                {
                    if ((p[j] & 192) != 128)
                    {
                        c = 0;
                        break;
                    }
                    c = c * 64 + (p[j] & 63);
                }
                if (!c || (k == 2 && c < 2048) || (k == 3 && c < 65536) || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff))
                {
                    break;
                }
                n -= k;
                p += k;
            }
        }
        if (!c)
        {
            break;
        }
        /* Keep labels on one line and reject directional overrides from tags and names. */
        if (c == 0x61c || c == 0x200e || c == 0x200f || (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069)
            || c == 0xfeff)
        {
            continue;
        }
        if (c < 32 || (c >= 127 && c < 160) || c == 0x2028 || c == 0x2029)
        {
            c = ' ';
        }
        if (c >= 65536)
        {
            dst[i++] = 240 | (c >> 18);
        }
        if (c >= 2048)
        {
            dst[i++] = (c >= 65536 ? 128 : 224) | ((c >> 12) & 63);
        }
        if (c >= 128)
        {
            dst[i++] = (c >= 2048 ? 128 : 192) | ((c >> 6) & 63);
        }
        dst[i++] = c >= 128 ? (128 | (c & 63)) : c;
    }
    while (i && dst[i - 1] == ' ')
    {
        i--;
    }
    dst[i] = 0;
}

void media_title(char dst[MEDIA_TEXT], const char* filename)
{
    label(dst, (const byte*)filename, strlen(filename), 3);
}

void wave_info(media* m, const byte* p, unsigned n)
{
    if (n < 4 || memcmp(p, "INFO", 4))
    {
        return;
    }
    for (unsigned at = 4; n - at >= 8;)
    {
        const byte* field = p + at;
        unsigned size = le32(field + 4);
        at += 8;
        if (size > n - at)
        {
            return;
        }
        char* dst = !memcmp(field, "INAM", 4)   ? m->info.title
                    : !memcmp(field, "IART", 4) ? m->info.artist
                    : !memcmp(field, "IPRD", 4) ? m->info.album
                                                : NULL;
        if (dst)
        {
            label(dst, p + at, size, 3);
        }
        at += size;
        if (at < n)
        {
            at += size & 1;
        }
    }
}

void comments(media* m, byte* p, unsigned n)
{
    if (m->audio_only)
    {
        return;
    }
    if (n < 8 || le32(p) > n - 8)
    {
        return;
    }
    unsigned k = le32(p) + 4;
    unsigned count = le32(p + k);
    k += 4;
    for (unsigned i = 0; i < count && i < 16384 && n - k >= 4; i++)
    {
        unsigned len = le32(p + k);
        k += 4;
        if (len > n - k)
        {
            return;
        }
        byte* s = p + k;
        k += len;
        if (len >= 6 && !strncasecmp((char*)s, "TITLE=", 6))
        {
            label(m->info.title, s + 6, len - 6, 3);
        }
        else if (len >= 6 && !strncasecmp((char*)s, "ALBUM=", 6))
        {
            label(m->info.album, s + 6, len - 6, 3);
        }
        else if (len >= 7 && !strncasecmp((char*)s, "ARTIST=", 7))
        {
            label(m->info.artist, s + 7, len - 7, 3);
        }
        else if (len >= 23 && !strncasecmp((char*)s, "METADATA_BLOCK_PICTURE=", 23))
        {
            base64_picture(m, s + 23, len - 23, 0);
        }
        else if (len >= 9 && !strncasecmp((char*)s, "COVERART=", 9))
        {
            base64_picture(m, s + 9, len - 9, 1);
        }
    }
}

static unsigned sync_size(const byte* p)
{
    if (be32(p) & 0x80808080u)
    {
        return UINT32_MAX;
    }
    return (p[0] << 21) + (p[1] << 14) + (p[2] << 7) + p[3];
}

static unsigned unsync(byte* p, unsigned n)
{
    unsigned j = 0;
    for (unsigned i = 0; i < n; i++)
    {
        p[j++] = p[i];
        if (p[i] == 255 && i + 1 < n && !p[i + 1])
        {
            i++;
        }
    }
    return j;
}

static void attached(media* m, const byte* p, unsigned n, int old)
{
    unsigned i = old ? 4 : 1, step = (*p == 1 || *p == 2) ? 2 : 1;
    if (!old)
    {
        while (i < n && p[i])
        {
            i++;
        }
        i++;
    }
    i++;
    while (i + step <= n)
    {
        int end = !p[i] && (step == 1 || !p[i + 1]);
        i += step;
        if (end)
        {
            cover(m, p + i, n - i);
            break;
        }
    }
}

static void id3(media* m, byte* p, unsigned n, unsigned v, unsigned flags)
{
    if (v < 4 && (flags & 128))
    {
        n = unsync(p, n);
    }
    unsigned at = 0, header = v == 2 ? 6 : 10;
    if (flags & 64)
    {
        if (v == 2 || n < 4)
        {
            return;
        }
        if (v == 3 && be32(p) > n - 4)
        {
            return;
        }
        at = v == 4 ? sync_size(p) : 4 + be32(p);
    }
    for (unsigned i = 0; i < 16384 && at <= n && n - at >= header; i++)
    {
        byte* f = p + at;
        unsigned len = v == 2 ? be24(f + 3) : v == 3 ? be32(f + 4) : sync_size(f + 4);
        at += header;
        if (!len || len > n - at)
        {
            break;
        }
        byte* s = p + at;
        at += len;
        if ((v == 3 && (f[9] & 224)) || (v == 4 && (f[9] & 76)))
        {
            continue;
        }
        if (v == 4 && ((flags & 128) || (f[9] & 2)))
        {
            len = unsync(s, len);
        }
        if (v == 4 && (f[9] & 1))
        {
            if (len <= 4)
            {
                continue;
            }
            s += 4;
            len -= 4;
        }
        if (!len || *s > 3)
        {
            continue;
        }
        char* dst = NULL;
        if (!(v == 2 ? memcmp(f, "TT2", 3) : memcmp(f, "TIT2", 4)))
        {
            dst = m->info.title;
        }
        if (!(v == 2 ? memcmp(f, "TP1", 3) : memcmp(f, "TPE1", 4)))
        {
            dst = m->info.artist;
        }
        if (!(v == 2 ? memcmp(f, "TAL", 3) : memcmp(f, "TALB", 4)))
        {
            dst = m->info.album;
        }
        if (dst)
        {
            label(dst, s + 1, len - 1, *s);
        }
        else if (!(v == 2 ? memcmp(f, "PIC", 3) : memcmp(f, "APIC", 4)))
        {
            attached(m, s, len, v == 2);
        }
    }
}

int read_tags(media* m)
{
    byte p[128];
    if (m->info.type == MEDIA_MP3 && m->size >= 128 && fetch(m, m->size - 128, p, 128) && !memcmp(p, "TAG", 3))
    {
        label(m->info.title, p + 3, 30, 0);
        label(m->info.artist, p + 33, 30, 0);
        label(m->info.album, p + 63, 30, 0);
        m->size -= 128;
    }
    if (!fetch(m, 0, p, 10))
    {
        return 0;
    }
    unsigned n = tag_size(p);
    if (!n)
    {
        return 1;
    }
    if (n > m->size)
    {
        return 0;
    }
    m->pos = n;
    n = sync_size(p + 6);
    if (m->audio_only || n > TAG_LIMIT)
    {
        return 1; /* The sound plays without its oversized tag. */
    }
    byte* data = malloc(n);
    if (data && fetch(m, 10, data, n))
    {
        id3(m, data, n, p[3], p[5]);
    }
    free(data);
    return 1;
}
