#include "window.h"

#include <ok/uapi/input.h>

#include <unistd.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

gui_fontset *small, *normal, *bold, *large;
static gui_window* window;
static unsigned best;
static bool unsaved, dirty;

static void sync_score(void)
{
    const char* home = getenv("HOME");
    char path[512];
    gui_document* file = NULL;
    char* data = NULL;
    size_t length;
    unsaved = true;
    if (!home || home[0] != '/' || snprintf(path, sizeof(path), "%s/.%s.score", home, game.id) >= (int)sizeof(path))
    {
        return;
    }
    int error = gui_document_open_private(&file, path, 32, &data, &length);
    if (!file)
    {
        return;
    }
    unsigned long saved = 0;
    if (!error && length)
    {
        char* end;
        errno = 0;
        saved = strtoul(data, &end, 10);
        if (errno || !isdigit((unsigned char)data[0]) || end != data + length || saved > UINT32_MAX)
        {
            saved = 0;
        }
    }
    free(data);
    if (saved > best)
    {
        best = saved;
    }
    if (error == ENOENT)
    {
        error = 0;
    }
    if (best > saved)
    {
        char text[16];
        int n = snprintf(text, sizeof(text), "%u", best);
        error = gui_document_save(file, path, text, n);
    }
    unsaved = error != 0;
    dirty = unsaved;
    gui_document_close(file);
}

bool inside(int x, int y, int left, int top, int w, int h)
{
    return x >= left && x < left + w && y >= top && y < top + h;
}

void label(gui_canvas* c, gui_fontset* f, int x, int y, const char* text, uint32_t color)
{
    size_t n = strlen(text);
    int baseline = y + (gui_fontset_ascent(f) - gui_fontset_descent(f)) / 2;
    gui_draw_text(c, f, x - gui_text_width(f, text, n) / 2, baseline, text, n, color);
}

void disc(gui_canvas* c, int x, int y, int r, uint32_t color)
{
    gui_disc(c, x * GUI_UNIT, y * GUI_UNIT, r * GUI_UNIT, color);
}

void button(gui_canvas* c, int x, int y, int w, const char* text, bool primary, bool enabled)
{
    if (enabled)
    {
        gui_box_shadow(c, x, y, w, 30, 6, 3, OK_THEME_SHADOW);
    }
    gui_box(
        c,
        x,
        y,
        w,
        30,
        6,
        primary   ? OK_THEME_CINNABAR
        : enabled ? OK_THEME_PAPER_HI
                  : OK_THEME_AGED,
        enabled ? OK_THEME_INK : OK_THEME_AGED_LINE,
        1
    );
    label(
        c,
        bold,
        x + w / 2,
        y + 15,
        text,
        primary   ? OK_THEME_PAPER_HI
        : enabled ? OK_THEME_INK
                  : OK_THEME_MUTED_ON_AGED
    );
}

void status(gui_canvas* c, const char* text, bool accent)
{
    gui_fill(c, 0, FOOT, game.width, HEIGHT - FOOT, accent ? OK_THEME_CINNABAR : OK_THEME_AGED);
    label(
        c,
        accent ? bold : small,
        game.width / 2,
        (HEIGHT + FOOT) / 2,
        text,
        accent ? OK_THEME_PAPER_HI : OK_THEME_MUTED_ON_AGED
    );
}

void landscape(gui_canvas* c)
{
    /* Two layered ridges and a setting sun above the side controls. */
    disc(c, 420, 93, 19, OK_THEME_CINNABAR);
    static const int far[] = {29, 43, 41, 52, 46, 36, 39, 33, 30};
    static const int near[] = {32, 26, 21, 25, 28, 24, 15, 18, 26};
    for (int i = 0; i < 128; i++)
    {
        int k = i / 16, t = i % 16;
        int h = (far[k] * (16 - t) + far[k + 1] * t) / 16;
        gui_fill(c, 328 + i, 142 - h, 1, h, OK_THEME_AGED_LINE);
        h = (near[k] * (16 - t) + near[k + 1] * t) / 16;
        gui_fill(c, 328 + i, 142 - h, 1, h, OK_THEME_DAI);
    }
    gui_line(c, 343, 85, 349, 88, 2, OK_THEME_INK);
    gui_line(c, 349, 88, 355, 84, 2, OK_THEME_INK);
    gui_line(c, 357, 78, 361, 80, 1, OK_THEME_INK);
    gui_line(c, 361, 80, 365, 77, 1, OK_THEME_INK);
}

