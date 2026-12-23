/*
 * okgui shapes: anti-aliased strokes and discs in integer arithmetic, so a
 * frame is the same on every profile and on the host reference renderer.
 *
 * A mask holds sixteen samples per pixel (4x4) as one bit each; every shape
 * of a drawing is added to the mask, or taken out of it, before the mask is
 * painted once, so strokes that meet do not blend twice. Coordinates are in
 * 1/64 pixel (GUI_UNIT).
 */
#include "gui.h"

#include <stdlib.h>

int gui_mask_init(gui_mask* mask, int x, int y, int width, int height)
{
    mask->x = x;
    mask->y = y;
    mask->width = width;
    mask->height = height;
    mask->samples = width > 0 && height > 0 && width <= GUI_MASK_MAX && height <= GUI_MASK_MAX
                        ? calloc((size_t)width * (size_t)height, sizeof(*mask->samples))
                        : NULL;
    return mask->samples ? 0 : -1;
}

void gui_mask_free(gui_mask* mask)
{
    free(mask->samples);
    mask->samples = NULL;
}

/* A capsule: the points within `radius` of the segment a-b (a disc when the
 * ends are the same). */
struct capsule
{
    int64_t ax, ay, dx, dy, length2;
};

static int within(const struct capsule* c, int64_t x, int64_t y, int64_t radius)
{
    if (radius < 0)
    {
        return 0;
    }
    int64_t px = x - c->ax, py = y - c->ay, along = px * c->dx + py * c->dy;
    if (along <= 0)
    {
        return px * px + py * py <= radius * radius;
    }
    if (along >= c->length2)
    {
        px -= c->dx;
        py -= c->dy;
        return px * px + py * py <= radius * radius;
    }
    int64_t cross = px * c->dy - py * c->dx;
    return cross * cross <= radius * radius * c->length2;
}

/* Half a pixel's diagonal, rounded up: farther from the edge than this, a
 * pixel is all in or all out. */
#define HALF_DIAGONAL 46

static int floor_pixel(int64_t units)
{
    return (int)(units >= 0 ? units / GUI_UNIT : -((-units + GUI_UNIT - 1) / GUI_UNIT));
}

static void add_capsule(gui_mask* mask, int x0, int y0, int x1, int y1, int radius, int set)
{
    if (!mask->samples || radius <= 0)
    {
        return;
    }
    /* Relative to the mask: the products stay inside 64 bits. */
    const int64_t ox = (int64_t)mask->x * GUI_UNIT, oy = (int64_t)mask->y * GUI_UNIT;
    struct capsule c = {x0 - ox, y0 - oy, (int64_t)x1 - x0, (int64_t)y1 - y0, 0};
    c.length2 = c.dx * c.dx + c.dy * c.dy;
    int left = floor_pixel((c.dx < 0 ? c.ax + c.dx : c.ax) - radius);
    int right = floor_pixel((c.dx > 0 ? c.ax + c.dx : c.ax) + radius);
    int top = floor_pixel((c.dy < 0 ? c.ay + c.dy : c.ay) - radius);
    int bottom = floor_pixel((c.dy > 0 ? c.ay + c.dy : c.ay) + radius);
    if (left < 0)
    {
        left = 0;
    }
    if (top < 0)
    {
        top = 0;
    }
    if (right >= mask->width)
    {
        right = mask->width - 1;
    }
    if (bottom >= mask->height)
    {
        bottom = mask->height - 1;
    }
    for (int row = top; row <= bottom; ++row)
    {
        for (int column = left; column <= right; ++column)
        {
            int64_t px = (int64_t)column * GUI_UNIT, py = (int64_t)row * GUI_UNIT;
            const int64_t half = GUI_UNIT / 2;
            unsigned bits = 0;
            if (within(&c, px + half, py + half, radius - HALF_DIAGONAL))
            {
                bits = 0xffffu;
            }
            else if (within(&c, px + half, py + half, radius + HALF_DIAGONAL))
            {
                for (int sample = 0; sample < 16; ++sample)
                {
                    if (within(&c, px + 8 + 16 * (sample & 3), py + 8 + 16 * (sample >> 2), radius))
                    {
                        bits |= 1u << sample;
                    }
                }
            }
            uint16_t* cell = &mask->samples[(size_t)row * (size_t)mask->width + (size_t)column];
            *cell = (uint16_t)(set ? *cell | bits : *cell & ~bits);
        }
    }
}

void gui_mask_segment(gui_mask* mask, int x0, int y0, int x1, int y1, int radius)
{
    add_capsule(mask, x0, y0, x1, y1, radius, 1);
}

void gui_mask_disc(gui_mask* mask, int x, int y, int radius, int set)
{
    add_capsule(mask, x, y, x, y, radius, set);
}

void gui_mask_paint(gui_canvas* canvas, const gui_mask* mask, uint32_t rgb)
{
    uint8_t line[GUI_MASK_MAX];
    if (!mask->samples)
    {
        return;
    }
    for (int row = 0; row < mask->height; ++row)
    {
        for (int column = 0; column < mask->width; ++column)
        {
            unsigned bits = mask->samples[(size_t)row * (size_t)mask->width + (size_t)column], count = 0;
            for (; bits; bits &= bits - 1)
            {
                ++count;
            }
            line[column] = (uint8_t)(count * 255u / 16u);
        }
        gui_blend_mask(canvas, mask->x, mask->y + row, line, mask->width, 1, mask->width, rgb);
    }
}

void gui_disc(gui_canvas* canvas, int x, int y, int radius, uint32_t rgb)
{
    int left = floor_pixel((int64_t)x - radius), top = floor_pixel((int64_t)y - radius);
    int size = 2 * radius / GUI_UNIT + 2;
    gui_mask mask;
    if (gui_mask_init(&mask, left, top, size, size))
    {
        return;
    }
    gui_mask_disc(&mask, x, y, radius, 1);
    gui_mask_paint(canvas, &mask, rgb);
    gui_mask_free(&mask);
}

void gui_ridge(gui_canvas* canvas, const int (*points)[2], int count, int unit_width, int unit_height, uint32_t rgb)
{
    int segment = 0;
    for (int column = canvas->clip_x0; column < canvas->clip_x1; ++column)
    {
        /* The column's centre in design units, 1/256. */
        int64_t at = ((int64_t)column * 2 + 1) * 128 * unit_width / canvas->width;
        while (segment + 2 < count && at >= (int64_t)points[segment + 1][0] * 256)
        {
            ++segment;
        }
        int64_t x0 = (int64_t)points[segment][0] * 256, x1 = (int64_t)points[segment + 1][0] * 256;
        int64_t y0 = (int64_t)points[segment][1] * 256, y1 = (int64_t)points[segment + 1][1] * 256;
        int64_t y = x1 > x0 ? y0 + (y1 - y0) * (at - x0) / (x1 - x0) : y0;
        int top = (int)(y * canvas->height / unit_height); /* 1/256 pixel */
        uint8_t part = (uint8_t)(255 - (top & 255));
        gui_blend_mask(canvas, column, top >> 8, &part, 1, 1, 1, rgb);
        gui_fill(canvas, column, (top >> 8) + 1, 1, canvas->height, rgb);
    }
}
