/*
 * Hosted unit tests of the desktop toolkit and application cores
 * (scope=model): UTF-8 and cell widths, the VT parser and grid, key
 * encoding, widgets, text shaping with fallback, and the editor's document
 * and file handling with a fake file system. Built by tools/build_desktop.py
 * host (also with ASan/UBSan); tests/desktop/run_host_tests.py runs it.
 *
 *   unit_tests FONT_DIR
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor.h"
#include "gui.h"
#include "view.h"
#include "vt.h"

static int checks, failures;

#define CHECK(condition)                                                                   \
    do {                                                                                   \
        ++checks;                                                                          \
        if (!(condition)) {                                                                \
            ++failures;                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                    \
        }                                                                                  \
    } while (0)

static void feed(vt *term, const char *text) { vt_write(term, (const uint8_t *)text, strlen(text)); }

static const char *row(const vt *term, int index)
{
    static char text[VT_MAX_COLS * 4 + 1];
    int wide[VT_MAX_COLS], count;
    vt_row_text(term, 0, index, text, sizeof(text), wide, VT_MAX_COLS, &count);
    return text;
}

static void test_utf8(void)
{
    uint32_t codepoint;
    CHECK(gui_utf8_next("A", 1, &codepoint) == 1 && codepoint == 'A');
    CHECK(gui_utf8_next("\xe4\xb8\xad", 3, &codepoint) == 3 && codepoint == 0x4e2d);
    CHECK(gui_utf8_next("\xf0\x9f\x98\x80", 4, &codepoint) == 4 && codepoint == 0x1f600);
    /* Maximal subparts: E0 80 is two replacements, ED A0 (a surrogate) too. */
    CHECK(gui_utf8_next("\xe0\x80", 2, &codepoint) == 1 && codepoint == GUI_REPLACEMENT);
    CHECK(gui_utf8_next("\xed\xa0\x80", 3, &codepoint) == 1 && codepoint == GUI_REPLACEMENT);
    CHECK(gui_utf8_next("\xe4\xb8" "A", 3, &codepoint) == 2 && codepoint == GUI_REPLACEMENT);
    CHECK(gui_utf8_next("\xff", 1, &codepoint) == 1 && codepoint == GUI_REPLACEMENT);
    CHECK(gui_utf8_next("\xc0\xaf", 2, &codepoint) == 1 && codepoint == GUI_REPLACEMENT);
    gui_utf8 state;
    uint32_t out[2];
    gui_utf8_reset(&state);
    CHECK(gui_utf8_feed(&state, 0xe4, out) == 0);
    CHECK(gui_utf8_feed(&state, 0xb8, out) == 0);
    CHECK(gui_utf8_feed(&state, 0xad, out) == 1 && out[0] == 0x4e2d);
    CHECK(gui_utf8_feed(&state, 0xe4, out) == 0);
    CHECK(gui_utf8_feed(&state, 'x', out) == 2 && out[0] == GUI_REPLACEMENT && out[1] == 'x');
    char bytes[4];
    CHECK(gui_utf8_encode(0x4e2d, bytes) == 3 && !memcmp(bytes, "\xe4\xb8\xad", 3));
    CHECK(gui_utf8_encode(0xd800, bytes) == 3 && !memcmp(bytes, "\xef\xbf\xbd", 3));
    CHECK(gui_utf8_encode(0x10ffff, bytes) == 4);
    CHECK(gui_wcwidth('A') == 1 && gui_wcwidth(0x4e2d) == 2 && gui_wcwidth(0x3042) == 2);
    CHECK(gui_wcwidth(0xff21) == 2 && gui_wcwidth(0xff61) == 1 && gui_wcwidth(0xac00) == 2);
    CHECK(gui_wcwidth(0x0301) == 0 && gui_wcwidth(0x200b) == 0 && gui_wcwidth(0x1f600) == 2);
    CHECK(gui_wcwidth(0x07) == -1 && gui_wcwidth(0x9b) == -1 && gui_wcwidth(0xe9) == 1);
    CHECK(gui_wcwidth(0x20000) == 2 && gui_wcwidth(0x3099) == 0);
}

