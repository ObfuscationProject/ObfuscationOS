/* okgui canvases: fills, frames, coverage blending and the frame digest. */
#include "gui.h"

void gui_canvas_init(gui_canvas *canvas, uint32_t *pixels, int width, int height, int stride)
{
    canvas->pixels = pixels;
    canvas->width = width;
    canvas->height = height;
    canvas->stride = stride;
    gui_canvas_unclip(canvas);
}

void gui_canvas_unclip(gui_canvas *canvas)
{
    canvas->clip_x0 = 0;
    canvas->clip_y0 = 0;
    canvas->clip_x1 = canvas->width;
    canvas->clip_y1 = canvas->height;
}

static int max_int(int a, int b) { return a > b ? a : b; }
static int min_int(int a, int b) { return a < b ? a : b; }

void gui_canvas_clip(gui_canvas *canvas, int x, int y, int width, int height)
{
    canvas->clip_x0 = max_int(0, x);
    canvas->clip_y0 = max_int(0, y);
    canvas->clip_x1 = min_int(canvas->width, x + width);
    canvas->clip_y1 = min_int(canvas->height, y + height);
    if (canvas->clip_x1 < canvas->clip_x0)
        canvas->clip_x1 = canvas->clip_x0;
    if (canvas->clip_y1 < canvas->clip_y0)
        canvas->clip_y1 = canvas->clip_y0;
}

void gui_fill(gui_canvas *canvas, int x, int y, int width, int height, uint32_t rgb)
{
    int x0 = max_int(x, canvas->clip_x0), y0 = max_int(y, canvas->clip_y0);
    int x1 = min_int(x + width, canvas->clip_x1), y1 = min_int(y + height, canvas->clip_y1);
    rgb &= 0x00ffffffu;
    for (int row = y0; row < y1; ++row) {
        uint32_t *line = canvas->pixels + (size_t)row * (size_t)canvas->stride;
        for (int column = x0; column < x1; ++column)
            line[column] = rgb;
    }
}

void gui_frame(gui_canvas *canvas, int x, int y, int width, int height, int thickness, uint32_t rgb)
{
    gui_fill(canvas, x, y, width, thickness, rgb);
    gui_fill(canvas, x, y + height - thickness, width, thickness, rgb);
    gui_fill(canvas, x, y + thickness, thickness, height - 2 * thickness, rgb);
    gui_fill(canvas, x + width - thickness, y + thickness, thickness, height - 2 * thickness, rgb);
}

static uint32_t blend_channel(uint32_t dst, uint32_t src, uint32_t alpha)
{
    /* Exact integer rounding of dst + (src - dst) * alpha / 255. */
    uint32_t value = dst * (255u - alpha) + src * alpha + 128u;
    return (value + (value >> 8)) >> 8;
}

void gui_blend_mask(gui_canvas *canvas, int x, int y, const uint8_t *mask, int width, int height, int pitch,
                    uint32_t rgb)
{
    int x0 = max_int(x, canvas->clip_x0), y0 = max_int(y, canvas->clip_y0);
    int x1 = min_int(x + width, canvas->clip_x1), y1 = min_int(y + height, canvas->clip_y1);
    uint32_t sr = (rgb >> 16) & 0xffu, sg = (rgb >> 8) & 0xffu, sb = rgb & 0xffu;
    for (int row = y0; row < y1; ++row) {
        uint32_t *line = canvas->pixels + (size_t)row * (size_t)canvas->stride;
        const uint8_t *coverage = mask + (size_t)(row - y) * (size_t)pitch;
        for (int column = x0; column < x1; ++column) {
            uint32_t alpha = coverage[column - x];
            if (!alpha)
                continue;
            uint32_t dst = line[column];
            if (alpha == 255u) {
                line[column] = rgb & 0x00ffffffu;
                continue;
            }
            uint32_t r = blend_channel((dst >> 16) & 0xffu, sr, alpha);
            uint32_t g = blend_channel((dst >> 8) & 0xffu, sg, alpha);
            uint32_t b = blend_channel(dst & 0xffu, sb, alpha);
            line[column] = (r << 16) | (g << 8) | b;
        }
    }
}

uint32_t gui_canvas_digest(const gui_canvas *canvas)
{
    uint32_t hash = 0x811c9dc5u;
    for (int row = 0; row < canvas->height; ++row) {
        const uint32_t *line = canvas->pixels + (size_t)row * (size_t)canvas->stride;
        for (int column = 0; column < canvas->width; ++column) {
            uint32_t pixel = line[column] & 0x00ffffffu;
            for (int byte = 0; byte < 4; ++byte) {
                hash ^= (pixel >> (8 * byte)) & 0xffu;
                hash *= 0x01000193u;
            }
        }
    }
    return hash;
}
