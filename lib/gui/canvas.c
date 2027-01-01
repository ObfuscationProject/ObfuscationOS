/* okgui canvases: fills, frames, coverage blending and the frame digest. */
#include "access.h"
#include "gui.h"

void gui_canvas_init(gui_canvas* canvas, uint32_t* pixels, int width, int height, int stride)
{
    canvas->contrast = canvas->reduced_motion = 0;
    canvas->pixels = pixels;
    canvas->width = width;
    canvas->height = height;
    canvas->stride = stride;
    canvas->bounds = (gui_rect){0, 0, width, height};
    gui_canvas_unclip(canvas);
}

void gui_canvas_unclip(gui_canvas* canvas)
{
    canvas->clip_x0 = canvas->bounds.x;
    canvas->clip_y0 = canvas->bounds.y;
    canvas->clip_x1 = canvas->bounds.x + canvas->bounds.width;
    canvas->clip_y1 = canvas->bounds.y + canvas->bounds.height;
}

static int max_int(int a, int b)
{
    return a > b ? a : b;
}

static int min_int(int a, int b)
{
    return a < b ? a : b;
}

void gui_damage_add(gui_damage* damage, int width, int height, gui_rect rect)
{
    int x = max_int(0, rect.x), y = max_int(0, rect.y);
    if (rect.width <= 0 || rect.height <= 0 || x >= width || y >= height)
    {
        return;
    }
    int right = rect.x > width - rect.width ? width : rect.x + rect.width;
    int bottom = rect.y > height - rect.height ? height : rect.y + rect.height;
    if (x >= right || y >= bottom)
    {
        return;
    }
    for (int i = 0; i < damage->count;)
    {
        gui_rect old = damage->rects[i];
        if (old.x > right || old.y > bottom || old.x + old.width < x || old.y + old.height < y)
        {
            ++i;
            continue;
        }
        x = min_int(x, old.x);
        y = min_int(y, old.y);
        right = max_int(right, old.x + old.width);
        bottom = max_int(bottom, old.y + old.height);
        damage->rects[i] = damage->rects[--damage->count];
        i = 0;
    }
    if (damage->count == 16)
    {
        damage->count = 1;
        damage->rects[0] = (gui_rect){0, 0, width, height};
        return;
    }
    damage->rects[damage->count++] = (gui_rect){x, y, right - x, bottom - y};
}

void gui_paint(
    gui_canvas* canvas,
    gui_buffer_age age[2],
    int slot,
    const gui_damage* changed,
    void (*draw)(void*, gui_canvas*),
    void* user
)
{
    for (int i = 0; i < changed->count; ++i)
    {
        for (int b = 0; b < 2; ++b)
        {
            if (age[b].valid)
            {
                gui_damage_add(&age[b].missed, canvas->width, canvas->height, changed->rects[i]);
            }
        }
    }
    gui_paint_buffer(canvas, &age[slot], draw, user);
}

void gui_paint_buffer(gui_canvas* canvas, gui_buffer_age* buffer, void (*draw)(void*, gui_canvas*), void* user)
{
    if (!buffer->valid)
    {
        buffer->valid = 1;
        gui_damage_add(&buffer->missed, canvas->width, canvas->height, canvas->bounds);
    }
    for (int i = 0; i < buffer->missed.count; ++i)
    {
        gui_canvas part = *canvas;
        part.bounds = buffer->missed.rects[i];
        gui_canvas_unclip(&part);
        draw(user, &part);
    }
    buffer->missed.count = 0;
}

void gui_canvas_clip(gui_canvas* canvas, int x, int y, int width, int height)
{
    gui_canvas_unclip(canvas);
    canvas->clip_x0 = max_int(canvas->clip_x0, x);
    canvas->clip_y0 = max_int(canvas->clip_y0, y);
    canvas->clip_x1 = min_int(canvas->clip_x1, x + width);
    canvas->clip_y1 = min_int(canvas->clip_y1, y + height);
    if (canvas->clip_x1 < canvas->clip_x0)
    {
        canvas->clip_x1 = canvas->clip_x0;
    }
    if (canvas->clip_y1 < canvas->clip_y0)
    {
        canvas->clip_y1 = canvas->clip_y0;
    }
}

void gui_fill(gui_canvas* canvas, int x, int y, int width, int height, uint32_t rgb)
{
    if (canvas->contrast)
    {
        rgb = gui_contrast(rgb);
    }
    int x0 = max_int(x, canvas->clip_x0), y0 = max_int(y, canvas->clip_y0);
    int x1 = min_int(x + width, canvas->clip_x1), y1 = min_int(y + height, canvas->clip_y1);
    if (x0 >= x1)
    {
        return;
    }
    rgb &= 0x00ffffffu;
    for (int row = y0; row < y1; ++row)
    {
        uint32_t* line = canvas->pixels + (size_t)row * (size_t)canvas->stride;
        int column = x0;
        for (; column <= x1 - 8; column += 8)
        {
            line[column] = line[column + 1] = line[column + 2] = line[column + 3] = rgb;
            line[column + 4] = line[column + 5] = line[column + 6] = line[column + 7] = rgb;
        }
        for (; column < x1; ++column)
        {
            line[column] = rgb;
        }
    }
}

void gui_frame(gui_canvas* canvas, int x, int y, int width, int height, int thickness, uint32_t rgb)
{
    gui_fill(canvas, x, y, width, thickness, rgb);
    gui_fill(canvas, x, y + height - thickness, width, thickness, rgb);
    gui_fill(canvas, x, y + thickness, thickness, height - 2 * thickness, rgb);
    gui_fill(canvas, x + width - thickness, y + thickness, thickness, height - 2 * thickness, rgb);
}