static void test_vt_basic(void)
{
    vt term;
    CHECK(vt_init(&term, 10, 4) == 0);
    feed(&term, "hello\r\nworld");
    CHECK(!strcmp(row(&term, 0), "hello") && !strcmp(row(&term, 1), "world"));
    CHECK(term.x == 5 && term.y == 1);
    feed(&term, "\x1b[2;3H*");
    CHECK(!strcmp(row(&term, 1), "wo*ld") && term.x == 3);
    feed(&term, "\x1b[1;1H\x1b[K");
    CHECK(!strcmp(row(&term, 0), ""));
    feed(&term, "\x1b[2J\x1b[H0123456789AB");
    /* Autowrap with the pending-wrap rule: the 11th character wraps. */
    CHECK(!strcmp(row(&term, 0), "0123456789") && !strcmp(row(&term, 1), "AB"));
    feed(&term, "\x1b[H\x1b[3C\x1b[2P");
    CHECK(!strcmp(row(&term, 0), "01256789"));
    feed(&term, "\x1b[2@");
    CHECK(!strcmp(row(&term, 0), "012  56789"));
    feed(&term, "\x1b[H\x1b[1;31;4mR\x1b[0m");
    const vt_cell *cell = vt_view_cell(&term, 0, 0, 0);
    CHECK(cell->codepoint == 'R' && cell->fg == 1 && (cell->attrs & VT_UNDERLINE));
    CHECK(vt_view_cell(&term, 0, 0, 1)->fg == VT_DEFAULT);
    feed(&term, "\x1b[38;5;12mX\x1b[38;2;1;2;3mY\x1b[m");
    CHECK(vt_view_cell(&term, 0, 0, 1)->fg == 12 && vt_view_cell(&term, 0, 0, 2)->fg == VT_DEFAULT);
    /* DSR and DA replies. */
    feed(&term, "\x1b[3;4H\x1b[6n\x1b[c");
    char reply[64];
    size_t length = vt_take_response(&term, reply, sizeof(reply));
    reply[length] = 0;
    CHECK(!strcmp(reply, "\x1b[3;4R\x1b[?1;2c"));
    /* OSC title with BEL and with ST. */
    feed(&term, "\x1b]0;my title\x07");
    CHECK(!strcmp(term.title, "my title"));
    feed(&term, "\x1b]2;\xe4\xb8\xad\x1b\\");
    CHECK(!strcmp(term.title, "\xe4\xb8\xad"));
    /* Tabs. */
    feed(&term, "\x1b[2J\x1b[Ha\tb");
    CHECK(vt_view_cell(&term, 0, 0, 8)->codepoint == 'b');
    /* Malformed CSI parameters stay bounded. */
    feed(&term, "\x1b[99999999999;99999999999H");
    CHECK(term.x == 9 && term.y == 3);
    feed(&term, "\x1b[?25l");
    CHECK(!term.cursor_visible);
    feed(&term, "\x1b" "c");
    CHECK(term.cursor_visible && term.x == 0 && term.y == 0 && !strcmp(row(&term, 0), ""));
    vt_free(&term);
}

