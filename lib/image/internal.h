#ifndef OK_IMAGE_INTERNAL_H
#define OK_IMAGE_INTERNAL_H
#include "image.h"

#include <stdlib.h>
#include <string.h>

typedef uint8_t byte;

static inline unsigned be16(const byte* p)
{
    return p[0] * 256u + p[1];
}

static inline unsigned be32(const byte* p)
{
    return be16(p) * 65536u + be16(p + 2);
}

static inline unsigned le16(const byte* p)
{
    return p[1] * 256u + p[0];
}

static inline unsigned le32(const byte* p)
{
    return le16(p + 2) * 65536u + le16(p);
}

static inline uint32_t rgba(unsigned r, unsigned g, unsigned b, unsigned a)
{
    return a << 24 | ((r * a + 127) / 255) << 16 | ((g * a + 127) / 255) << 8 | (b * a + 127) / 255;
}

typedef struct raster
{
    image* im;
    uint16_t (*sum)[4];
} raster;

int raster_start(raster* r, unsigned w, unsigned h);
void raster_put(raster* r, unsigned x, unsigned y, uint32_t color);
void raster_finish(raster* r);
unsigned image_orientation(const byte* p, size_t n);
int read_png(raster* r, const byte* p, size_t n);
int read_jpeg(raster* r, const byte* p, size_t n);
int read_gif(raster* r, const byte* p, size_t n);
void gif_free(struct gif* g);
#endif
