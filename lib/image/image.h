#ifndef OK_IMAGE_H
#define OK_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#define IMAGE_FILE_LIMIT (16u << 20)
#define IMAGE_PIXEL_LIMIT (2u << 20)

#ifdef __cplusplus
extern "C"
{
#endif

    enum image_type
    {
        IMAGE_UNKNOWN,
        IMAGE_PNG,
        IMAGE_JPEG,
        IMAGE_GIF,
        IMAGE_BMP,
        IMAGE_PNM
    };

    typedef struct image
    {
        unsigned width, height, orientation;
        unsigned cols, rows, step;
        uint32_t* pixels; /* Premultiplied ARGB, in file orientation. */
        unsigned delay_ms;
        struct gif* animation;
    } image;

    enum image_type image_probe(const void* bytes, size_t size);
    /* The caller keeps the input alive until image_free. Returns zero on success. */
    int image_decode(image* out, const void* bytes, size_t size);
    /* Check the PNG dimensions before allocating a raster. */
    int image_icon(image* out, const void* bytes, size_t size, unsigned side);
    /* Next frame, end, or malformed animation (1, 0, -1). */
    int image_next(image* out);
    void image_free(image* out);
#ifdef __cplusplus
}
#endif

#endif