static void test_vt_scroll(void)
{
    vt term;
    CHECK(vt_init(&term, 8, 3) == 0);
    feed(&term, "1\r\n2\r\n3\r\n4\r\n5");
    CHECK(!strcmp(row(&term, 0), "3") && !strcmp(row(&term, 2), "5"));
    CHECK(term.history_count == 2);
    CHECK(vt_view_cell(&term, 2, 0, 0)->codepoint == '1' && vt_view_cell(&term, 1, 2, 0)->codepoint == '4');
    /* Scroll region: only rows 2-3 (1-based) move. */
    feed(&term, "\x1b[2J\x1b[Htop\x1b[2;3r\x1b[3;1Ha\r\nb\r\nc");
    CHECK(!strcmp(row(&term, 0), "top") && !strcmp(row(&term, 1), "b") && !strcmp(row(&term, 2), "c"));
    feed(&term, "\x1b[r\x1b[2J\x1b[Hx\r\ny\r\nz\x1b[1;1H\x1bM");
    CHECK(!strcmp(row(&term, 0), "") && !strcmp(row(&term, 1), "x"));
    feed(&term, "\x1b[2;1H\x1b[M");
    CHECK(!strcmp(row(&term, 1), "y"));
    feed(&term, "\x1b[1;1H\x1b[L");
    CHECK(!strcmp(row(&term, 0), "") && !strcmp(row(&term, 1), ""));
    /* Alternate screen keeps the primary contents. */
    feed(&term, "\x1b[2J\x1b[Hprimary\x1b[?1049h");
    CHECK(term.alternate_active && !strcmp(row(&term, 0), ""));
    feed(&term, "alt\x1b[?1049l");
    CHECK(!term.alternate_active && !strcmp(row(&term, 0), "primary") && term.x == 7);
    feed(&term, "\x1b[3J");
    CHECK(term.history_count == 0);
    vt_free(&term);
}

static void test_vt_wide(void)
{
    vt term;
    CHECK(vt_init(&term, 6, 3) == 0);
    feed(&term, "\xe4\xb8\xad\xe6\x96\x87" "AB");
    CHECK(vt_view_cell(&term, 0, 0, 0)->width == 2 && vt_view_cell(&term, 0, 0, 1)->width == 0);
    CHECK(vt_view_cell(&term, 0, 0, 2)->codepoint == 0x6587 && vt_view_cell(&term, 0, 0, 4)->codepoint == 'A');
    int wide[8], count;
    char text[64];
    vt_row_text(&term, 0, 0, text, sizeof(text), wide, 8, &count);
    CHECK(count == 2 && wide[0] == 0 && wide[1] == 2 && !strcmp(text, "\xe4\xb8\xad\xe6\x96\x87" "AB"));
    /* A wide character that does not fit wraps whole. */
    feed(&term, "\x1b[1;6H\xe4\xb8\xad");
    CHECK(vt_view_cell(&term, 0, 0, 5)->codepoint == ' ' && vt_view_cell(&term, 0, 1, 0)->codepoint == 0x4e2d);
    /* Overwriting either half clears the whole character. */
    feed(&term, "\x1b[1;2Hx");
    CHECK(vt_view_cell(&term, 0, 0, 0)->codepoint == ' ' && vt_view_cell(&term, 0, 0, 1)->codepoint == 'x');
    feed(&term, "\x1b[2;1Hy");
    CHECK(vt_view_cell(&term, 0, 1, 0)->codepoint == 'y' && vt_view_cell(&term, 0, 1, 1)->codepoint == ' ' &&
          vt_view_cell(&term, 0, 1, 1)->width == 1);
    /* Combining marks are not stored; split UTF-8 across writes works. */
    feed(&term, "\x1b[3;1H" "e\xcc\x81" "\xe6");
    feed(&term, "\x96\x87");
    CHECK(vt_view_cell(&term, 0, 2, 0)->codepoint == 'e' && vt_view_cell(&term, 0, 2, 1)->codepoint == 0x6587);
    vt_free(&term);
}

