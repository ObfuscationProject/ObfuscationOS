#include "../../apps/gui/local_clock.h"
#include "../../apps/gui/screenshot/shot.h"
#include "../../lib/image/png_encode.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* No text fields or lists in the crop editor. */
size_t gui_text_step(gui_fontset* fonts, const char* text, size_t length, size_t caret, size_t anchor, int step)
{
    (void)fonts, (void)text, (void)length, (void)caret, (void)anchor, (void)step;
    abort();
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    (void)fonts;
    abort();
}

size_t gui_text_offset_at(gui_fontset* fonts, const char* text, size_t length, int x)
{
    (void)fonts;
    (void)text;
    (void)length;
    (void)x;
    abort();
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    gui_shortcuts keys;
    gui_shortcuts_parse(&keys, "");
    gui_key key = {.pressed = 1, .code = 99};
    assert(shot_shortcut(gui_shortcut(&keys, &key)) == SHOT_SCREEN);
    key.mods = GUI_MOD_SHIFT;
    assert(shot_shortcut(gui_shortcut(&keys, &key)) == SHOT_AREA);
    key.mods = GUI_MOD_ALT | GUI_MOD_CAPS;
    assert(shot_shortcut(gui_shortcut(&keys, &key)) == SHOT_WINDOW);
    key.pressed = 2;
    assert(!shot_shortcut(gui_shortcut(&keys, &key)));
    key.pressed = 0;
    assert(!shot_shortcut(gui_shortcut(&keys, &key)));
    key.pressed = 1;
    key.mods = GUI_MOD_CTRL;
    assert(!shot_shortcut(gui_shortcut(&keys, &key)));

    enum
    {
        W = 533,
        H = 51
    };

    static uint32_t pixels[W * H];
    for (unsigned i = 0; i < W * H; ++i)
    {
        if (i / W % 3)
        {
            pixels[i] = 0xff000000u | (i * 123456789u ^ (i >> 2));
        }
    }
    struct shot_image image = {.width = W, .height = H, .pixels = pixels};
    struct gui_clock clock = {0};
    assert(gui_local_time(&clock, 1704067200, &image.when));
    assert(png_encode(pixels, 1, 1, 0, &image.png, &image.length) == EINVAL);
    assert(png_encode(pixels, 8193, 1, 8193, &image.png, &image.length) == EOVERFLOW);
    assert(shot_save(&image, argv[1]) == EINVAL);
    image.area = (gui_rect){1, 0, W, H};
    assert(shot_save(&image, argv[1]) == EINVAL);
    image.area.width -= 2;
    assert(!shot_save(&image, argv[1]));
    assert(!strcmp(image.name, "2023-12-31_19-00-00.png"));
    assert(!symlink("missing", "Pictures/2023-12-31_19-00-00-1.png"));
    assert(!shot_save(&image, argv[1]));
    assert(!strcmp(image.name, "2023-12-31_19-00-00-2.png"));
    free(image.png);
    image.png = NULL;
    image.area = (gui_rect){0, 0, 1, 1};
    assert(!shot_save(&image, argv[1]));
    free(image.png);
    image.png = NULL;
    assert(!rename("Pictures", "saved") && !symlink("saved", "Pictures"));
    assert(shot_save(&image, argv[1]) != 0);
    free(image.png);

    struct shot_view view =
        {.image = {.width = 100, .height = 60, .area = {0, 0, 1, 1}}, .page = SELECT_AREA, .preview = {20, 30, 50, 30}};
    gui_ui_init(&view.ui, NULL);
    shot_button(&view, 69, 59, 0x110, 1);
    shot_button(&view, 20, 30, 0x110, 0);
    gui_rect* r = &view.image.area;
    assert(r->x == 0 && r->y == 0 && r->width == 100 && r->height == 60);
    shot_button(&view, 20, 30, 0x110, 1);
    shot_motion(&view, 22, 33);
    assert(r->width < 10 && r->height < 10);
    shot_cancel(&view);
    assert(!view.dragging && r->width == 100 && r->height == 60);
    key.sym = GUI_KEY_LEFT;
    key.mods = GUI_MOD_SHIFT | GUI_MOD_CTRL;
    shot_key(&view, &key);
    assert(r->width == 90);
    key.sym = GUI_KEY_RIGHT;
    key.mods = GUI_MOD_CTRL;
    shot_key(&view, &key);
    shot_key(&view, &key);
    assert(r->x == 10 && r->width == 90);
    key.mods = GUI_MOD_SHIFT;
    shot_key(&view, &key);
    assert(r->width == 90);
    return 0;
}
