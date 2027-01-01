#include "internal.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

int mp_parse(const byte* p, mp_header* h)
{
    static const unsigned rate[] = {44100, 48000, 32000};
    static const unsigned kbps[][15] = {
        {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}
    };
    unsigned v = p[1] >> 3 & 3, r = p[2] >> 2 & 3, br = p[2] >> 4, mode = p[3] >> 6;
    if (p[0] != 255 || (p[1] & 0xe6) != 0xe2 || v == 1 || r == 3 || !br || br == 15 || (p[3] & 3) == 2)
    {
        return 0;
    }
    h->version = v == 3 ? 1 : v == 2 ? 2 : 25;
    h->index = r + (v == 3 ? 0 : v == 2 ? 3 : 6);
    h->rate = rate[r] >> (h->index / 3);
    h->samples = v == 3 ? 1152 : 576;
    h->size = h->samples * 125 * kbps[v != 3][br] / h->rate + (p[2] >> 1 & 1);
    h->channels = mode == 3 ? 1 : 2;
    h->crc = !(p[1] & 1);
    h->stereo = mode == 1 ? p[3] >> 4 & 3 : 0;
    return 1;
}

unsigned tag_size(const byte* p)
{
    if (memcmp(p, "ID3", 3) || p[3] < 2 || p[3] > 4 || p[4] == 255 || (be32(p + 6) & 0x80808080u))
    {
        return 0;
    }
    return 10 + (p[6] << 21) + (p[7] << 14) + (p[8] << 7) + p[9] + (p[3] == 4 && (p[5] & 16) ? 10 : 0);
}

static unsigned prefix(int fd, byte* p, unsigned n, unsigned pos)
{
    unsigned i = 0;
    while (i < n)
    {
        ssize_t k = pread(fd, p + i, n - i, pos + i);
        if (k < 0 && errno == EINTR)
        {
            continue;
        }
        if (k <= 0)
        {
            break;
        }
        i += k;
    }
    return i;
}

enum media_type media_probe(int fd)
{
    byte p[320];
    unsigned n = prefix(fd, p, sizeof p, 0);
    if (n < 4)
    {
        return MEDIA_UNKNOWN;
    }
    if (n >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WAVE", 4))
    {
        return MEDIA_WAVE;
    }
    if (n >= 35 && !memcmp(p, "OggS", 4) && !p[4] && (p[5] & 2) && p[26] && n >= 34u + p[26]
        && !memcmp(p + 27 + p[26], "\1vorbis", 7))
    {
        return MEDIA_VORBIS;
    }
    unsigned tag = n >= 10 ? tag_size(p) : 0;
    if (tag)
    {
        n = prefix(fd, p, 4, tag);
        if (n < 4)
        {
            return MEDIA_UNKNOWN;
        }
    }
    if (!memcmp(p, "fLaC", 4))
    {
        return MEDIA_FLAC;
    }
    mp_header h, next;
    if (mp_parse(p, &h))
    {
        unsigned more = prefix(fd, p, 4, tag + h.size);
        if (more == 4 && mp_parse(p, &next) && next.rate == h.rate)
        {
            return MEDIA_MP3;
        }
        struct stat st;
        if (!fstat(fd, &st)
            && (st.st_size == tag + h.size || (st.st_size == tag + h.size + 128 && more >= 3 && !memcmp(p, "TAG", 3))))
        {
            return MEDIA_MP3;
        }
    }
    return MEDIA_UNKNOWN;
}