static void test_keys(void)
{
    gui_key key;
    char out[16];
    gui_key_translate(30, 0, 1, &key);
    CHECK(key.sym == GUI_KEY_CHAR && !strcmp(key.utf8, "a"));
    gui_key_translate(30, GUI_MOD_SHIFT, 1, &key);
    CHECK(!strcmp(key.utf8, "A"));
    gui_key_translate(30, GUI_MOD_CAPS | GUI_MOD_SHIFT, 1, &key);
    CHECK(!strcmp(key.utf8, "a"));
    gui_key_translate(2, GUI_MOD_SHIFT, 1, &key);
    CHECK(!strcmp(key.utf8, "!"));
    gui_key_translate(46, GUI_MOD_CTRL, 1, &key);
    CHECK(vt_key_bytes(&key, 0, out) == 1 && out[0] == 3);
    gui_key_translate(103, 0, 1, &key);
    CHECK(key.sym == GUI_KEY_UP && vt_key_bytes(&key, 0, out) == 3 && !memcmp(out, "\x1b[A", 3));
    CHECK(vt_key_bytes(&key, 1, out) == 3 && !memcmp(out, "\x1bOA", 3));
    gui_key_translate(28, 0, 1, &key);
    CHECK(vt_key_bytes(&key, 0, out) == 1 && out[0] == '\r');
    gui_key_translate(14, 0, 1, &key);
    CHECK(vt_key_bytes(&key, 0, out) == 1 && out[0] == 0x7f);
    gui_key_translate(68, 0, 1, &key);
    CHECK(key.sym == GUI_KEY_F10);
    gui_key_translate(42, 0, 1, &key);
    CHECK(key.sym == GUI_KEY_MODIFIER);
    CHECK(gui_key_track_mods(0, 42, 1) == GUI_MOD_SHIFT && gui_key_track_mods(GUI_MOD_SHIFT, 54, 0) == 0);
    CHECK(gui_key_track_mods(0, 58, 1) == GUI_MOD_CAPS && gui_key_track_mods(GUI_MOD_CAPS, 58, 1) == 0);
}

static int actions;
static void count_action(gui_widget *widget, int index, void *user) { (void)widget, (void)user; actions += 1 + index; }

static void press(gui_ui *ui, uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    gui_ui_key(ui, &key);
}

static void test_widgets(gui_fontset *fonts)
{
    gui_ui ui;
    gui_ui_init(&ui, fonts);
    gui_widget *button = gui_button(&ui, 0, 0, 60, 24, "OK", count_action, NULL);
    gui_widget *entry = gui_entry(&ui, 0, 30, 200, 24, "", count_action, NULL);
    gui_widget *list = gui_list(&ui, 0, 60, 200, 80, count_action, NULL);
    gui_widget *menu_button = gui_button(&ui, 100, 0, 60, 24, "Menu", NULL, NULL);
    gui_widget *menu = gui_menu(&ui, menu_button, count_action, NULL);
    CHECK(button && entry && list && menu_button && menu);
    gui_list_add(menu, "First");
    gui_list_add(menu, "Second");
    for (int index = 0; index < 20; ++index) {
        char text[16];
        snprintf(text, sizeof(text), "item %d", index);
        gui_list_add(list, text);
    }
    gui_focus(&ui, button);
    actions = 0;
    press(&ui, 28, 0);
    CHECK(actions == 1);
    press(&ui, 15, 0);
    CHECK(gui_focused(&ui) == entry);
    press(&ui, 35, GUI_MOD_SHIFT);  /* H */
    press(&ui, 23, 0);              /* i */
    press(&ui, 105, 0);             /* Left */
    press(&ui, 2, GUI_MOD_SHIFT);   /* ! before the i */
    CHECK(!strcmp(entry->text, "H!i") && entry->caret == 2);
    press(&ui, 14, 0);
    CHECK(!strcmp(entry->text, "Hi") && entry->caret == 1);
    press(&ui, 111, 0);
    CHECK(!strcmp(entry->text, "H"));
    gui_set_text(entry, "\xe4\xb8\xad\xe6\x96\x87");
    entry->caret = entry->length;
    press(&ui, 14, 0);
    CHECK(!strcmp(entry->text, "\xe4\xb8\xad") && entry->caret == 3);
    press(&ui, 15, 0);
    CHECK(gui_focused(&ui) == list);
    press(&ui, 108, 0);
    press(&ui, 109, 0);
    CHECK(list->selected > 1 && list->top <= list->selected);
    press(&ui, 107, 0);
    CHECK(list->selected == 19 && list->top + 1 > 0);
    actions = 0;
    press(&ui, 28, 0);
    CHECK(actions == 20);
    press(&ui, 15, GUI_MOD_SHIFT);
    CHECK(gui_focused(&ui) == entry);
    /* Menu: the anchor opens it, keys select, Enter activates and closes. */
    gui_ui_pointer_button(&ui, 110, 10, 0x110, 1);
    gui_ui_pointer_button(&ui, 110, 10, 0x110, 0);
    CHECK(ui.menu_open == (int)(menu - ui.widgets));
    actions = 0;
    press(&ui, 108, 0);
    press(&ui, 28, 0);
    CHECK(actions == 2 && ui.menu_open == -1);
    gui_menu_toggle(&ui, menu);
    press(&ui, 1, 0);
    CHECK(ui.menu_open == -1);
    /* Pointer: a click selects a list row and focuses the list. */
    int row_height = gui_fontset_line_height(fonts) + 6;
    gui_ui_pointer_button(&ui, 20, 62 + row_height + 1, 0x110, 1);
    CHECK(gui_focused(&ui) == list && list->selected == list->top + 1);
    CHECK(gui_ui_wheel(&ui, 20, 70, -1) == 1);
    uint32_t pixels[220 * 150];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 220, 150, 220);
    gui_fill(&canvas, 0, 0, 220, 150, GUI_CANVAS_BG);
    gui_ui_draw(&ui, &canvas);
    uint32_t first = gui_canvas_digest(&canvas);
    gui_fill(&canvas, 0, 0, 220, 150, GUI_CANVAS_BG);
    gui_ui_draw(&ui, &canvas);
    CHECK(first == gui_canvas_digest(&canvas));
    gui_ui_free(&ui);
}