/* The inset of row `row` (0 at the top edge) of a corner of radius r: the
 * pixel columns left of the quarter circle through pixel centres. */
static int corner_inset(int radius, int row)
{
    if (radius <= 0 || row >= radius)
    {
        return 0;
    }
    /* (2r - 2row - 1)^2 + (2r - 2col - 1)^2 <= (2r)^2, in doubled
     * coordinates: the first column whose centre lies inside the circle. */
    int dy = 2 * radius - 2 * row - 1;
    int inset = 0;
    while (inset < radius)
    {
        int dx = 2 * radius - 2 * inset - 1;
        if (dx * dx + dy * dy <= 4 * radius * radius)
        {
            break;
        }
        ++inset;
    }
    return inset;
}

void gui_fill_round(gui_canvas* canvas, int x, int y, int width, int height, int radius, uint32_t rgb)
{
    if (width <= 0 || height <= 0)
    {
        return;
    }
    if (2 * radius > width)
    {
        radius = width / 2;
    }
    if (2 * radius > height)
    {
        radius = height / 2;
    }
    if (radius < 0)
    {
        radius = 0;
    }
    gui_fill(canvas, x, y + radius, width, height - 2 * radius, rgb);
    for (int row = 0; row < radius; ++row)
    {
        int inset = corner_inset(radius, row);
        gui_fill(canvas, x + inset, y + row, width - 2 * inset, 1, rgb);
        gui_fill(canvas, x + inset, y + height - 1 - row, width - 2 * inset, 1, rgb);
    }
}

void gui_box(
    gui_canvas* canvas,
    int x,
    int y,
    int width,
    int height,
    int radius,
    uint32_t fill,
    uint32_t border,
    int thickness
)
{
    if (thickness > 0)
    {
        gui_fill_round(canvas, x, y, width, height, radius, border);
        int inner = radius - thickness;
        gui_fill_round(
            canvas,
            x + thickness,
            y + thickness,
            width - 2 * thickness,
            height - 2 * thickness,
            inner > 0 ? inner : 0,
            fill
        );
    }
    else
    {
        gui_fill_round(canvas, x, y, width, height, radius, fill);
    }
}

void gui_box_shadow(gui_canvas* canvas, int x, int y, int width, int height, int radius, int offset, uint32_t rgb)
{
    gui_fill_round(canvas, x + offset, y + offset, width, height, radius, rgb);
}

void gui_line(gui_canvas* canvas, int x0, int y0, int x1, int y1, int thickness, uint32_t rgb)
{
    /* Bresenham with a square pen: crisp at 45 degrees, no coverage. */
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, error = dx + dy;
    for (;;)
    {
        gui_fill(canvas, x0 - thickness / 2, y0 - thickness / 2, thickness, thickness, rgb);
        if (x0 == x1 && y0 == y1)
        {
            break;
        }
        int twice = 2 * error;
        if (twice >= dy)
        {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx)
        {
            error += dx;
            y0 += sy;
        }
    }
}

static uint32_t blend_channel(uint32_t dst, uint32_t src, uint32_t alpha)
{
    /* Exact integer rounding of dst + (src - dst) * alpha / 255. */
    uint32_t value = dst * (255u - alpha) + src * alpha + 128u;
    return (value + (value >> 8)) >> 8;
}

void gui_blend_mask(
    gui_canvas* canvas,
    int x,
    int y,
    const uint8_t* mask,
    int width,
    int height,
    int pitch,
    uint32_t rgb
)
{
    if (canvas->contrast)
    {
        rgb = gui_contrast(rgb);
    }
    int x0 = max_int(x, canvas->clip_x0), y0 = max_int(y, canvas->clip_y0);
    int x1 = min_int(x + width, canvas->clip_x1), y1 = min_int(y + height, canvas->clip_y1);
    uint32_t rb = rgb & 0xff00ffu, sg = (rgb >> 8) & 0xffu;
    for (int row = y0; row < y1; ++row)
    {
        uint32_t* line = canvas->pixels + (size_t)row * (size_t)canvas->stride;
        const uint8_t* coverage = mask + (size_t)(row - y) * (size_t)pitch;
        for (int column = x0; column < x1; ++column)
        {
            uint32_t alpha = coverage[column - x];
            if (!alpha)
            {
                continue;
            }
            uint32_t dst = line[column];
            if (alpha == 255u)
            {
                line[column] = rgb & 0x00ffffffu;
                continue;
            }
            /* Red and blue fit in separate 16-bit sums, even after
             * rounding: 255*255 + 128 + 254 < 65536. */
            uint32_t pair = (dst & 0xff00ffu) * (255u - alpha) + rb * alpha + 0x800080u;
            pair += (pair >> 8) & 0xff00ffu;
            uint32_t g = blend_channel((dst >> 8) & 0xffu, sg, alpha);
            line[column] = ((pair >> 8) & 0xff00ffu) | (g << 8);
        }
    }
}

uint32_t gui_canvas_digest(const gui_canvas* canvas)
{
    uint32_t hash = 0x811c9dc5u;
    for (int row = 0; row < canvas->height; ++row)
    {
        const uint32_t* line = canvas->pixels + (size_t)row * (size_t)canvas->stride;
        for (int column = 0; column < canvas->width; ++column)
        {
            uint32_t pixel = line[column] & 0x00ffffffu;
            for (int byte = 0; byte < 4; ++byte)
            {
                hash ^= (pixel >> (8 * byte)) & 0xffu;
                hash *= 0x01000193u;
            }
        }
    }
    return hash;
}
