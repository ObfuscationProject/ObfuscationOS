#ifndef OK_MEDIA_INTERNAL_H
#define OK_MEDIA_INTERNAL_H
#include "media.h"

#include <stdlib.h>
#include <string.h>
typedef uint8_t byte;

enum
{
    TAG_LIMIT = 4 << 20,
    FRAME_LIMIT = 2 << 20,
    BLOCK = 65535
};

static inline unsigned le16(const byte* p)
{
    return p[0] + 256u * p[1];
}

static inline unsigned le32(const byte* p)
{
    return le16(p) + (le16(p + 2) << 16);
}

static inline unsigned be16(const byte* p)
{
    return p[0] * 256u + p[1];
}

static inline unsigned be24(const byte* p)
{
    return (be16(p) << 8) + p[2];
}

static inline unsigned be32(const byte* p)
{
    return (be16(p) << 16) + be16(p + 2);
}

static inline int16_t clip(int64_t x)
{
    return x > 32767 ? 32767 : x < -32768 ? -32768 : (int16_t)x;
}

static inline int32_t clamp32(int64_t x)
{
    return x > INT32_MAX ? INT32_MAX : x < INT32_MIN ? INT32_MIN : (int32_t)x;
}

static inline int64_t signed_value(uint64_t x, unsigned n)
{
    if (!n)
    {
        return 0;
    }
    uint64_t sign = UINT64_C(1) << (n - 1);
    return (int64_t)(x ^ sign) - (int64_t)sign;
}

typedef struct bits
{
    const byte* p;
    unsigned at, end;
    int bad;
} bits;

static inline unsigned take(bits* b, unsigned n)
{
    if (n > b->end - b->at)
    {
        b->bad = 1;
        return 0;
    }
    unsigned x = 0;
    while (n)
    {
        unsigned avail = 8 - b->at % 8, k = n < avail ? n : avail;
        x = (x << k) | ((b->p[b->at / 8] >> (avail - k)) & ((1u << k) - 1));
        b->at += k;
        n -= k;
    }
    return x;
}

typedef struct mp_header
{
    unsigned rate, channels, version, index, size, samples, crc, stereo;
} mp_header;

int mp_parse(const byte* p, mp_header* h);
unsigned tag_size(const byte* p);

struct media
{
    int fd, audio_only, tried_cover;
    uint64_t size, start, pos, done, skip;
    media_info info;
    unsigned used, count, errors;
    int16_t pcm[BLOCK * 2];
    void* state;
    int (*decode)(media*);
    uint64_t (*restart)(media*, uint64_t);
    struct resampler* converter;
    byte cache[32768];
    uint64_t base;
    unsigned loaded;
};

int fetch(media* m, uint64_t pos, void* dst, size_t size);
void resample_reset(media* m);
int read_tags(media* m);
void wave_info(media* m, const byte* data, unsigned size);
void comments(media* m, byte* p, unsigned size);
void picture(media* m, const byte* p, unsigned size);
int wave_open(media* m);
int flac_open(media* m);
int mp_open(media* m);
int vorbis_open(media* m);
#endif