static void test_text(gui_fontset *ui, gui_fontset *mono)
{
    CHECK(gui_fontset_cover(ui, 'A') == 0 && gui_fontset_cover(ui, 0x4e2d) == 1);
    CHECK(gui_fontset_cover(mono, 0x4e2d) == 0 && gui_fontset_cover(mono, 0x3042) == 0);
    CHECK(gui_fontset_cover(mono, 0x0e01) == -1); /* Thai is outside the subset */
    int cell = gui_fontset_advance(mono, 'M');
    CHECK(cell == 7);
    CHECK(gui_fontset_advance(mono, 0x4e2d) == 2 * cell && gui_fontset_advance(mono, 0xff21) == 2 * cell);
    CHECK(gui_fontset_line_height(mono) > 14 && gui_fontset_ascent(mono) > 0);
    gui_shaped shaped = {0};
    const char *mixed = "Hi \xe4\xb8\xad\xe6\x96\x87!";
    CHECK(gui_shape(ui, mixed, strlen(mixed), &shaped) == 0);
    CHECK(shaped.count == 6 && shaped.glyphs[0].font == 0 && shaped.glyphs[3].font == 1 &&
          shaped.glyphs[5].font == 0);
    CHECK(shaped.glyphs[3].cluster == 3 && shaped.glyphs[4].cluster == 6);
    gui_shaped_free(&shaped);
    int width = gui_text_width(ui, mixed, strlen(mixed));
    CHECK(width > 0 && gui_text_caret_x(ui, mixed, strlen(mixed), 0) == 0);
    CHECK(gui_text_caret_x(ui, mixed, strlen(mixed), strlen(mixed)) == width);
    int before = gui_text_caret_x(ui, mixed, strlen(mixed), 3), after = gui_text_caret_x(ui, mixed, strlen(mixed), 6);
    CHECK(after - before == 15); /* one ideograph at 15 px */
    CHECK(gui_text_offset_at(ui, mixed, strlen(mixed), after + 1) == 6);
    /* Rendering is deterministic and the glyph cache stays bounded across a
     * flush (more glyphs than the cache holds). */
    uint32_t pixels[64 * 32];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 64, 32, 64);
    gui_fill(&canvas, 0, 0, 64, 32, 0xffffff);
    gui_draw_codepoint(&canvas, mono, 2, 20, 14, 0x4e2d, 0x000000);
    uint32_t digest = gui_canvas_digest(&canvas);
    int ink = 0;
    for (int index = 0; index < 64 * 32; ++index)
        ink += pixels[index] != 0xffffff;
    CHECK(ink > 20);
    for (uint32_t codepoint = 0x4e00; codepoint < 0x9fa5; ++codepoint)
        gui_draw_codepoint(&canvas, mono, 30, 20, 14, codepoint, 0x000000);
    unsigned glyphs, misses;
    gui_fontset_stats(mono, &glyphs, &misses);
    CHECK(glyphs <= 4096 && misses > 0);
    gui_fill(&canvas, 0, 0, 64, 32, 0xffffff);
    gui_draw_codepoint(&canvas, mono, 2, 20, 14, 0x4e2d, 0x000000);
    CHECK(gui_canvas_digest(&canvas) == digest);
}

