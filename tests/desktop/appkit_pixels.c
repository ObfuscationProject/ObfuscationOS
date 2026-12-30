/* Opening frames for comparison with the pre-AppKit renderer. */
#include "calc.h"
#include "prefs.h"

#include <assert.h>
#include <stdio.h>

static uint32_t pixels[640 * 480];

static void frame(gui_canvas* c, const char* name, int zh)
{
    printf("%s %s %dx%d %08x\n", name, zh ? "zh" : "en", c->width, c->height, gui_canvas_digest(c));
}

static void pressed(gui_ui* ui, gui_widget* button, gui_canvas* c)
{
    button->pressed = 1;
    uint32_t digest[3];
    for (int i = 0; i < 3; ++i)
    {
        c->reduced_motion = i == 1;
        ui->reduced_motion = i == 2;
        gui_fill(c, 0, 0, c->width, c->height, OK_THEME_PAPER);
        gui_ui_draw(ui, c);
        digest[i] = gui_canvas_digest(c);
    }
    assert(digest[0] != digest[1] && digest[1] == digest[2]);
    ui->reduced_motion = button->pressed = 0;
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    for (int zh = 0; zh <= 1; ++zh)
    {
        gui_names_configure(GUI_NAMES_PLAIN, zh ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
        gui_chrome chrome;
        gui_canvas c;
        gui_fontset* fonts = gui_chrome_open_app(&chrome, argv[1], "Calculator", GUI_FACE_UI, 14);
        static calculator calc;
        int w = zh ? 481 : 580, h = GUI_CONTENT_Y + (zh ? 361 : 390);
        assert(fonts && !calc_init(&calc, fonts, &chrome, w, h));
        gui_canvas_init(&c, pixels, w, h, w);
        calc_draw(&calc, &c);
        frame(&c, "calc", zh);
        assert(pixels[0] == OK_THEME_PAPER || GUI_CONTENT_Y);
        assert(pixels[(calc.entry->y + 16) * w + 12] == OK_THEME_CINNABAR);
        assert(pixels[(calc.keys[24]->y + 8) * w + calc.keys[24]->x + 8] == OK_THEME_CINNABAR);
        for (int i = 0; i < CALC_KEYS; ++i)
        {
            int x = i % 5, y = i / 5;
            int span = w * 2 / 3 - 4;
            int height = h - OK_THEME_STATUS_HEIGHT - 12 - GUI_CONTENT_Y - 142 + 8;
            gui_widget* key = calc.keys[i];
            assert(key->x == 12 + x * span / 5 && key->width == (x + 1) * span / 5 - x * span / 5 - 8);
            assert(
                key->y == GUI_CONTENT_Y + 142 + y * height / 5
                && key->height == (y + 1) * height / 5 - y * height / 5 - 8
            );
        }
        pressed(&calc.ui, calc.keys[24], &c);
        calc_key(&calc, &(gui_key){.pressed = 1, .sym = GUI_KEY_F2});
        calc_draw(&calc, &c);
        frame(&c, "functions", zh);
        gui_ui_free(&calc.ui);
        gui_chrome_close(&chrome);
        prefs_app prefs;
        fonts = gui_chrome_open_app(&chrome, argv[1], "Settings", GUI_FACE_UI, 15);
        assert(fonts && !prefs_init(&prefs, fonts, &chrome, &(prefs_io){0}, 440, 420));
        assert(prefs.display->x == 18 && prefs.sound->x == 118 && prefs.password->x == 210);
        assert(prefs.display->width == 92 && prefs.sound->width == 84 && prefs.password->width == 108);
        gui_canvas_init(&c, pixels, 440, 420, 440);
        prefs_draw(&prefs, &c);
        frame(&c, "settings", zh);
        assert(pixels[(prefs.done->y + 8) * 440 + prefs.done->x + 8] == OK_THEME_CINNABAR);
        assert(pixels[(420 - 8) * 440 + 420] == OK_THEME_AGED);
        pressed(&prefs.ui, prefs.display, &c);
        gui_focus(&prefs.ui, prefs.display);
        prefs_key(&prefs, &(gui_key){.sym = GUI_KEY_ENTER, .pressed = 1});
        assert(prefs.display_page);
        prefs_draw(&prefs, &c);
        frame(&c, "display", zh);
        prefs_free(&prefs);
        gui_chrome_close(&chrome);
    }
}
