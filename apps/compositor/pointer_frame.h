/*
 * One evdev frame of a pointing device (the events up to SYN_REPORT) and the
 * scaling of absolute positions, free of Wayland so the unit test
 * (tests/compositor/pointer_frame_tests.c) can drive it.
 *
 * A frame is applied as a whole at SYN_REPORT: absolute position, relative
 * motion, then the buttons in their order, then the wheel. A device may
 * report a button before the position it was pressed at (USB tablets, and
 * QEMU's virtio-tablet when a test sends both in one batch); applied event by
 * event, that click would land where the pointer was before.
 */
#ifndef OK_COMPOSITOR_POINTER_FRAME_H
#define OK_COMPOSITOR_POINTER_FRAME_H

#include <stdint.h>

#define COMP_FRAME_BUTTONS 8

/* An absolute axis (OK_INPUT_IOC_GET_AXIS); minimum >= maximum: none. */
struct comp_abs_axis
{
    int32_t minimum, maximum;
};

struct comp_pointer_frame
{
    int started, discard;
    int32_t dx, dy, wheel;
    int has_abs[2];
    int32_t abs[2]; /* output coordinates in 24.8 fixed point */
    unsigned buttons;

    struct
    {
        uint32_t code;
        int32_t value;
    } button[COMP_FRAME_BUTTONS];
};

/* Position `value` on an axis as an output coordinate, 24.8 fixed point: the
 * axis' maximum - minimum + 1 positions cover `extent` pixels, so the first
 * is the output's edge and the last lies inside its last pixel. Positions
 * outside the range are clamped to it. */
static inline int32_t comp_abs_scale(const struct comp_abs_axis* axis, int32_t value, uint32_t extent)
{
    int64_t span = (int64_t)axis->maximum - axis->minimum + 1;
    int64_t offset = (int64_t)value - axis->minimum;
    if (offset < 0)
    {
        offset = 0;
    }
    if (offset > span - 1)
    {
        offset = span - 1;
    }
    /* offset < 2^32 and extent * 256 < 2^31 for every output seat0 can
     * drive, so the product stays in an int64_t. */
    int64_t scaled = offset * ((int64_t)extent * 256) / span;
    return (int32_t)scaled;
}

/* Queues a button; 0 when the frame is full (the caller applies it first). */
static inline int comp_frame_button(struct comp_pointer_frame* frame, uint32_t code, int32_t value)
{
    if (frame->buttons == COMP_FRAME_BUTTONS)
    {
        return 0;
    }
    frame->button[frame->buttons].code = code;
    frame->button[frame->buttons].value = value;
    ++frame->buttons;
    return 1;
}

#endif