static void test_terminal_view(gui_fontset *ui, gui_fontset *mono)
{
    vt term;
    term_view view;
    CHECK(vt_init(&term, 20, 4) == 0);
    term_view_init(&view, ui, mono, 20, 4);
    CHECK(view.cell_width == 7 && view.width == 20 * 7 + 2 * TERM_PAD);
    uint32_t *pixels = calloc((size_t)view.width * (size_t)view.height, 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, view.width, view.height, view.width);
    feed(&term, "\xe4\xb8\xad" "A");
    term_view_draw(&view, &term, 0, &canvas, "Terminal");
    /* The ideograph's ink spans more than one cell; 'A' starts at cell 2. */
    int y0 = TERM_HEADER + 1 + TERM_PAD, x0 = TERM_PAD, min_x = 1 << 30, max_x = -1;
    for (int y = y0; y < y0 + view.cell_height; ++y)
        for (int x = x0; x < x0 + 2 * view.cell_width; ++x)
            if (pixels[y * view.width + x] != GUI_SURFACE) {
                min_x = x < min_x ? x : min_x;
                max_x = x > max_x ? x : max_x;
            }
    CHECK(max_x - min_x + 1 > view.cell_width);
    uint32_t digest = gui_canvas_digest(&canvas);
    term_view_draw(&view, &term, 0, &canvas, "Terminal");
    CHECK(gui_canvas_digest(&canvas) == digest);
    free(pixels);
    vt_free(&term);
}

struct fake_fs {
    char path[64];
    char data[256];
    size_t length;
    int exists, fail_save, loads, saves;
};

static int fake_load(void *context, const char *path, char **data, size_t *length)
{
    struct fake_fs *fs = context;
    ++fs->loads;
    if (!fs->exists || strcmp(path, fs->path))
        return ENOENT;
    *data = malloc(fs->length + 1);
    memcpy(*data, fs->data, fs->length);
    *length = fs->length;
    return 0;
}

static int fake_save(void *context, const char *path, const char *data, size_t length)
{
    struct fake_fs *fs = context;
    ++fs->saves;
    if (fs->fail_save)
        return fs->fail_save;
    snprintf(fs->path, sizeof(fs->path), "%s", path);
    memcpy(fs->data, data, length);
    fs->length = length;
    fs->exists = 1;
    return 0;
}

static void type(editor *ed, const char *text)
{
    for (const char *p = text; *p; ++p) {
        static const char keys[] = "..1234567890....qwertyuiop....asdfghjkl.....zxcvbnm";
        gui_key key;
        if (*p == '\n') {
            gui_key_translate(28, 0, 1, &key);
        } else if (*p == ' ') {
            gui_key_translate(57, 0, 1, &key);
        } else {
            const char *at = strchr(keys + 2, *p);
            gui_key_translate(at ? (uint32_t)(at - keys) : 0, 0, 1, &key);
        }
        editor_key(ed, &key);
    }
}

