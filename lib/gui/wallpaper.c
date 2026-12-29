/*
 * The wallpapers (docs/design/ART_DIRECTION.md), drawn by code: flat layered
 * mountains, a crescent moon and the seal's watermark, in the theme's
 * colours. The drawing is designed at 1280x800; mountains stretch to the
 * output, the moon and the watermark keep their shape and their distance to
 * the right edge, scaled by the smaller factor.
 */
#include "gui.h"

#include <string.h>

#define DESIGN_WIDTH 1280
#define DESIGN_HEIGHT 800

static const int far_ridge[][2] = {
    {0, 560},
    {140, 470},
    {230, 520},
    {380, 410},
    {520, 500},
    {640, 440},
    {780, 520},
    {900, 430},
    {1060, 510},
    {1180, 450},
    {1280, 490},
};
static const int near_ridge[][2] = {
    {0, 640},
    {180, 560},
    {320, 610},
    {470, 540},
    {650, 620},
    {820, 560},
    {980, 630},
    {1120, 570},
    {1280, 620},
};
#define COUNT(array) ((int)(sizeof(array) / sizeof((array)[0])))

static const char* const names[GUI_WALLPAPERS] = {"mountains", "paper", "plain"};

const char* gui_wallpaper_name(int wallpaper)
{
    return names[wallpaper >= 0 && wallpaper < GUI_WALLPAPERS ? wallpaper : 0];
}

int gui_wallpaper_find(const char* name)
{
    for (int index = 0; name && index < GUI_WALLPAPERS; ++index)
    {
        if (!strcmp(names[index], name))
        {
            return index;
        }
    }
    return -1;
}

int gui_wallpaper_light(int wallpaper)
{
    return wallpaper == GUI_WALLPAPER_PAPER;
}

void gui_seal(gui_canvas* canvas, gui_fontset* bold, int x, int y, int size, const char* text, uint32_t rgb)
{
    /* One or two characters, stacked, each centred on its em box: a CJK em
     * box spans 0.88 above and 0.12 below the baseline. */
    int em = gui_fontset_size(bold), lines = strlen(text) > 3 ? 2 : 1, line = em + em / 12;
    int top = y + (size - (lines * line - em / 12)) / 2;
    for (int index = 0; index < lines; ++index)
    {
        const char* glyph = text + 3 * index;
        size_t length = lines == 2 ? 3 : strlen(text);
        int width = gui_text_width(bold, glyph, length);
        gui_draw_text(canvas, bold, x + (size - width) / 2, top + index * line + em * 88 / 100, glyph, length, rgb);
    }
}

void gui_wallpaper_draw(gui_canvas* canvas, int wallpaper, const gui_font_data* fonts)
{
    const int width = canvas->width, height = canvas->height;
    const int light = gui_wallpaper_light(wallpaper);
    /* The smaller scale factor in 1/1024. */
    int sx = width * 1024 / DESIGN_WIDTH, sy = height * 1024 / DESIGN_HEIGHT, scale = sx < sy ? sx : sy;
    gui_fill(canvas, 0, 0, width, height, light ? OK_THEME_PAPER : OK_THEME_INK);
    if (wallpaper != GUI_WALLPAPER_PLAIN)
    {
        /* The moon: a disc less a disc, up and to the right. On paper a
         * cinnabar sun stands there. */
        int cx = width * GUI_UNIT - 84 * scale / 16, cy = 236 * scale / 16, radius = 50 * scale / 16;
        gui_mask mask;
        int side = 2 * radius / GUI_UNIT + 4;
        int left = (cx - radius) / GUI_UNIT - 1, top = (cy - radius) / GUI_UNIT - 1;
        if (left < canvas->clip_x1 && top < canvas->clip_y1 && left + side > canvas->clip_x0
            && top + side > canvas->clip_y0 && !gui_mask_init(&mask, left, top, side, side))
        {
            gui_mask_disc(&mask, cx, cy, radius, 1);
            if (!light)
            {
                gui_mask_disc(&mask, cx + 20 * scale / 16, cy - 14 * scale / 16, 46 * scale / 16, 0);
            }
            gui_mask_paint(canvas, &mask, light ? OK_THEME_CINNABAR : OK_THEME_GAMBOGE);
            gui_mask_free(&mask);
        }
        gui_ridge(
            canvas,
            far_ridge,
            COUNT(far_ridge),
            DESIGN_WIDTH,
            DESIGN_HEIGHT,
            light ? OK_THEME_AGED : OK_THEME_MOUNTAIN_FAR
        );
        gui_ridge(
            canvas,
            near_ridge,
            COUNT(near_ridge),
            DESIGN_WIDTH,
            DESIGN_HEIGHT,
            light ? OK_THEME_AGED_LINE : OK_THEME_MOUNTAIN_NEAR
        );
    }
    if (!fonts)
    {
        return;
    }
    /* The seal's watermark: an outline with 哄 over 蒙. */
    int size = 120 * scale / 1024, line = 3 * scale / 1024 > 1 ? 3 * scale / 1024 : 1;
    int x = width - (56 + 120) * scale / 1024, y = height - (64 + 120) * scale / 1024;
    uint32_t mark = !light ? OK_THEME_WATERMARK : OK_THEME_AGED;
    uint32_t ground = wallpaper == GUI_WALLPAPER_PLAIN ? OK_THEME_INK
                      : light                          ? OK_THEME_AGED_LINE
                                                       : OK_THEME_MOUNTAIN_NEAR;
    gui_box(canvas, x, y, size, size, 10 * scale / 1024, ground, mark, line);
    gui_fontset* seal = gui_font_data_open(fonts, GUI_FACE_BOLD, 42 * scale / 1024);
    if (seal)
    {
        gui_seal(canvas, seal, x, y, size, "哄蒙", mark);
        gui_fontset_close(seal);
    }
}
