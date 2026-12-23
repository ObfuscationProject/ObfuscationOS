/*
 * The frame digest and the evdev numbers the compositor routes. Shared by the
 * compositor, its test clients (apps/wlprobe) and the hosted seat model; only
 * <stdint.h> and <stddef.h>, so musl and host builds include it alike.
 *
 * The digest: 32-bit FNV-1a over the rows of a rectangle, each XRGB8888 pixel
 * masked to 0x00ffffff and fed as four little-endian bytes. The test clients,
 * the compositor and the guest harness (scripts/test_compositor.py) compute
 * the same value, so a pixel that differs anywhere in the rectangle changes it.
 */
#ifndef OK_COMPOSITOR_FRAME_DIGEST_H
#define OK_COMPOSITOR_FRAME_DIGEST_H

#include <stddef.h>
#include <stdint.h>

#define COMP_EV_SYN 0u
#define COMP_EV_KEY 1u
#define COMP_EV_REL 2u
#define COMP_EV_ABS 3u
#define COMP_SYN_REPORT 0u
#define COMP_REL_X 0u
#define COMP_REL_Y 1u
#define COMP_REL_WHEEL 8u
#define COMP_ABS_X 0u
#define COMP_ABS_Y 1u
#define COMP_BTN_MISC 0x100u
#define COMP_BTN_LEFT 0x110u
#define COMP_BTN_DIGI 0x140u /* pen and touch tools: 0x140 to 0x14f */
#define COMP_BTN_TOUCH 0x14au
#define COMP_BTN_WHEEL 0x150u

#define FRAME_DIGEST_INIT 0x811c9dc5u

static inline uint32_t frame_digest_pixel(uint32_t hash, uint32_t pixel)
{
    pixel &= 0x00ffffffu;
    for (int byte = 0; byte < 4; ++byte)
    {
        hash ^= (pixel >> (8 * byte)) & 0xffu;
        hash *= 0x01000193u;
    }
    return hash;
}

static inline uint32_t frame_digest_rect(
    const uint32_t* pixels,
    uint32_t pitch_pixels,
    uint32_t x,
    uint32_t y,
    uint32_t width,
    uint32_t height
)
{
    uint32_t hash = FRAME_DIGEST_INIT;
    for (uint32_t row = 0; row < height; ++row)
    {
        const uint32_t* line = pixels + (size_t)(y + row) * pitch_pixels + x;
        for (uint32_t column = 0; column < width; ++column)
        {
            hash = frame_digest_pixel(hash, line[column]);
        }
    }
    return hash;
}

#endif
