#include "image.h"

#include <string.h>

enum image_type image_probe(const void* bytes, size_t size)
{
    const uint8_t* p = bytes;
    if (size >= 8 && !memcmp(p, "\211PNG\r\n\032\n", 8))
    {
        return IMAGE_PNG;
    }
    if (size >= 3 && !memcmp(p, "\xff\xd8\xff", 3))
    {
        return IMAGE_JPEG;
    }
    if (size >= 6 && (!memcmp(p, "GIF87a", 6) || !memcmp(p, "GIF89a", 6)))
    {
        return IMAGE_GIF;
    }
    if (size >= 18 && !memcmp(p, "BM", 2) && !p[6] && !p[7] && !p[8] && !p[9])
    {
        return IMAGE_BMP;
    }
    /* A size or a comment follows, so that prose starting with "P3 " stays text. */
    if (size >= 4 && p[0] == 'P' && (p[1] == '2' || p[1] == '3' || p[1] == '5' || p[1] == '6'))
    {
        size_t i = 2;
        while (i < size && (p[i] == ' ' || (p[i] >= 9 && p[i] <= 13)))
        {
            i++;
        }
        if (i < size && (p[i] == '#' || (i > 2 && p[i] >= '0' && p[i] <= '9')))
        {
            return IMAGE_PNM;
        }
    }
    return IMAGE_UNKNOWN;
}
