/*
 * The test clients' patterns (apps/wlprobe, apps/wlgrow): four solid quadrants
 * inside a 4-pixel white border. scripts/test_compositor.py and
 * tests/compositor hold the same colours and recompute the digests.
 */
#ifndef OK_WLPROBE_PATTERN_H
#define OK_WLPROBE_PATTERN_H

#include "frame_digest.h"

#include <stdint.h>

enum
{
    PATTERN_A,
    PATTERN_B,
    PATTERN_C,
    PATTERN_D,
    PATTERN_E,
    PATTERN_F,
    PATTERN_COUNT
};

static const uint32_t pattern_quadrants[PATTERN_COUNT][4] = {
    {0x00ff0000u, 0x0000ff00u, 0x000000ffu, 0x00ffff00u}, /* A */
    {0x0000ffffu, 0x00ff00ffu, 0x00808080u, 0x00ff8000u}, /* B */
    {0x00800000u, 0x00008000u, 0x00000080u, 0x00808000u}, /* C */
    {0x00ff8080u, 0x0080ff80u, 0x008080ffu, 0x00ffff80u}, /* D */
    {0x00404040u, 0x00c0c0c0u, 0x00ff00c0u, 0x0000c0ffu}, /* E */
    {0x00a0a000u, 0x0000a0a0u, 0x00a000a0u, 0x00602000u}, /* F */
};

static inline uint32_t pattern_pixel(int pattern, int x, int y, int width, int height)
{
    if (x < 4 || y < 4 || x + 4 >= width || y + 4 >= height)
    {
        return 0x00ffffffu;
    }
    int quadrant = (y < height / 2 ? 0 : 2) + (x < width / 2 ? 0 : 1);
    return pattern_quadrants[pattern][quadrant];
}

static inline void pattern_draw(uint32_t* pixels, int pattern, int width, int height)
{
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            pixels[(long)y * width + x] = pattern_pixel(pattern, x, y, width, height);
        }
    }
}

static inline uint32_t pattern_digest(int pattern, int width, int height)
{
    uint32_t hash = FRAME_DIGEST_INIT;
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            hash = frame_digest_pixel(hash, pattern_pixel(pattern, x, y, width, height));
        }
    }
    return hash;
}

#endif
