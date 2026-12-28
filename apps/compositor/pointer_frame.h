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

#include "frame_digest.h"

#include <stdint.h>
#include <string.h>

#define COMP_FRAME_BUTTONS 8

/* Only the first device down and the last one up change the merged seat. */
struct comp_pressed
{
    uint8_t owners[768]; /* one bit per input device, indexed by evdev code */
};

static inline int comp_pressed_change(struct comp_pressed* pressed, unsigned device, uint32_t code, int32_t value)
{
    if (device >= 8 || code >= sizeof(pressed->owners) || (value != 0 && value != 1))
    {
        return 0;
    }
    uint8_t bit = (uint8_t)(1u << device);
    uint8_t before = pressed->owners[code];
    pressed->owners[code] = (uint8_t)(value ? before | bit : before & ~bit);
    return (before == 0) != (pressed->owners[code] == 0);
}

static inline int comp_pressed_by(const struct comp_pressed* pressed, unsigned device, uint32_t code)
{
    return device < 8 && code < sizeof(pressed->owners) && (pressed->owners[code] >> device & 1);
}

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
    int32_t abs[2]; /* device units until SYN_REPORT, which may follow a mode change */
    unsigned buttons;

    struct
    {
        uint32_t code;
        int32_t value;
    } button[COMP_FRAME_BUTTONS];
};

/* Clamp before narrowing the device's full signed range to 24.8. */
static inline int32_t comp_saturate(int64_t value)
{
    return value > INT32_MAX ? INT32_MAX : value < INT32_MIN ? INT32_MIN : (int32_t)value;
}

static inline int32_t comp_relative(int32_t start, int32_t delta)
{
    return comp_saturate(start + (int64_t)delta * 256);
}

static inline int32_t comp_wheel(int32_t detents)
{
    return comp_saturate((int64_t)detents * -10 * 256);
}

/* A missing release cannot be reconstructed from the surviving frames. */
static inline void comp_input_lost(
    struct comp_pressed* pressed,
    struct comp_pointer_frame* pending,
    unsigned device,
    void (*release)(void*, uint32_t),
    void* data
)
{
    memset(pending, 0, sizeof(*pending));
    pending->discard = 1;
    for (uint32_t code = 0; code < sizeof(pressed->owners); ++code)
    {
        if (comp_pressed_change(pressed, device, code, 0))
        {
            release(data, code);
        }
    }
}

/* A surviving button may have lost its position earlier in the frame. */
static inline int comp_frame_accept(struct comp_pointer_frame* frame, uint32_t type, uint32_t code)
{
    if (!frame->discard)
    {
        return 1;
    }
    if (type == COMP_EV_SYN && code == COMP_SYN_REPORT)
    {
        frame->discard = 0;
    }
    return 0;
}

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

/* Queues a button; 0 when the frame is full (the caller discards the frame). */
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
