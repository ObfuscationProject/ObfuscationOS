/* Host tests of apps/compositor/pointer_frame.h: absolute axis scaling and the
 * button queue (scope=model). */
#include "apps/compositor/pointer_frame.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned checks;
#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                            \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

/* The smallest axis value that lands in pixel p, as the guest gate computes it. */
static int32_t value_for(int32_t pixel, uint32_t extent, int64_t span)
{
    return (int32_t)(((int64_t)pixel * span + extent - 1) / extent);
}

static void lost_position(void)
{
    struct comp_pressed pressed = {0};
    struct comp_pointer_frame tablet = {0}, mouse = {0};
    tablet.has_abs[0] = 1;
    tablet.abs[0] = 256;
    comp_input_lost(&pressed, &tablet, 0, NULL, NULL);
    CHECK(!tablet.has_abs[0]);
    CHECK(!comp_frame_accept(&tablet, COMP_EV_ABS, COMP_ABS_Y));
    CHECK(comp_frame_accept(&mouse, COMP_EV_KEY, COMP_BTN_LEFT));
    CHECK(!comp_frame_accept(&tablet, COMP_EV_SYN, 1));
    CHECK(!comp_frame_accept(&tablet, COMP_EV_KEY, COMP_BTN_LEFT));
    CHECK(!comp_frame_accept(&tablet, COMP_EV_SYN, COMP_SYN_REPORT));
    CHECK(comp_frame_accept(&tablet, COMP_EV_ABS, COMP_ABS_X));
    CHECK(comp_frame_accept(&tablet, COMP_EV_KEY, COMP_BTN_LEFT));
    CHECK(comp_frame_accept(&tablet, COMP_EV_SYN, COMP_SYN_REPORT));
}

int main(void)
{
    lost_position();
    const struct comp_abs_axis qemu = {0, 32767};
    static const uint32_t extents[] = {480, 640, 768, 1024, 1080, 1280, 1920};
    for (unsigned index = 0; index < sizeof(extents) / sizeof(extents[0]); ++index)
    {
        uint32_t extent = extents[index];
        CHECK(comp_abs_scale(&qemu, 0, extent) == 0);
        CHECK(comp_abs_scale(&qemu, 32767, extent) / 256 == (int32_t)extent - 1);
        int32_t previous = -1;
        for (int32_t value = 0; value <= 32767; ++value)
        {
            int32_t at = comp_abs_scale(&qemu, value, extent);
            if (at < previous || at >= (int32_t)extent * 256)
            {
                CHECK(!"monotone and inside the output");
            }
            previous = at;
        }
        for (int32_t pixel = 0; pixel < (int32_t)extent; ++pixel)
        {
            if (comp_abs_scale(&qemu, value_for(pixel, extent, 32768), extent) / 256 != pixel)
            {
                CHECK(!"every pixel has an axis value");
            }
        }
        ++checks;
    }
    /* Other ranges: a signed axis, and one coarser than the output. */
    const struct comp_abs_axis centred = {-1000, 999};
    CHECK(comp_abs_scale(&centred, -1000, 800) == 0 && comp_abs_scale(&centred, 0, 800) == 400 * 256);
    const struct comp_abs_axis coarse = {0, 9};
    CHECK(comp_abs_scale(&coarse, 9, 1000) == 900 * 256);
    /* The widest range neither overflows nor leaves the output. */
    CHECK(comp_relative(0, 8388608) == INT32_MAX);
    CHECK(comp_relative(256, INT32_MIN) == INT32_MIN);
    CHECK(comp_wheel(INT32_MAX) == INT32_MIN && comp_wheel(INT32_MIN) == INT32_MAX);
    CHECK(comp_wheel(1) == -2560 && comp_relative(13, -1) == -243);
    const struct comp_abs_axis widest = {INT32_MIN, INT32_MAX};
    CHECK(comp_abs_scale(&widest, INT32_MIN, 8192) == 0);
    CHECK(comp_abs_scale(&widest, 0, 8192) == 4096 * 256);
    CHECK(comp_abs_scale(&widest, INT32_MAX, 8192) == 8192 * 256 - 1);
    /* Positions outside the range are clamped. */
    CHECK(comp_abs_scale(&qemu, -5, 640) == 0 && comp_abs_scale(&qemu, 40000, 640) / 256 == 639);

    struct comp_pointer_frame frame = {0};
    for (unsigned index = 0; index < COMP_FRAME_BUTTONS; ++index)
    {
        CHECK(comp_frame_button(&frame, 0x110u + index, 1));
    }
    CHECK(!comp_frame_button(&frame, 0x110u, 0) && frame.buttons == COMP_FRAME_BUTTONS);
    CHECK(frame.button[7].code == 0x117u && frame.button[7].value == 1);
    printf("pointer frame: %u checks passed\n", checks);
    return 0;
}