static void ctrl(editor *ed, uint32_t code)
{
    gui_key key;
    gui_key_translate(code, GUI_MOD_CTRL, 1, &key);
    editor_key(ed, &key);
}

static void test_editor(gui_fontset *fonts)
{
    struct fake_fs fs = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(editor_init(&ed, fonts, &io, 400, 300) == 0);
    editor_open(&ed, "/root/note.txt");
    CHECK(fs.loads == 1 && !strcmp(ed.message, "New file") && ed.length == 0 && !ed.dirty);
    type(&ed, "hello\nworld");
    CHECK(ed.length == 11 && ed.dirty && !memcmp(ed.data, "hello\nworld", 11));
    gui_key key;
    gui_key_translate(103, 0, 1, &key); /* Up keeps the column */
    editor_key(&ed, &key);
    CHECK(ed.caret == 5);
    gui_key_translate(14, 0, 1, &key);
    editor_key(&ed, &key);
    CHECK(!memcmp(ed.data, "hell\nworld", 10) && ed.caret == 4);
    ctrl(&ed, 16); /* Ctrl+Q with changes only arms */
    CHECK(!ed.quit && ed.quit_armed);
    ctrl(&ed, 31); /* Ctrl+S */
    CHECK(fs.saves == 1 && fs.length == 10 && !ed.dirty && !strcmp(ed.message, "Saved 10 bytes"));
    fs.fail_save = EIO;
    type(&ed, "x");
    ctrl(&ed, 31);
    CHECK(ed.dirty && !strcmp(ed.message, "Save failed (errno 5)"));
    fs.fail_save = 0;
    /* Reload through the menu: F10, Down, Enter. */
    gui_key_translate(68, 0, 1, &key);
    editor_key(&ed, &key);
    CHECK(ed.ui.menu_open >= 0);
    gui_key_translate(108, 0, 1, &key);
    editor_key(&ed, &key);
    gui_key_translate(28, 0, 1, &key);
    editor_key(&ed, &key);
    CHECK(ed.ui.menu_open < 0 && fs.loads == 2 && ed.length == 10 && !ed.dirty &&
          !strcmp(ed.message, "Opened 10 bytes"));

    /* CJK content: Backspace removes one code point. */
    memcpy(fs.data, "\xe4\xb8\xad\xe6\x96\x87", 6);
    fs.length = 6;
    editor_open(&ed, "/root/note.txt");
    gui_key_translate(107, 0, 1, &key);
    editor_key(&ed, &key);
    gui_key_translate(14, 0, 1, &key);
    editor_key(&ed, &key);
    CHECK(ed.length == 3 && ed.caret == 3);
    uint32_t *pixels = calloc(400 * 300, 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 400, 300, 400);
    editor_draw(&ed, &canvas);
    uint32_t digest = gui_canvas_digest(&canvas);
    editor_draw(&ed, &canvas);
    CHECK(digest == gui_canvas_digest(&canvas));
    ctrl(&ed, 16);
    ctrl(&ed, 16);
    CHECK(ed.quit);
    free(pixels);
    editor_free(&ed);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: unit_tests FONT_DIR\n");
        return 2;
    }
    gui_fontset *ui = gui_open_ui_fonts(argv[1], 15), *mono = gui_open_mono_fonts(argv[1], 14);
    if (!ui || !mono) {
        fprintf(stderr, "unit_tests: fonts: %s\n", strerror(errno));
        return 2;
    }
    test_utf8();
    test_vt_basic();
    test_vt_scroll();
    test_vt_wide();
    test_keys();
    test_widgets(ui);
    test_text(ui, mono);
    test_terminal_view(ui, mono);
    test_editor(ui);
    gui_fontset_close(ui);
    gui_fontset_close(mono);
    printf("desktop unit tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
