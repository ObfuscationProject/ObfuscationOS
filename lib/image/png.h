#ifndef OK_IMAGE_PNG_H
#define OK_IMAGE_PNG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* Native 0xXXRRGGBB words, stride in pixels. Caller frees the PNG. Returns an errno value. */
    int png_encode(const uint32_t* pixels, int width, int height, int stride, unsigned char** data, size_t* size);

#ifdef __cplusplus
}
#endif

#endif