static void draw(void* user, gui_canvas* c)
{
    (void)user;
    gui_fill(c, 0, 0, game.width, HEIGHT, OK_THEME_PAPER);
    gui_fill(c, 0, HEADER - 1, game.width, 1, OK_THEME_AGED_LINE);
    gui_fill_round(c, 16, 12, 5, 28, 2, OK_THEME_CINNABAR);
    for (int i = 0; i < 2; i++)
    {
        int x = 78 + 115 * i;
        char value[16];
        snprintf(value, sizeof(value), "%u", i ? best : score());
        label(
            c,
            small,
            x,
            13,
            i ? (unsaved ? gui_text("Local only", "未保存") : gui_text("Best", "最高分")) : gui_text("Score", "得分"),
            OK_THEME_MUTED
        );
        label(c, bold, x, 33, value, OK_THEME_INK);
    }
    gui_fill(c, 135, 13, 1, 26, OK_THEME_AGED_LINE);
    if (game.undo)
    {
        button(c, game.width - 198, 10, 84, gui_text("Undo  U", "撤销  U"), false, can_undo());
    }
    button(c, game.width - 104, 10, 84, gui_text("New  N", "新局  N"), true, true);
    paint(c);
}

static void update(void)
{
    unsigned value = score();
    if (value > best)
    {
        best = value;
        dirty = true;
        if (finished())
        {
            sync_score();
        }
    }
    gui_window_redraw(window);
}

static void start(void)
{
    static uint32_t serial;
    if (dirty)
    {
        sync_score();
    }
    new_game((uint32_t)gui_now_ms() ^ ((uint32_t)getpid() << 16) ^ ++serial);
}

static void keyboard(void* user, const gui_key* event)
{
    (void)user;
    if (!event->pressed || (event->mods & (GUI_MOD_ALT | GUI_MOD_SUPER | GUI_MOD_CTRL)))
    {
        return;
    }
    int ch = tolower((unsigned char)event->utf8[0]);
    if (event->pressed == 2 && event->sym == GUI_KEY_CHAR)
    {
        return;
    }
    if (ch == 'n')
    {
        start();
    }
    else if (!key(event->sym, ch))
    {
        return;
    }
    update();
}

static void click(void* user, int x, int y, uint32_t code, int pressed)
{
    (void)user;
    if (code != OK_INPUT_BTN_LEFT && code != OK_INPUT_BTN_RIGHT)
    {
        return;
    }
    if (pressed && code == OK_INPUT_BTN_LEFT && inside(x, y, game.width - 104, 10, 84, 30))
    {
        start();
    }
    else if (pressed && code == OK_INPUT_BTN_LEFT && game.undo && inside(x, y, game.width - 198, 10, 84, 30))
    {
        if (!key(GUI_KEY_CHAR, 'u'))
        {
            return;
        }
    }
    else if (!pointer(x, y, code == OK_INPUT_BTN_RIGHT, pressed != 0))
    {
        return;
    }
    update();
}

static void cancelled(void* user)
{
    (void)user;
    cancel();
}

static void close_game(void* user)
{
    (void)user;
    gui_window_quit(window, 0);
}

int main(void)
{
    gui_font_data* fonts = gui_font_data_load(NULL);
    if (!fonts)
    {
        return 1;
    }
    small = gui_font_data_open(fonts, GUI_FACE_UI, 12);
    normal = gui_font_data_open(fonts, GUI_FACE_UI, 14);
    bold = gui_font_data_open(fonts, GUI_FACE_BOLD, 16);
    large = gui_font_data_open(fonts, GUI_FACE_BOLD, 24);
    int result = 1;
    if (small && normal && bold && large)
    {
        sync_score();
        start();
        const gui_window_handlers events =
            {.draw = draw, .pointer_button = click, .pointer_cancel = cancelled, .key = keyboard, .close = close_game};
        window = gui_window_open(gui_text(game.en, game.zh), game.id, game.width, HEIGHT, &events, NULL);
        if (window)
        {
            result = gui_window_run(window);
            gui_window_close(window);
            if (dirty)
            {
                sync_score();
            }
        }
    }
    gui_fontset_close(large);
    gui_fontset_close(bold);
    gui_fontset_close(normal);
    gui_fontset_close(small);
    gui_font_data_free(fonts);
    return result;
}
