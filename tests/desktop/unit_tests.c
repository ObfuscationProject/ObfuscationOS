/*
 * Hosted unit tests of the desktop toolkit and application cores
 * (scope=model): UTF-8 and cell widths, the VT parser and grid, key
 * encoding, widgets, text shaping with fallback, and the editor's document
 * and file handling with a fake file system. Built by tools/build_desktop.py
 * host (also with ASan/UBSan); tests/desktop/run_host_tests.py runs it.
 *
 *   unit_tests FONT_DIR NAMES_TSV|--text
 */
#define _POSIX_C_SOURCE 200809L
#include "editor.h"
#include "files.h"
#include "gui.h"
#include "logs.h"
#include "prefs.h"
#include "search.h"
#include "select.h"
#include "tasks.h"
#include "view.h"
#include "vt.h"

#include <errno.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            ++failures;                                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                                \
        }                                                                                                              \
    } while (0)

static void feed(vt* term, const char* text)
{
    vt_write(term, (const uint8_t*)text, strlen(text));
}

static const char* row(const vt* term, int index)
{
    static char text[VT_ROW_BYTES];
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
    CHECK(
        gui_utf8_next(
            "\xe4\xb8"
            "A",
            3,
            &codepoint
        ) == 2
        && codepoint == GUI_REPLACEMENT
    );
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
    CHECK(term.bytes == 12 && term.last_printed == 'd');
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
    const vt_cell* cell = vt_view_cell(&term, 0, 0, 0);
    CHECK(cell->codepoint == 'R' && cell->fg == 1 && (cell->attrs & VT_UNDERLINE));
    CHECK(vt_view_cell(&term, 0, 0, 1)->fg == VT_DEFAULT);
    feed(&term, "\x1b[38;5;12mX\x1b[38;2;1;2;3mY\x1b[m");
    CHECK(
        vt_view_cell(&term, 0, 0, 1)->fg == 12
        && vt_view_cell(&term, 0, 0, 2)->fg == (VT_DIRECT | (1u << 16) | (2u << 8) | 3u)
    );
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
    feed(
        &term,
        "\x1b"
        "c"
    );
    CHECK(term.cursor_visible && term.x == 0 && term.y == 0 && !strcmp(row(&term, 0), ""));
    feed(&term, "primary\033[?1049h\033[?25l\033[?2004h\033[31malt\033Punfinished");
    feed(&term, "\033c");
    CHECK(!term.alternate_active && term.cursor_visible && !term.bracketed_paste && term.fg == VT_DEFAULT);
    CHECK(!term.x && !term.y && !strcmp(row(&term, 0), ""));
    feed(&term, "again\033(\033c");
    CHECK(!term.x && !strcmp(row(&term, 0), ""));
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
    /* Inserting before the first pair pushes the final pair over the edge. */
    feed(&term, "中AB文\r\033[@");
    CHECK(term.screen[1].width == 2 && term.screen[2].width == 0);
    CHECK(term.screen[5].width == 1 && !strcmp(row(&term, 0), " 中AB"));
    feed(&term, "\033[3G\033[@");
    CHECK(term.screen[1].width == 1 && term.screen[3].width == 1 && !strcmp(row(&term, 0), "    AB"));
    feed(&term, "\033c");
    feed(
        &term,
        "\xe4\xb8\xad\xe6\x96\x87"
        "AB"
    );
    CHECK(vt_view_cell(&term, 0, 0, 0)->width == 2 && vt_view_cell(&term, 0, 0, 1)->width == 0);
    CHECK(vt_view_cell(&term, 0, 0, 2)->codepoint == 0x6587 && vt_view_cell(&term, 0, 0, 4)->codepoint == 'A');
    int wide[8], count;
    char text[64];
    vt_row_text(&term, 0, 0, text, sizeof(text), wide, 8, &count);
    CHECK(
        count == 2 && wide[0] == 0 && wide[1] == 2
        && !strcmp(
            text,
            "\xe4\xb8\xad\xe6\x96\x87"
            "AB"
        )
    );
    /* A wide character that does not fit wraps whole. */
    feed(&term, "\x1b[1;6H\xe4\xb8\xad");
    CHECK(vt_view_cell(&term, 0, 0, 5)->codepoint == ' ' && vt_view_cell(&term, 0, 1, 0)->codepoint == 0x4e2d);
    /* Overwriting either half clears the whole character. */
    feed(&term, "\x1b[1;2Hx");
    CHECK(vt_view_cell(&term, 0, 0, 0)->codepoint == ' ' && vt_view_cell(&term, 0, 0, 1)->codepoint == 'x');
    feed(&term, "\x1b[2;1Hy");
    CHECK(
        vt_view_cell(&term, 0, 1, 0)->codepoint == 'y' && vt_view_cell(&term, 0, 1, 1)->codepoint == ' '
        && vt_view_cell(&term, 0, 1, 1)->width == 1
    );
    /* Marks stay with the base across split UTF-8 writes. */
    feed(
        &term,
        "\x1b[3;1H"
        "e\xcc\x81"
        "\xe6"
    );
    feed(&term, "\x96\x87");
    CHECK(vt_view_cell(&term, 0, 2, 0)->marks[0] == 0x301);
    CHECK(vt_view_cell(&term, 0, 2, 0)->codepoint == 'e' && vt_view_cell(&term, 0, 2, 1)->codepoint == 0x6587);
    /* Resizing between writes must not overwrite the last alternate-screen glyph. */
    feed(&term, "\033c\033[?1049habcd中");
    CHECK(!vt_resize(&term, 6, 4));
    feed(&term, "x");
    CHECK(!strcmp(row(&term, 0), "abcd中") && !strcmp(row(&term, 1), "x"));
    feed(&term, "yz123");
    CHECK(!vt_resize(&term, 8, 4));
    feed(&term, "4");
    CHECK(!strcmp(row(&term, 1), "xyz1234"));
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
    gui_key_translate(14, 0, 1, &key);
    CHECK(vt_key_bytes(&key, 0, out) == 1 && out[0] == 127);
    gui_key_translate(14, GUI_MOD_ALT, 1, &key);
    CHECK(vt_key_bytes(&key, 0, out) == 2 && out[0] == 27 && out[1] == 127);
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

static void count_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)user;
    actions += 1 + index;
}

static void press(gui_ui* ui, uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    gui_ui_key(ui, &key);
}

static void test_widgets(gui_fontset* fonts)
{
    gui_ui ui;
    gui_ui_init(&ui, fonts);
    gui_widget* button = gui_button(&ui, 0, 0, 60, 24, "OK", count_action, NULL);
    gui_widget* entry = gui_entry(&ui, 0, 30, 200, 24, "", count_action, NULL);
    gui_widget* list = gui_list(&ui, 0, 60, 200, 80, count_action, NULL);
    gui_widget* menu_button = gui_button(&ui, 100, 0, 60, 24, "Menu", NULL, NULL);
    gui_widget* menu = gui_menu(&ui, menu_button, count_action, NULL);
    CHECK(button && entry && list && menu_button && menu);
    gui_list_add(menu, "First");
    gui_list_add(menu, "Second");
    for (int index = 0; index < 20; ++index)
    {
        char text[16];
        snprintf(text, sizeof(text), "item %d", index);
        gui_list_add(list, text);
    }
    gui_focus(&ui, button);
    press(&ui, 106, 0);
    CHECK(gui_focused(&ui) == menu_button);
    press(&ui, 105, 0);
    CHECK(gui_focused(&ui) == button);
    actions = 0;
    press(&ui, 28, 0);
    CHECK(actions == 1);
    gui_ui_pointer_button(&ui, 10, 10, 0x110, 1);
    gui_ui_pointer_button(&ui, 110, 10, 0x110, 0);
    CHECK(!button->pressed && actions == 1);
    press(&ui, 15, 0);
    CHECK(gui_focused(&ui) == entry);
    press(&ui, 35, GUI_MOD_SHIFT); /* H */
    press(&ui, 23, 0);             /* i */
    press(&ui, 105, 0);            /* Left */
    press(&ui, 2, GUI_MOD_SHIFT);  /* ! before the i */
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
    press(&ui, 23, GUI_MOD_SHIFT);
    press(&ui, 20, 0);
    CHECK(list->selected == 1);
    press(&ui, 102, 0);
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
    ui.menu_managed = 1;
    /* Menu: the anchor opens it, keys select, Enter activates and closes. */
    gui_ui_pointer_button(&ui, 110, 10, 0x110, 1);
    gui_ui_pointer_button(&ui, 110, 10, 0x110, 0);
    CHECK(ui.menu_open == (int)(menu - ui.widgets));
    actions = 0;
    press(&ui, 108, 0);
    press(&ui, 28, 0);
    gui_ui_pointer_button(&ui, menu->x + 3, menu->y + 3, 0x110, 1);
    CHECK(!actions && menu->visible && !menu->selected && ui.menu_pending);
    ui.menu_pending = 0;
    gui_key held;
    gui_key_translate(28, 0, 2, &held);
    gui_ui_key(&ui, &held);
    CHECK(!actions && menu->visible);
    press(&ui, 108, 0);
    press(&ui, 28, 0);
    CHECK(actions == 2 && ui.menu_open == -1);
    gui_menu_toggle(&ui, menu);
    ui.menu_pending = 0;
    press(&ui, 15, GUI_MOD_SHIFT);
    CHECK(menu->selected == menu->item_count - 1);
    press(&ui, 15, 0);
    CHECK(!menu->selected);
    press(&ui, 57, 0);
    CHECK(actions == 3 && ui.menu_open == -1);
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

    /* A million lines at the end of a document. */
    gui_ui_init(&ui, fonts);
    gui_widget* scroll = gui_scroll(&ui, 0, 0, 64, 324, NULL, NULL);
    scroll->content_height = 20000000;
    gui_focus(&ui, scroll);
    press(&ui, 107, 0);
    CHECK(scroll->offset == 20000000 - 320);
    press(&ui, 102, 0);
    CHECK(!scroll->offset);
    gui_focus(&ui, NULL);
    gui_scroll_to(scroll, scroll->content_height);
    gui_canvas_init(&canvas, pixels, 64, 324, 64);
    gui_ui_draw(&ui, &canvas);
    CHECK(pixels[316 * 64 + 58] == GUI_TEXT_SECONDARY);
    /* Only the first part of this tall view fits on the canvas. */
    scroll->height = 50004;
    scroll->content_height = 100000;
    gui_scroll_to(scroll, 0);
    gui_ui_draw(&ui, &canvas);
    CHECK(pixels[100 * 64 + 58] == GUI_TEXT_SECONDARY);
    gui_ui_free(&ui);
}

/* ---- clusters, words, pasted text and selections ---- */

#define ZHONG "\xe4\xb8\xad"
#define WEN "\xe6\x96\x87"
#define ACUTE "\xcc\x81"                                      /* U+0301 */
#define FAMILY "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7" /* woman, ZWJ, girl */
#define THUMB "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd"              /* thumbs up, skin tone */
#define FLAG_CN "\xf0\x9f\x87\xa8\xf0\x9f\x87\xb3"
#define FLAG_JP "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5"

static int word_is(const char* text, size_t offset, const char* expected)
{
    size_t from, to;
    gui_word_at(text, strlen(text), offset, &from, &to);
    return to - from == strlen(expected) && !memcmp(text + from, expected, to - from);
}

static int cleans_to(const char* text, size_t length, int single, const char* expected)
{
    size_t used;
    char* clean = gui_clean_text(text, length, single, &used);
    int same = clean && used == strlen(expected) && !strcmp(clean, expected);
    free(clean);
    return same;
}

static int command_of(uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    return gui_edit_command(&key);
}

/* Unicode 18.0.0 UAX #29. Each string in a row is one extended grapheme.
 * Concatenate before testing so the no-break and break cases interact. */
static void test_graphemes(void)
{
    static const char* const cases[][6] = {
        {"\r\n", "\r", "a", "\n", "\u0301"},                  /* GB3-5 */
        {"ᄀ각ᆨ", "ᄀ각", "힣ᆨ", "ᅡᅡ"},                    /* GB6-8 */
        {"a\u0308\u0301", "b\u200d", "中", "か\u3099", "ﾊﾞ"}, /* GB9 */
        {"\u0600A\u0903", "\u0600", "\t"},                    /* GB9a-b */
        {"\u094d\u093cक", "x"},                               /* GB9c also applies without a preceding consonant. */
        {"क्\u200dष", "क्क्त", "क्\u200c", "ष"},                  /* GB9c */
        {"👩🏽‍💻",
         "🧑🏾‍❤️‍💋‍🧑🏼",
         "👨‍👩‍👧‍👦",
         "x‍",
         "🙂"},                       /* GB11 */
        {"🇬🇧", "🇯🇵", "🇨", "!", "🇪🇺"}, /* GB12-13 */
        {"🇦🇧\u0301", "🇨🇩", "🇪‍", "🇫"},
        {"1️⃣", "☀︎", "☀️", "木\U000e0100", "🏴\U000e0067\U000e0062\U000e007f"},
        {"a", "\u200b", "b", "\u2066", "c"},
        {"\u0915\u093c", "\u0915", "\u0915\u094d\u093c\u0915"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++)
    {
        char line[256] = "";
        for (int j = 0; cases[i][j]; j++)
        {
            strcat(line, cases[i][j]);
        }
        size_t n = strlen(line), start = 0;
        for (int j = 0; cases[i][j]; j++)
        {
            size_t end = start + strlen(cases[i][j]);
            CHECK(gui_cluster_next(line, n, start) == end);
            CHECK(gui_cluster_previous(line, n, end) == start);
            for (size_t at = start; at < end; at++)
            {
                CHECK(gui_cluster_floor(line, n, at) == start);
                CHECK(gui_cluster_ceil(line, n, at) == (at == start ? start : end));
            }
            start = end;
        }
    }
    char long_mark[2048] = "a";
    for (int i = 0; i < 800; i++)
    {
        strcat(long_mark, ACUTE);
    }
    CHECK(!gui_cluster_previous(long_mark, strlen(long_mark), strlen(long_mark)));
    CHECK(gui_cluster_floor("a\x80\x80", 3, 2) == 2);
}

static void test_grapheme_grid(void)
{
    const char* examples[] = {
        "👨‍👩‍👧‍👦",
        "🧑🏾‍❤️‍💋‍🧑🏼",
        "🇯🇵",
        "👩🏽‍💻",
        "1️⃣",
        "❤️",
        "한",
        "か\u3099"
    };
    for (size_t i = 0; i < sizeof(examples) / sizeof(*examples); i++)
    {
        vt t;
        CHECK(!vt_init(&t, 4, 3));
        feed(&t, "abc");
        const char* text = examples[i];
        for (size_t j = 0; text[j]; j++)
        {
            vt_write(&t, (const uint8_t*)text + j, 1);
        }
        CHECK(t.y == 1 && t.x == 2 && t.screen[4].width == 2 && !t.screen[5].width);
        CHECK(!strcmp(row(&t, 1), text));
        CHECK(!vt_resize(&t, 6, 3));
        CHECK(!strncmp(row(&t, 0), "abc", 3) && !strcmp(row(&t, 0) + 3, text));
        feed(&t, "\b\b\033[2P");
        CHECK(t.x == 3 && !strcmp(row(&t, 0), "abc"));
        vt_free(&t);
    }
}

static void test_grapheme_draw(gui_fontset* ui, gui_fontset* mono)
{
    const char* samples[] =
        {"e\u0301", "한", "한", "힣", "か\u3099", "👩🏽‍💻", "🇬🇧", "1️⃣", "❤️", "🙂", "\U0010ffff"};
    for (size_t i = 0; i < sizeof(samples) / sizeof(*samples); i++)
    {
        const char* str = samples[i];
        size_t n = strlen(str);
        for (int face = 0; face < 2; face++)
        {
            gui_fontset* f = face ? ui : mono;
            gui_shaped shaped = {0};
            CHECK(!gui_shape(f, str, n, &shaped) && shaped.count && shaped.width > 0);
            for (size_t j = 0; j < shaped.count; j++)
            {
                CHECK(!shaped.glyphs[j].cluster && shaped.glyphs[j].id);
                if (i < 5)
                {
                    CHECK(shaped.glyphs[j].font < 2);
                }
            }
            gui_shaped_free(&shaped);
            int width = gui_text_width(f, str, n);
            CHECK(width <= gui_fontset_size(f) + 1);
            for (int x = 0; x <= width; x++)
            {
                size_t at = gui_text_offset_at(f, str, n, x);
                CHECK(!at || at == n);
            }
        }
    }
    for (const char* p = "ΩЖёあカ한─╬≤→✓"; *p;)
    {
        uint32_t cp;
        p += gui_utf8_next(p, strlen(p), &cp);
        if (cp != U'한')
        {
            CHECK(gui_fontset_cover(ui, cp) >= 0);
        }
    }
    uint32_t pixels[32 * 32] = {0};
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 32, 32, 32);
    uint32_t blank = gui_canvas_digest(&canvas);
    gui_draw_text(&canvas, ui, 2, 20, "\U0010ffff", 4, GUI_TEXT);
    uint32_t digest = gui_canvas_digest(&canvas);
    memset(pixels, 0, sizeof(pixels));
    gui_draw_text(&canvas, ui, 2, 20, "\U0010fffe", 4, GUI_TEXT);
    CHECK(digest != blank && digest != gui_canvas_digest(&canvas));
    memset(pixels, 0, sizeof(pixels));
    gui_draw_codepoint(&canvas, mono, 4, 20, 7, U'Ж', GUI_TEXT);
    CHECK(blank != gui_canvas_digest(&canvas));
    int outside = 0;
    for (int i = 0; i < 32 * 32; i++)
    {
        outside |= pixels[i] && (i % 32 < 4 || i % 32 >= 11);
    }
    CHECK(!outside);
    gui_draw_codepoint(&canvas, mono, 4, 20, 7, UINT32_MAX, GUI_TEXT);
    const char* mixed = "aאבג12ב";
    size_t n = strlen(mixed);
    for (size_t at = 0;; at = gui_cluster_next(mixed, n, at))
    {
        int x = gui_text_caret_x(ui, mixed, n, at);
        CHECK(gui_text_offset_at(ui, mixed, n, x) == at);
        if (at == n)
        {
            break;
        }
    }
}

static void test_edit_helpers(void)
{
    const char* text = "e" ACUTE ZHONG FAMILY THUMB FLAG_CN FLAG_JP "\n" ACUTE "x";
    size_t length = strlen(text), bounds[16], count = 0;
    for (size_t offset = 0; offset < length && count < 16; offset = gui_cluster_next(text, length, offset))
    {
        bounds[count++] = offset;
    }
    CHECK(count == 9); /* e', zhong, family, thumb, two flags, newline, a lone mark, x */
    CHECK(
        bounds[1] == 3 && bounds[2] == 6 && bounds[3] == 17 && bounds[4] == 25 && bounds[5] == 33 && bounds[6] == 41
        && bounds[7] == 42 && bounds[8] == 44
    );
    for (size_t index = 1; index < count; ++index)
    {
        CHECK(gui_cluster_previous(text, length, bounds[index]) == bounds[index - 1]);
        for (size_t offset = bounds[index - 1]; offset < bounds[index]; ++offset)
        {
            CHECK(gui_cluster_floor(text, length, offset) == bounds[index - 1]);
        }
    }
    CHECK(gui_cluster_previous(text, length, 0) == 0 && gui_cluster_next(text, length, length) == length);
    CHECK(gui_cluster_floor("\xff\xfe", 2, 1) == 1); /* bad bytes stand alone */

    const char* words = "foo_1 bar," ZHONG WEN "\xe3\x80\x82"
                        "next\n\nend";
    CHECK(word_is(words, 1, "foo_1") && word_is(words, 5, " ") && word_is(words, 8, "bar") && word_is(words, 9, ","));
    CHECK(word_is(words, 13, ZHONG WEN) && word_is(words, 16, "\xe3\x80\x82") && word_is(words, 20, "next"));
    CHECK(word_is(words, 23, "next")); /* behind the line's last word */
    CHECK(word_is(words, 24, "") && word_is(words, strlen(words), "end") && word_is("", 0, ""));

    CHECK(cleans_to("a\r\nb\rc\n", 7, 0, "a\nb\nc\n"));
    CHECK(cleans_to("\xef\xbb\xbfx\x1b[31my\x7f\xc2\x9bz\tq", 16, 0, "x[31myz\tq"));
    CHECK(cleans_to("a\0b\xff", 4, 0, "ab\xef\xbf\xbd"));
    CHECK(cleans_to("one\ntwo\tthree\r\n", 15, 1, "one two three"));

    CHECK(command_of(30, GUI_MOD_CTRL) == GUI_EDIT_ALL && command_of(46, GUI_MOD_CTRL) == GUI_EDIT_COPY);
    CHECK(command_of(45, GUI_MOD_CTRL) == GUI_EDIT_CUT && command_of(47, GUI_MOD_CTRL) == GUI_EDIT_PASTE);
    CHECK(command_of(44, GUI_MOD_CTRL) == GUI_EDIT_UNDO && command_of(21, GUI_MOD_CTRL) == GUI_EDIT_REDO);
    CHECK(command_of(44, GUI_MOD_CTRL | GUI_MOD_SHIFT) == GUI_EDIT_REDO);
    CHECK(command_of(110, GUI_MOD_SHIFT) == GUI_EDIT_PASTE && command_of(111, GUI_MOD_SHIFT) == GUI_EDIT_CUT);
    CHECK(command_of(46, 0) == GUI_EDIT_NONE && command_of(46, GUI_MOD_CTRL | GUI_MOD_ALT) == GUI_EDIT_NONE);
}

/* A clipboard of one buffer. */
struct fake_clip
{
    char text[8192];
    size_t length;
    int copies, asks, fail;
};

static int fake_clip_copy(void* context, const char* text, size_t length)
{
    struct fake_clip* clip = context;
    if (clip->fail)
    {
        return -1;
    }
    ++clip->copies;
    clip->length = length < sizeof(clip->text) ? length : sizeof(clip->text);
    memcpy(clip->text, text, clip->length);
    return 0;
}

static void fake_clip_paste(void* context)
{
    ++((struct fake_clip*)context)->asks;
}

static int clip_is(const struct fake_clip* clip, const char* text)
{
    return clip->length == strlen(text) && !memcmp(clip->text, text, clip->length);
}

static void test_entry_selection(gui_fontset* fonts)
{
    gui_ui ui;
    struct fake_clip clip = {0};
    gui_ui_init(&ui, fonts);
    ui.clipboard = (gui_clipboard){.copy = fake_clip_copy, .paste = fake_clip_paste, .context = &clip};
    gui_widget* entry = gui_entry(&ui, 0, 0, 300, 24, "one " ZHONG WEN " two", count_action, NULL);
    gui_secret secret = {.bytes = "word", .length = 4};
    gui_widget* field = gui_secret_field(&ui, 0, 30, 300, 24, &secret, NULL, NULL);
    gui_focus(&ui, entry);
    size_t from, to;
    press(&ui, 107, 0);             /* End */
    press(&ui, 105, GUI_MOD_SHIFT); /* Shift+Left, twice */
    press(&ui, 105, GUI_MOD_SHIFT);
    gui_entry_selection(entry, &from, &to);
    CHECK(from == 12 && to == 14);
    press(&ui, 46, GUI_MOD_CTRL);
    CHECK(clip.copies == 1 && clip_is(&clip, "wo"));
    press(&ui, 105, 0); /* Left goes to the selection's start */
    CHECK(entry->caret == 12 && !entry->marked);
    press(&ui, 102, GUI_MOD_SHIFT); /* Shift+Home, cut */
    clip.fail = 1;
    press(&ui, 45, GUI_MOD_CTRL);
    gui_entry_selection(entry, &from, &to);
    CHECK(from == 0 && to == 12 && !strcmp(entry->text, "one " ZHONG WEN " two") && clip_is(&clip, "wo"));
    clip.fail = 0;
    press(&ui, 45, GUI_MOD_CTRL);
    CHECK(clip.copies == 2 && clip_is(&clip, "one " ZHONG WEN " t") && !strcmp(entry->text, "wo") && !entry->caret);
    press(&ui, 46, GUI_MOD_CTRL); /* nothing selected: the clipboard stays */
    CHECK(clip.copies == 2);
    press(&ui, 30, GUI_MOD_CTRL);
    press(&ui, 47, GUI_MOD_CTRL);
    CHECK(clip.asks == 1 && !strcmp(entry->text, "wo")); /* the answer comes later */
    CHECK(gui_ui_paste(&ui, "new\n" ZHONG "\x1b\n", 9) == 1 && !strcmp(entry->text, "new " ZHONG));
    CHECK(gui_ui_paste(&ui, "again", 5) == 0); /* once per question */
    press(&ui, 30, GUI_MOD_CTRL);
    press(&ui, 45, 0); /* typing replaces the selection */
    CHECK(!strcmp(entry->text, "x") && entry->caret == 1);
    /* The limit cuts between clusters. */
    char large[GUI_ENTRY_LIMIT + 32];
    memset(large, 'a', sizeof(large));
    memcpy(large + GUI_ENTRY_LIMIT - 2, ZHONG, 3);
    press(&ui, 30, GUI_MOD_CTRL);
    press(&ui, 47, GUI_MOD_CTRL);
    gui_ui_paste(&ui, large, sizeof(large));
    CHECK(entry->length == GUI_ENTRY_LIMIT - 2);
    /* A paste with no room for even one cluster must leave the selection intact. */
    press(&ui, 105, GUI_MOD_SHIFT);
    press(&ui, 47, GUI_MOD_CTRL);
    CHECK(!gui_ui_paste(&ui, "\xf0\x9f\x98\x80", 4));
    gui_entry_selection(entry, &from, &to);
    CHECK(from == GUI_ENTRY_LIMIT - 3 && to == GUI_ENTRY_LIMIT - 2 && entry->length == to);

    gui_set_text(entry, "אבג");
    press(&ui, 107, 0);
    press(&ui, 106, GUI_MOD_SHIFT);
    CHECK(entry->marked && entry->mark == 6 && entry->caret == 4);
    press(&ui, 14, 0);
    CHECK(!strcmp(entry->text, "אב"));
    gui_set_text(entry, "👩💻");
    entry->caret = 4;
    CHECK(gui_ui_text_edit(&ui, &(gui_text_edit){.commit = "‍", .commit_length = 3}));
    CHECK(entry->caret == entry->length);
    press(&ui, 14, 0);
    CHECK(!entry->length);

    /* The mouse: a drag selects, a double click takes a word, a triple all. */
    gui_set_text(entry, "one " ZHONG WEN " two");
    int x4 = 8 + gui_text_caret_x(fonts, entry->text, entry->length, 4);
    int x10 = 8 + gui_text_caret_x(fonts, entry->text, entry->length, 10);
    CHECK(gui_ui_pointer_motion(&ui, x4, 10) == 0);
    gui_ui_pointer_button(&ui, x10, 10, 0x110, 1);
    ui.dirty = 0;
    gui_ui_pointer_cancel(&ui);
    CHECK(!ui.dirty && ui.drag == -1 && !gui_ui_pointer_motion(&ui, x4, 10) && entry->caret == 10);
    gui_ui_pointer_button(&ui, x10, 10, 0x110, 1);
    CHECK(gui_ui_pointer_motion(&ui, x4, 10) == 1);
    ui.dirty = 0;
    CHECK(gui_ui_pointer_motion(&ui, x4, 10) == 1 && !ui.dirty);
    gui_ui_pointer_button(&ui, x4, 10, 0x110, 0);
    gui_entry_selection(entry, &from, &to);
    CHECK(from == 4 && to == 10 && entry->caret == 4 && ui.drag == -1);
    gui_ui_pointer_button(&ui, x4 + 2, 10, 0x110, 1);
    gui_ui_pointer_button(&ui, x4 + 2, 10, 0x110, 0);
    CHECK(!entry->marked);
    gui_ui_pointer_button(&ui, x4 + 2, 10, 0x110, 2);
    gui_ui_pointer_motion(&ui, 0, 10);
    gui_ui_pointer_button(&ui, x4 + 2, 10, 0x110, 0);
    gui_entry_selection(entry, &from, &to);
    CHECK(from == 4 && to == 10);
    gui_ui_pointer_button(&ui, x4 + 2, 10, 0x110, 3);
    gui_ui_pointer_button(&ui, x4 + 2, 10, 0x110, 0);
    gui_entry_selection(entry, &from, &to);
    CHECK(from == 0 && to == entry->length);

    /* A password field has no selection and copies nothing. */
    int copies = clip.copies;
    gui_focus(&ui, field);
    press(&ui, 30, GUI_MOD_CTRL);
    press(&ui, 46, GUI_MOD_CTRL);
    press(&ui, 45, GUI_MOD_CTRL);
    press(&ui, 110, GUI_MOD_CTRL);
    gui_ui_pointer_button(&ui, 20, 40, 0x110, 2);
    gui_ui_pointer_button(&ui, 20, 40, 0x110, 0);
    press(&ui, 46, GUI_MOD_CTRL);
    CHECK(clip.copies == copies && secret.length == 4);
    gui_ui_free(&ui);
}

static int fail_pixel_size;
FT_Error __real_FT_Set_Pixel_Sizes(FT_Face face, FT_UInt width, FT_UInt height);

FT_Error __wrap_FT_Set_Pixel_Sizes(FT_Face face, FT_UInt width, FT_UInt height)
{
    if (fail_pixel_size)
    {
        fail_pixel_size = 0;
        return FT_Err_Out_Of_Memory;
    }
    return __real_FT_Set_Pixel_Sizes(face, width, height);
}

static void test_long_line(const char* directory)
{
    gui_fontset* fonts = gui_open_ui_fonts(directory, 256);
    const size_t count = 150000, length = 3 * count;
    char* line = malloc(length);
    CHECK(fonts && line);
    if (fonts && line)
    {
        for (size_t i = 0; i < length; i += 3)
        {
            memcpy(line + i, "\xe4\xb8\xad", 3);
        }
        const int width = (int)count * 256;
        gui_shaped shaped = {0};
        CHECK(!gui_shape(fonts, line, length, &shaped) && shaped.count == count);
        CHECK(shaped.width == (int64_t)width * 64);
        gui_shaped_free(&shaped);
        CHECK(gui_text_width(fonts, line, length) == width);
        CHECK(gui_text_caret_x(fonts, line, length, length - 3) == width - 256);
        CHECK(gui_text_offset_at(fonts, line, length, width - 255) == length - 3);
        gui_canvas canvas;
        uint32_t pixel;
        gui_canvas_init(&canvas, &pixel, 1, 1, 1);
        CHECK(gui_draw_text(&canvas, fonts, 2, 0, line, length, GUI_TEXT) == width);
    }
    free(line);
    gui_fontset_close(fonts);
}

static void test_lazy_faces(gui_fontset* ui)
{
    unsigned char truncated[28] = {0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 'h', 'e', 'a', 'd'};
    const unsigned char* bytes[] = {truncated};
    size_t sizes[] = {sizeof(truncated)};
    truncated[23] = 26;
    truncated[27] = 54;
    CHECK(!gui_fontset_open_memory(bytes, sizes, 1, 15) && errno == EINVAL);
    sizes[0] = 11;
    CHECK(!gui_fontset_open_memory(bytes, sizes, 1, 15) && errno == EINVAL);
    unsigned shaping, raster;
    CHECK(gui_fontset_ascent(ui) == 18 && gui_fontset_descent(ui) == 5);
    gui_fontset_faces(ui, &shaping, &raster);
    CHECK(!shaping && !raster);
    CHECK(gui_text_width(ui, "ABC", 3) > 0);
    gui_fontset_faces(ui, &shaping, &raster);
    CHECK(shaping == 1 && !raster);
    gui_canvas canvas;
    uint32_t pixels[64 * 32] = {0};
    gui_canvas_init(&canvas, pixels, 64, 32, 64);
    uint32_t empty = gui_canvas_digest(&canvas);
    gui_canvas_clip(&canvas, 80, 0, 1, 1);
    CHECK(gui_draw_text(&canvas, ui, 0, 18, "A", 1, GUI_TEXT) > 0);
    gui_fontset_faces(ui, &shaping, &raster);
    CHECK(!raster);
    gui_canvas_unclip(&canvas);
    fail_pixel_size = 1;
    gui_draw_text(&canvas, ui, 0, 18, "A", 1, GUI_TEXT);
    gui_fontset_faces(ui, &shaping, &raster);
    CHECK(!fail_pixel_size && !raster && gui_canvas_digest(&canvas) == empty);
    gui_draw_text(&canvas, ui, 0, 18, "A", 1, GUI_TEXT);
    CHECK(gui_canvas_digest(&canvas) != empty);
    unsigned cached, misses, remaining, attempts;
    gui_fontset_stats(ui, &cached, &misses);
    gui_canvas_clip(&canvas, 48, 0, 16, 32);
    gui_draw_text(&canvas, ui, 0, 18, "BC", 2, GUI_TEXT);
    gui_fontset_stats(ui, &remaining, &attempts);
    CHECK(attempts > misses && remaining == cached);
    gui_canvas_unclip(&canvas);
    gui_draw_text(&canvas, ui, 0, 18, "ABC", 3, GUI_TEXT);
    gui_fontset_faces(ui, &shaping, &raster);
    CHECK(shaping == 1 && raster == 1);
    CHECK(gui_fontset_cover(ui, 0x4e2d) == 1);
    gui_fontset_faces(ui, &shaping, &raster);
    CHECK(shaping == 2 && raster == 1);
    gui_draw_codepoint(&canvas, ui, 0, 18, 15, 0x4e2d, GUI_TEXT);
    gui_fontset_faces(ui, &shaping, &raster);
    CHECK(shaping == 2 && raster == 2);
    CHECK(gui_fontset_ascent(ui) == 18 && gui_fontset_descent(ui) == 5);
}

static void test_text(gui_fontset* ui, gui_fontset* mono)
{
    char changing[] = "iii";
    int narrow = gui_text_width(ui, changing, 3);
    memcpy(changing, "WWW", 3);
    CHECK(gui_text_width(ui, changing, 3) > narrow);
    CHECK(gui_text_width(ui, "iii", 3) == narrow);
    CHECK(gui_fontset_cover(ui, 'A') == 0 && gui_fontset_cover(ui, 0x4e2d) == 1);
    CHECK(gui_fontset_cover(mono, 0x4e2d) == 0 && gui_fontset_cover(mono, 0x3042) == 0);
    CHECK(gui_fontset_cover(mono, U'έ') == 1);
    CHECK(gui_fontset_cover(mono, 0x0e01) == -1); /* Thai is outside the subset */
    int cell = gui_fontset_advance(mono, 'M');
    CHECK(cell == 7);
    CHECK(gui_fontset_advance(mono, 0x4e2d) == 2 * cell && gui_fontset_advance(mono, 0xff21) == 2 * cell);
    CHECK(gui_fontset_line_height(mono) > 14 && gui_fontset_ascent(mono) > 0);
    gui_shaped shaped = {0};
    const char* mixed = "Hi \xe4\xb8\xad\xe6\x96\x87!";
    CHECK(gui_shape(ui, mixed, strlen(mixed), &shaped) == 0);
    CHECK(shaped.count == 6 && shaped.glyphs[0].font == 0 && shaped.glyphs[3].font == 1 && shaped.glyphs[5].font == 0);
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
    {
        ink += pixels[index] != 0xffffff;
    }
    CHECK(ink > 20);
    for (uint32_t codepoint = 0x4e00; codepoint < 0x9fa5; ++codepoint)
    {
        gui_draw_codepoint(&canvas, mono, 30, 20, 14, codepoint, 0x000000);
    }
    unsigned glyphs, misses;
    gui_fontset_stats(mono, &glyphs, &misses);
    CHECK(glyphs <= 4096 && misses > 0);
    gui_fill(&canvas, 0, 0, 64, 32, 0xffffff);
    gui_draw_codepoint(&canvas, mono, 2, 20, 14, 0x4e2d, 0x000000);
    CHECK(gui_canvas_digest(&canvas) == digest);
}

/* ---- the terminal's selection ---- */

static int selection_is(const term_select* select, const vt* term, const char* expected)
{
    size_t length;
    char* text = term_select_text(select, term, &length);
    int same = text ? length == strlen(expected) && !strcmp(text, expected) : !*expected;
    if (!same)
    {
        printf("selected: '%s'\n", text ? text : "(none)");
    }
    free(text);
    return same;
}

static int pastes_as(const char* text, int bracketed, const char* expected)
{
    size_t length;
    char* bytes = term_paste_bytes(text, strlen(text), bracketed, &length);
    int same = bytes && length == strlen(expected) && !memcmp(bytes, expected, length);
    free(bytes);
    return same;
}

static void test_terminal_select(void)
{
    vt term;
    term_select select;
    CHECK(vt_init(&term, 10, 3) == 0);
    feed(&term, "ls /tmp/a \r\n" ZHONG WEN "ok\r\nabcdefghijKLM");
    /* The last line wrapped, so the first scrolled off. */
    CHECK(term.history_total == 1 && vt_line(&term, 0) && vt_line(&term, 0)[0].codepoint == 'l');
    CHECK(!vt_line(&term, -1) && !vt_line(&term, 4) && vt_line(&term, 3)[2].codepoint == 'M');
    term_select_press(&select, &term, 0, 0, 0, 0, 1);
    CHECK(term_select_empty(&select) && selection_is(&select, &term, ""));
    term_select_drag(&select, &term, 0, 2, 2, 3);
    term_select_release(&select, &term);
    CHECK(selection_is(&select, &term, ZHONG WEN "ok\nabcdefghijKLM")); /* wrapped lines joined */
    CHECK(term_selected(&select, 1, 0) && term_selected(&select, 3, 2) && !term_selected(&select, 3, 3));
    /* An edge inside an ideograph takes all of it, from either side. */
    term_select_press(&select, &term, 0, 0, 0, 1, 1);
    term_select_drag(&select, &term, 0, 0, 3, 3);
    CHECK(select.from.col != 1 && select.to.col != 3);
    /* Words: double width ones, and paths whole. */
    term_select_press(&select, &term, 0, 0, 1, 1, 2);
    CHECK(selection_is(&select, &term, ZHONG WEN));
    term_select_press(&select, &term, 1, 0, 5, 5, 2);
    CHECK(selection_is(&select, &term, "/tmp/a"));
    term_select_drag(&select, &term, 1, 1, 4, 5);
    CHECK(selection_is(&select, &term, "/tmp/a\n" ZHONG WEN "ok"));
    term_select_press(&select, &term, 1, 0, 5, 5, 3);
    term_select_release(&select, &term);
    CHECK(selection_is(&select, &term, "ls /tmp/a"));
    /* Backwards; and output elsewhere keeps a selection, over it ends it. */
    term_select_press(&select, &term, 0, 0, 5, 6, 1);
    term_select_drag(&select, &term, 0, 0, 4, 4);
    term_select_release(&select, &term);
    CHECK(selection_is(&select, &term, "ok"));
    feed(&term, "\r\nmore\r\n");
    CHECK(!term_select_check(&select, &term) && selection_is(&select, &term, "ok"));
    feed(&term, "\x1b[H\x1b[2J");
    CHECK(!term_select_check(&select, &term)); /* it is in the scrollback now */
    term_select_press(&select, &term, 0, 0, 0, 0, 1);
    feed(&term, "text");
    term_select_drag(&select, &term, 0, 0, 3, 4);
    term_select_release(&select, &term);
    CHECK(selection_is(&select, &term, "text"));
    feed(&term, "\rT");
    CHECK(term_select_check(&select, &term) && term_select_empty(&select));
    /* Lines pushed out of the scrollback end a selection of them. */
    term_select_press(&select, &term, 0, 0, 0, 0, 1);
    term_select_drag(&select, &term, 0, 0, 3, 4);
    term_select_release(&select, &term);
    for (int index = 0; index < VT_SCROLLBACK + 8; ++index)
    {
        feed(&term, "\r\nz");
    }
    CHECK(term_select_check(&select, &term) && term_select_empty(&select));
    /* A wide character that did not fit leaves no blank in the text. */
    vt narrow;
    CHECK(vt_init(&narrow, 5, 3) == 0);
    feed(&narrow, "abcd" ZHONG "e");
    term_select_press(&select, &narrow, 0, 0, 0, 0, 1);
    term_select_drag(&select, &narrow, 0, 1, 4, 5);
    CHECK(selection_is(&select, &narrow, "abcd" ZHONG "e"));
    vt_free(&narrow);

    CHECK(pastes_as("a\nb\r\n", 0, "a\rb\r"));
    CHECK(pastes_as("\x1b", 1, ""));
    CHECK(pastes_as("x\x1b[201~rm\n", 1, "\x1b[200~x[201~rm\r\x1b[201~"));
    CHECK(!term.bracketed_paste);
    feed(&term, "\x1b[?2004h");
    CHECK(term.bracketed_paste);
    feed(&term, "\x1b[?2004l");
    CHECK(!term.bracketed_paste);
    vt_free(&term);
}

static void test_terminal_view(gui_fontset* ui, gui_fontset* mono)
{
    vt term;
    term_view view;
    CHECK(vt_init(&term, 20, 4) == 0);
    (void)ui;
    term_view_init(&view, NULL, mono, 20, 4);
    CHECK(view.cell_width == 7 && view.width == 20 * 7 + 2 * TERM_PAD + 2 * GUI_CONTENT_X);
    uint32_t* pixels = calloc((size_t)view.width * (size_t)view.height, 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, view.width, view.height, view.width);
    feed(
        &term,
        "\xe4\xb8\xad"
        "A"
    );
    term_view_draw(&view, &term, 0, NULL, &canvas, "Terminal");
    /* The ideograph's ink spans more than one cell; 'A' starts at cell 2. */
    int y0 = TERM_HEADER + TERM_PAD, x0 = GUI_CONTENT_X + TERM_PAD, min_x = 1 << 30, max_x = -1;
    for (int y = y0; y < y0 + view.cell_height; ++y)
    {
        for (int x = x0; x < x0 + 2 * view.cell_width; ++x)
        {
            if (pixels[y * view.width + x] != OK_THEME_TERM_BG)
            {
                min_x = x < min_x ? x : min_x;
                max_x = x > max_x ? x : max_x;
            }
        }
    }
    CHECK(max_x - min_x + 1 > view.cell_width);
    uint32_t digest = gui_canvas_digest(&canvas);
    term_view_draw(&view, &term, 0, NULL, &canvas, "Terminal");
    CHECK(gui_canvas_digest(&canvas) == digest);
    feed(&term, "\r\033(0bcdehioprs");
    term_view_draw(&view, &term, 0, NULL, &canvas, "Terminal");
    uint32_t cells[10] = {0};
    for (int i = 0; i < 10; ++i)
    {
        gui_canvas cell;
        gui_canvas_init(
            &cell,
            pixels + y0 * view.width + x0 + i * view.cell_width,
            view.cell_width,
            view.cell_height,
            view.width
        );
        cells[i] = gui_canvas_digest(&cell);
        for (int j = 0; j < i; ++j)
        {
            CHECK(cells[i] != cells[j]);
        }
    }
    free(pixels);
    vt_free(&term);
}

struct fake_fs
{
    char path[64];
    char data[256];
    size_t length;
    int exists, fail_load, fail_save, fail_sync, loads, saves;
};

static int fake_load(void* context, const char* path, char** data, size_t* length)
{
    struct fake_fs* fs = context;
    ++fs->loads;
    if (fs->fail_load)
    {
        return fs->fail_load;
    }
    if (!fs->exists || strcmp(path, fs->path))
    {
        return ENOENT;
    }
    *data = malloc(fs->length + 1);
    if (!*data)
    {
        return ENOMEM;
    }
    memcpy(*data, fs->data, fs->length);
    *length = fs->length;
    return 0;
}

static int fake_save(void* context, const char* path, const char* data, size_t length)
{
    struct fake_fs* fs = context;
    ++fs->saves;
    if (fs->fail_save)
    {
        return fs->fail_save;
    }
    snprintf(fs->path, sizeof(fs->path), "%s", path);
    memcpy(fs->data, data, length);
    fs->length = length;
    fs->exists = 1;
    return fs->fail_sync;
}

static void type(editor* ed, const char* text)
{
    for (const char* p = text; *p; ++p)
    {
        static const char keys[] = "..1234567890....qwertyuiop....asdfghjkl.....zxcvbnm";
        gui_key key;
        if (*p == '\n')
        {
            gui_key_translate(28, 0, 1, &key);
        }
        else if (*p == ' ')
        {
            gui_key_translate(57, 0, 1, &key);
        }
        else
        {
            const char* at = strchr(keys + 2, *p);
            gui_key_translate(at ? (uint32_t)(at - keys) : 0, 0, 1, &key);
        }
        editor_key(ed, &key);
    }
}

static void ctrl(editor* ed, uint32_t code)
{
    gui_key key;
    gui_key_translate(code, GUI_MOD_CTRL, 1, &key);
    editor_key(ed, &key);
}

struct pictures
{
    int w, h, slot;
    gui_buffer_age age[2];
    uint32_t* pixels;
};

/* Check both the reused buffer and what a consumer of only the damage sees. */
static void check_picture(struct pictures* pair, const gui_damage* damage, void (*draw)(void*, gui_canvas*), void* user)
{
    int w = pair->w, h = pair->h;
    size_t count = (size_t)w * (size_t)h;
    uint32_t* actual = pair->pixels + (size_t)pair->slot * count;
    uint32_t* shown = pair->pixels + 2 * count;
    uint32_t* full = shown + count;
    gui_canvas canvas;
    if (damage->count)
    {
        gui_canvas_init(&canvas, actual, w, h, w);
        gui_paint(&canvas, pair->age, pair->slot, damage, draw, user);
        pair->slot ^= 1;
        for (int i = 0; i < damage->count; ++i)
        {
            gui_rect r = damage->rects[i];
            for (int y = r.y; y < r.y + r.height; ++y)
            {
                memcpy(shown + y * w + r.x, actual + y * w + r.x, (size_t)r.width * 4);
            }
        }
    }
    gui_canvas_init(&canvas, full, w, h, w);
    draw(user, &canvas);
    CHECK(!damage->count || !memcmp(full, actual, count * 4));
    CHECK(!memcmp(full, shown, count * 4));
}

static void paint_editor(void* user, gui_canvas* canvas)
{
    editor_draw(user, canvas);
}

/* Model a positioned mark four pixels above the first line. */
static void paint_overhang(void* user, gui_canvas* canvas)
{
    editor* ed = user;
    editor_draw(ed, canvas);
    if (ed->length)
    {
        gui_fill(canvas, ed->text->x + 12, ed->text->y + 4, 2, 4, GUI_TEXT);
    }
}

struct terminal_case
{
    vt term;
    term_view view;
    term_select selection;
};

static void paint_terminal(void* user, gui_canvas* canvas)
{
    struct terminal_case* t = user;
    term_view_draw(&t->view, &t->term, 0, &t->selection, canvas, t->term.title);
}

static void test_damage(gui_fontset* fonts, gui_fontset* mono, const char* directory)
{
    gui_chrome chrome;
    CHECK(gui_chrome_open(&chrome, directory, "Test") == 0);
    struct fake_fs fs = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    struct pictures pair = {.w = 560, .h = 400 + GUI_CONTENT_Y};
    pair.pixels = calloc((size_t)pair.w * (size_t)pair.h, 16);
    CHECK(editor_init(&ed, fonts, &chrome, &io, pair.w, pair.h) == 0);
    editor_open(&ed, "/root/note.txt");
    gui_damage damage = {0};
    for (int i = 0; i < 17; ++i)
    {
        gui_damage_add(&damage, pair.w, pair.h, (gui_rect){i * 3, 0, 1, 1});
    }
    CHECK(damage.count == 1 && damage.rects[0].width == pair.w && damage.rects[0].height == pair.h);
    damage.count = 0;
    gui_damage_add(&damage, pair.w, pair.h, (gui_rect){0, 0, pair.w, pair.h});
    check_picture(&pair, &damage, paint_editor, &ed);
    const uint32_t codes[] = {30, 30, 42, 48, 105, 28, 30, 103, 108, 14, 111, 107};
    for (unsigned i = 0; i < sizeof(codes) / sizeof(codes[0]); ++i)
    {
        gui_key key;
        gui_key_translate(codes[i], i == 7 ? GUI_MOD_SHIFT : 0, i != 1, &key);
        damage.count = 0;
        editor_key_damage(&ed, &key, &damage);
        if (i == 1 || i == 2)
        {
            CHECK(!damage.count);
        }
        if (i == 3)
        {
            CHECK(damage.count == 1 && damage.rects[0].height == ed.text->height - 4);
        }
        if (i == 4)
        {
            CHECK(damage.count == 1 && damage.rects[0].height == gui_fontset_line_height(fonts) + 4);
        }
        check_picture(&pair, &damage, paint_editor, &ed);
    }
    editor_open(&ed, "/root/empty");
    editor_open(&ed, "/root/empty");
    type(&ed, "a");
    damage.count = 0;
    gui_damage_add(&damage, pair.w, pair.h, (gui_rect){0, 0, pair.w, pair.h});
    check_picture(&pair, &damage, paint_overhang, &ed);
    gui_key erase;
    gui_key_translate(14, 0, 1, &erase);
    damage.count = 0;
    editor_key_damage(&ed, &erase, &damage);
    CHECK(!ed.length);
    check_picture(&pair, &damage, paint_overhang, &ed);

    gui_key bracket;
    gui_key_translate(26, 0, 1, &bracket);
    editor_key(&ed, &bracket);
    type(&ed, "\nb\nc");
    gui_key_translate(27, 0, 1, &bracket);
    editor_key(&ed, &bracket);
    CHECK(!strcmp(ed.data, "[\n    b\n    c]"));
    damage.count = 0;
    gui_damage_add(&damage, pair.w, pair.h, (gui_rect){0, 0, pair.w, pair.h});
    check_picture(&pair, &damage, paint_editor, &ed);
    gui_key left;
    gui_key_translate(105, 0, 1, &left);
    for (int i = 0; i < 2; i++)
    {
        damage.count = 0;
        editor_key_damage(&ed, &left, &damage);
        CHECK(damage.count && damage.rects[0].height >= ed.text->height - 4);
        check_picture(&pair, &damage, paint_editor, &ed);
    }
    editor_free(&ed);
    free(pair.pixels);

    struct terminal_case t = {0};
    CHECK(vt_init(&t.term, 80, 18) == 0);
    term_view_init(&t.view, &chrome, mono, 80, 18);
    term_picture before = {.cells = calloc(80 * 18, sizeof(vt_cell))};
    pair = (struct pictures){.w = t.view.width, .h = t.view.height};
    pair.pixels = calloc((size_t)pair.w * (size_t)pair.h, 16);
    gui_preedit preedit = {.text = "test", .length = 4};
    const char* output[] = {
        "",
        "a",
        "b",
        "\033[31m",
        ZHONG,
        "\r\nline",
        "\033[10;1H",
        "",
        "",
        "",
        "",
        "\033]2;test\007",
        "\033[18;1H\r\n"
    };
    for (unsigned i = 0; i < sizeof(output) / sizeof(output[0]); ++i)
    {
        feed(&t.term, output[i]);
        if (i == 7)
        {
            term_select_press(&t.selection, &t.term, 0, 0, 0, 0, 2);
        }
        if (i == 8)
        {
            term_select_clear(&t.selection);
        }
        t.view.preedit = i == 9 ? &preedit : NULL;
        damage.count = 0;
        term_view_damage(&t.view, &t.term, 0, &t.selection, &before, &damage);
        if (i == 3)
        {
            CHECK(!damage.count);
        }
        if (i == 2 || i == 7 || i == 10)
        {
            CHECK(damage.count == 1 && damage.rects[0].height < 50);
        }
        check_picture(&pair, &damage, paint_terminal, &t);
    }
    free(pair.pixels);
    free(before.cells);
    vt_free(&t.term);
    gui_chrome_close(&chrome);
}

static void test_failed_open(gui_fontset* fonts)
{
    struct fake_fs fs = {.fail_load = EFBIG};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 400, 300 + GUI_CONTENT_Y));
    editor_open(&ed, "large");
    editor_save(&ed);
    CHECK(!fs.saves && !ed.path[0]);
    fs.fail_load = 0;
    editor_open(&ed, "note");
    type(&ed, "abc");
    editor_save(&ed);
    type(&ed, "d");
    fs.fail_load = EIO;
    int loads = fs.loads;
    editor_open(&ed, "other");
    CHECK(fs.loads == loads && ed.dirty && !strcmp(ed.data, "abcd"));
    editor_open(&ed, "third");
    type(&ed, "e");
    editor_open(&ed, "third");
    CHECK(fs.loads == loads);
    editor_open(&ed, "third");
    CHECK(fs.loads == loads + 1 && ed.dirty && ed.caret == 5 && !strcmp(ed.data, "abcde"));
    CHECK(!strcmp(ed.path, "note") && strstr(ed.message, "Open failed"));
    editor_undo(&ed);
    CHECK(!ed.dirty && !strcmp(ed.data, "abc"));
    editor_redo(&ed);
    fs.fail_load = EFBIG;
    editor_open(&ed, ed.path);
    editor_open(&ed, ed.path);
    CHECK(ed.dirty && !strcmp(ed.data, "abcde"));
    editor_save(&ed);
    CHECK(!strcmp(fs.path, "note") && fs.length == 5 && !memcmp(fs.data, "abcde", 5));
    fs.fail_load = ENOENT;
    editor_open(&ed, ed.path);
    CHECK(!strcmp(ed.data, "abcde"));
    fs.fail_load = 0;
    fs.length = 2;
    memcpy(fs.data, "\xe4\xb8", 2);
    editor_disk_changed(&ed);
    CHECK(!strcmp(ed.data, "abcde") && strstr(ed.message, "UTF-8"));
    memcpy(fs.data, "a\0", 2);
    editor_open(&ed, ed.path);
    CHECK(!strcmp(ed.data, "abcde") && strstr(ed.message, "UTF-8"));
    editor_undo(&ed);
    CHECK(!strcmp(ed.data, "abc") && ed.dirty);
    memcpy(fs.data, "中�", 6);
    fs.length = 6;
    editor_open(&ed, ed.path);
    editor_open(&ed, ed.path);
    CHECK(!strcmp(ed.data, "中�"));
    editor_free(&ed);
}

static void test_save_status(gui_fontset* fonts)
{
    struct fake_fs fs = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    type(&ed, "a");
    editor_save(&ed);
    type(&ed, "b");
    CHECK(!strstr(ed.status->text, "Saved"));
    fs.fail_sync = EIO;
    editor_save(&ed);
    CHECK(fs.length == 2 && !memcmp(fs.data, "ab", 2) && strstr(ed.status->text, "Save failed"));
    editor_undo(&ed);
    CHECK(ed.dirty && strstr(ed.status->text, "[modified]") && !strcmp(ed.data, "a"));
    editor_redo(&ed);
    CHECK(ed.dirty);
    fs.fail_sync = 0;
    editor_save(&ed);
    CHECK(!ed.dirty && strstr(ed.status->text, "Saved"));
    fs.fail_save = ESTALE;
    editor_save(&ed);
    CHECK(ed.dirty && ed.write_error == ESTALE && strstr(ed.status->text, "conflict"));
    /* Typing withdraws the question and its text. */
    editor_request_quit(&ed);
    CHECK(!ed.quit && strstr(ed.status->text, "Unsaved"));
    type(&ed, "c");
    CHECK(!strstr(ed.status->text, "Unsaved"));
    /* The failure belonged to the document that was given up. */
    editor_open(&ed, "note");
    editor_open(&ed, "note");
    CHECK(!ed.dirty && !ed.write_error);
    editor_request_quit(&ed);
    CHECK(ed.quit);
    editor_free(&ed);
}

static void test_editor(gui_fontset* fonts)
{
    struct fake_fs fs = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(editor_init(&ed, fonts, NULL, &io, 400, 300 + GUI_CONTENT_Y) == 0);
    editor_open(&ed, "/root/note.txt");
    CHECK(fs.loads == 1 && !strcmp(ed.message, "New file") && ed.length == 0 && !ed.dirty);
    ed.ui.dirty = 0;
    gui_key ignored;
    gui_key_translate(14, 0, 1, &ignored);
    editor_key(&ed, &ignored);
    CHECK(!ed.ui.dirty);
    gui_key_translate(111, 0, 1, &ignored);
    editor_key(&ed, &ignored);
    CHECK(!ed.ui.dirty);
    type(&ed, "hello\nworld");
    CHECK(ed.length == 11 && ed.dirty && !memcmp(ed.data, "hello\nworld", 11));
    gui_key key;
    gui_key_translate(103, 0, 1, &key); /* Up keeps the column */
    editor_key(&ed, &key);
    CHECK(ed.caret == 5);
    gui_key_translate(14, 0, 1, &key);
    editor_key(&ed, &key);
    CHECK(!memcmp(ed.data, "hell\nworld", 10) && ed.caret == 4);
    gui_key_translate(16, GUI_MOD_CTRL, 2, &key);
    editor_key(&ed, &key);
    CHECK(!ed.quit_armed && !ed.quit);
    editor_request_quit(&ed);
    CHECK(!ed.quit && ed.dirty && strstr(ed.status->text, "Unsaved changes"));
    editor_key(&ed, &key); /* A repeat cannot confirm the close. */
    CHECK(!ed.quit && ed.quit_armed);
    ctrl(&ed, 31); /* Ctrl+S */
    CHECK(fs.saves == 1 && fs.length == 10 && !ed.dirty && !strcmp(ed.message, "Saved. 10 bytes"));
    editor_request_quit(&ed);
    CHECK(ed.quit);
    ed.quit = 0;
    fs.fail_save = EIO;
    type(&ed, "x");
    ctrl(&ed, 31);
    CHECK(ed.dirty && !strcmp(ed.message, "Save failed. Check space or use Save As."));
    fs.fail_save = 0;
    /* Reload through the menu: F10, Down, Enter. */
    gui_key_translate(68, 0, 1, &key);
    editor_key(&ed, &key);
    CHECK(ed.ui.menu_open >= 0);
    editor_focus(&ed, 0);
    editor_focus(&ed, 1);
    CHECK(ed.ui.menu_open == -1 && !ed.menu->visible);
    editor_key(&ed, &key);
    gui_key_translate(108, 0, 1, &key);
    editor_key(&ed, &key);
    gui_key_translate(28, 0, 1, &key);
    editor_key(&ed, &key);
    CHECK(ed.dirty && fs.loads == 1);
    editor_open(&ed, ed.path);
    CHECK(
        ed.ui.menu_open < 0 && fs.loads == 2 && ed.length == 10 && !ed.dirty && !strcmp(ed.message, "Opened 10 bytes")
    );

    /* CJK content: Backspace removes one code point. */
    memcpy(fs.data, "\xe4\xb8\xad\xe6\x96\x87", 6);
    fs.length = 6;
    editor_open(&ed, "/root/note.txt");
    gui_key_translate(107, 0, 1, &key);
    editor_key(&ed, &key);
    gui_key_translate(14, 0, 1, &key);
    editor_key(&ed, &key);
    CHECK(ed.length == 3 && ed.caret == 3);
    uint32_t* pixels = calloc(400 * 300, 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 400, 300, 400);
    editor_draw(&ed, &canvas);
    uint32_t digest = gui_canvas_digest(&canvas);
    editor_draw(&ed, &canvas);
    CHECK(digest == gui_canvas_digest(&canvas));
    ctrl(&ed, 16);
    CHECK(!ed.quit && ed.quit_armed);
    editor_paste_failed(&ed, EPERM);
    editor_request_quit(&ed);
    CHECK(!ed.quit && ed.quit_armed);
    ctrl(&ed, 16);
    CHECK(!ed.quit);
    ed.quit_shown = ed.quit_warning;
    editor_request_quit(&ed);
    CHECK(!ed.quit);
    ctrl(&ed, 16);
    CHECK(ed.quit);
    free(pixels);
    editor_free(&ed);
}

static void editor_press(editor* ed, uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    editor_key(ed, &key);
}

static int document_is(const editor* ed, const char* text)
{
    return ed->length == strlen(text) && !memcmp(ed->data, text, ed->length);
}

/* The window point of a byte offset on line `line`. */
static void point_of(const editor* ed, int line, size_t start, size_t offset, int* x, int* y)
{
    const gui_widget* text = ed->text;
    size_t end = start;
    while (end < ed->length && ed->data[end] != '\n')
    {
        ++end;
    }
    *x = text->x + 2 + 6 + ed->gutter + gui_text_caret_x(ed->fonts, ed->data + start, end - start, offset - start);
    *y = text->y + 2 + 6 + line * (gui_fontset_line_height(ed->fonts) + 2) + 4;
}

/* The text changes while the button that selected it is still down: what the
 * drag extends is gone, and the selection never leaves the document. */
static void test_editor_drag(gui_fontset* fonts)
{
    struct fake_fs fs = {.path = "/root/short.txt", .data = "ab", .length = 2, .exists = 1};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(editor_init(&ed, fonts, NULL, &io, 400, 300 + GUI_CONTENT_Y) == 0);
    editor_open(&ed, "/root/note.txt");
    type(&ed, "one two\nthree four\nlast");
    int x0, y0, x1, y1;
    point_of(&ed, 0, 0, 4, &x0, &y0);
    point_of(&ed, 2, 19, 23, &x1, &y1);
    for (int way = 0; way < 3; ++way)
    {
        editor_pointer_button(&ed, x1, y1, 0x110, 3);
        CHECK(ed.mark == 19 && ed.caret == 23);
        if (way == 0)
        {
            editor_press(&ed, 111, 0); /* Delete */
        }
        else if (way == 1)
        {
            editor_press(&ed, 44, GUI_MOD_CTRL); /* undo, back to the empty document */
        }
        else
        {
            editor_open(&ed, "/root/short.txt");
            editor_open(&ed, "/root/short.txt");
        }
        CHECK(ed.length < 23);
        editor_pointer_motion(&ed, x1 + 1, y1);
        CHECK(ed.mark <= ed.length && ed.caret <= ed.length);
        editor_pointer_motion(&ed, x0, y0);
        CHECK(ed.mark <= ed.length && ed.caret <= ed.length);
        editor_pointer_button(&ed, x0, y0, 0x110, 0);
        const size_t length = ed.length;
        type(&ed, "z");
        CHECK(ed.length <= length + 1);
        const char* fresh = way ? "/root/second.txt" : "/root/first.txt";
        editor_open(&ed, fresh);
        editor_open(&ed, fresh);
        type(&ed, "one two\nthree four\nlast");
    }
    editor_free(&ed);
}

static void test_editor_selection(gui_fontset* fonts)
{
    struct fake_fs fs = {0};
    struct fake_clip clip = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    size_t from, to;
    CHECK(editor_init(&ed, fonts, NULL, &io, 400, 300 + GUI_CONTENT_Y) == 0);
    ed.ui.clipboard = (gui_clipboard){.copy = fake_clip_copy, .paste = fake_clip_paste, .context = &clip};
    editor_open(&ed, "/root/note.txt");
    type(&ed, "one two\nthree");
    editor_press(&ed, 103, GUI_MOD_SHIFT); /* Shift+Up: "two" from column 5 on, and the line end */
    editor_selection(&ed, &from, &to);
    CHECK(from == 5 && to == 13);
    editor_press(&ed, 46, GUI_MOD_CTRL);
    CHECK(clip_is(&clip, "wo\nthree") && document_is(&ed, "one two\nthree"));
    size_t start = from, end = to, before_cut = ed.length;
    int changes = ed.change_count;
    clip.fail = 1;
    editor_press(&ed, 45, GUI_MOD_CTRL);
    editor_selection(&ed, &from, &to);
    CHECK(from == start && to == end && ed.length == before_cut && ed.change_count == changes);
    CHECK(strstr(ed.status->text, "Copy failed"));
    clip.fail = 0;
    editor_press(&ed, 45, GUI_MOD_CTRL);
    CHECK(document_is(&ed, "one t") && ed.caret == 5);
    editor_press(&ed, 47, GUI_MOD_CTRL);
    CHECK(clip.asks == 1);
    editor_paste(&ed, "A\r\n" ZHONG "\x1b", 7);
    CHECK(document_is(&ed, "one tA\n" ZHONG));
    /* Undo goes back change by change, redo forward, and dirty follows. */
    ctrl(&ed, 31);
    CHECK(!ed.dirty);
    ctrl(&ed, 44);
    CHECK(document_is(&ed, "one t") && ed.dirty);
    ctrl(&ed, 44);
    editor_selection(&ed, &from, &to);
    CHECK(document_is(&ed, "one two\nthree") && from == 5 && to == 13);
    ctrl(&ed, 21);
    ctrl(&ed, 21);
    CHECK(document_is(&ed, "one tA\n" ZHONG) && !ed.dirty); /* the saved text again */
    ctrl(&ed, 21);
    CHECK(!strcmp(ed.message, "Nothing to redo"));
    for (int index = 0; index < 6; ++index)
    {
        ctrl(&ed, 44);
    }
    CHECK(document_is(&ed, "") && !strcmp(ed.message, "Nothing to undo"));
    type(&ed, "x"); /* a change ends the redo, and the saved text is out of reach */
    ctrl(&ed, 21);
    CHECK(document_is(&ed, "x") && ed.dirty);
    ctrl(&ed, 44);
    CHECK(ed.dirty);
    /* Backspaces join; a caret move starts a new entry. */
    type(&ed, "abcd");
    editor_press(&ed, 14, 0);
    editor_press(&ed, 14, 0);
    CHECK(document_is(&ed, "ab"));
    ctrl(&ed, 44);
    CHECK(document_is(&ed, "abcd"));
    editor_press(&ed, 105, 0);
    type(&ed, "e");
    gui_key mark = {.sym = GUI_KEY_CHAR, .pressed = 1, .utf8 = ACUTE};
    editor_key(&ed, &mark);
    CHECK(document_is(&ed, "abce" ACUTE "d"));
    editor_press(&ed, 14, 0); /* the letter with its mark */
    CHECK(document_is(&ed, "abcd"));
    ctrl(&ed, 30);
    editor_press(&ed, 111, 0);
    CHECK(document_is(&ed, ""));

    const char* joined = "a👩🏽‍💻🇫🇷";
    editor_press(&ed, 47, GUI_MOD_CTRL);
    editor_paste(&ed, joined, strlen(joined));
    editor_press(&ed, 105, GUI_MOD_SHIFT);
    CHECK(ed.marked && ed.caret == strlen(joined) - 8);
    editor_press(&ed, 111, 0);
    editor_press(&ed, 14, 0);
    CHECK(document_is(&ed, "a"));
    editor_press(&ed, 14, 0);

    char rtl[1200];
    for (size_t j = 0; j < sizeof(rtl); j += 2)
    {
        memcpy(rtl + j, "א", 2);
    }
    editor_press(&ed, 47, GUI_MOD_CTRL);
    editor_paste(&ed, rtl, sizeof(rtl));
    editor_press(&ed, 106, GUI_MOD_SHIFT);
    CHECK(ed.marked && ed.mark == sizeof(rtl) && ed.caret == sizeof(rtl) - 2);
    editor_press(&ed, 105, 0);
    CHECK(!ed.marked && ed.caret == sizeof(rtl));
    ctrl(&ed, 30);
    editor_press(&ed, 111, 0);

    /* The mouse. */
    type(&ed, "one two\nthree four\nlast");
    int x0, y0, x1, y1;
    point_of(&ed, 0, 0, 4, &x0, &y0);
    point_of(&ed, 1, 8, 13, &x1, &y1);
    editor_pointer_button(&ed, x0, y0, 0x110, 1);
    editor_pointer_motion(&ed, x1, y1);
    editor_pointer_button(&ed, x1, y1, 0x110, 0);
    editor_selection(&ed, &from, &to);
    CHECK(from == 4 && to == 13);
    editor_pointer_button(&ed, x0 + 3, y0, 0x110, 2); /* words, dragged on */
    editor_selection(&ed, &from, &to);
    CHECK(from == 4 && to == 7);
    editor_pointer_motion(&ed, x1 - 8, y1);
    editor_selection(&ed, &from, &to);
    CHECK(from == 4 && to == 13);
    editor_pointer_button(&ed, x1, y1, 0x110, 0);
    editor_pointer_button(&ed, x1, y1, 0x110, 3);
    editor_pointer_button(&ed, x1, y1, 0x110, 0);
    editor_selection(&ed, &from, &to);
    CHECK(from == 8 && to == 19);
    /* Drawing a selection inverts, and is the same twice. */
    uint32_t* pixels = calloc((size_t)400 * (300 + GUI_CONTENT_Y), 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 400, 300 + GUI_CONTENT_Y, 400);
    editor_draw(&ed, &canvas);
    uint32_t digest = gui_canvas_digest(&canvas);
    CHECK(
        pixels[(size_t)y1 * 400 + (size_t)(ed.text->x + ed.gutter + 8)] == OK_THEME_INK
        || pixels[(size_t)(y1 - 3) * 400 + (size_t)(ed.text->x + ed.gutter + 8)] == OK_THEME_INK
    );
    editor_draw(&ed, &canvas);
    CHECK(gui_canvas_digest(&canvas) == digest);
    free(pixels);

    /* Limits: a paste beyond the document's size changes nothing, and a
     * failed one says why. */
    char* huge = malloc(EDITOR_MAX_DOCUMENT);
    memset(huge, 'h', EDITOR_MAX_DOCUMENT);
    size_t length = ed.length;
    editor_press(&ed, 107, 0);
    editor_press(&ed, 47, GUI_MOD_CTRL);
    editor_paste(&ed, huge, EDITOR_MAX_DOCUMENT);
    CHECK(ed.length == length && !strcmp(ed.message, "Document too large"));
    free(huge);
    editor_press(&ed, 47, GUI_MOD_CTRL);
    editor_paste_failed(&ed, ETIMEDOUT);
    CHECK(strstr(ed.message, "did not answer") && ed.ui.paste_target == -1);
    /* The history is bounded. */
    for (int index = 0; index < EDITOR_MAX_CHANGES + 20; ++index)
    {
        type(&ed, "\n");
    }
    CHECK(ed.change_count == EDITOR_MAX_CHANGES);
    for (int index = 0; index < EDITOR_MAX_CHANGES; ++index)
    {
        ctrl(&ed, 44);
    }
    CHECK(ed.change_at == 0 && ed.dirty && ed.length == length + 20);
    editor_free(&ed);
}

/* ---- Files with a fake file system ---- */

struct fake_tree
{
    char names[16][96];
    char dirs[16][96]; /* parent path of each name */
    int directory[16];
    int size[16];
    int count;
    char opened[256];
    char log[512];
};

static int fake_index(struct fake_tree* tree, const char* path)
{
    for (int index = 0; index < tree->count; ++index)
    {
        char full[256];
        files_join(full, sizeof(full), tree->dirs[index], tree->names[index]);
        if (!strcmp(full, path))
        {
            return index;
        }
    }
    return -1;
}

static void split(const char* path, char* dir, char* name)
{
    const char* slash = strrchr(path, '/');
    snprintf(name, 96, "%s", slash + 1);
    snprintf(dir, 96, "%.*s", (int)(slash == path ? 1 : slash - path), path);
}

static int fake_add(struct fake_tree* tree, const char* path, int directory)
{
    if (fake_index(tree, path) >= 0)
    {
        return EEXIST;
    }
    if (strlen(strrchr(path, '/') + 1) > 31)
    {
        return ENAMETOOLONG; /* the fake has the old kernel's limit */
    }
    split(path, tree->dirs[tree->count], tree->names[tree->count]);
    tree->directory[tree->count++] = directory;
    return 0;
}

static int fake_list(void* context, const char* path, files_entry** entries, size_t* count)
{
    struct fake_tree* tree = context;
    *entries = calloc(16, sizeof(files_entry));
    *count = 0;
    for (int index = 0; index < tree->count; ++index)
    {
        if (!strcmp(tree->dirs[index], path))
        {
            files_entry* entry = &(*entries)[(*count)++];
            snprintf(entry->name, sizeof(entry->name), "%s", tree->names[index]);
            entry->directory = tree->directory[index];
            entry->size = tree->directory[index] ? 4096 : strlen(tree->names[index]);
            if (tree->size[index])
            {
                entry->size = tree->size[index];
            }
        }
    }
    return 0;
}

static int fake_copy(void* c, const char* from, const char* to)
{
    struct fake_tree* tree = c;
    strcat(tree->log, "copy;");
    return fake_index(tree, from) < 0 ? ENOENT : fake_add(tree, to, 0);
}

static int fake_rename(void* c, const char* from, const char* to)
{
    struct fake_tree* tree = c;
    int index = fake_index(tree, from);
    if (index < 0)
    {
        return ENOENT;
    }
    if (fake_index(tree, to) >= 0)
    {
        return EEXIST;
    }
    char dir[96], name[96];
    split(to, dir, name);
    if (strlen(name) > 31)
    {
        return ENAMETOOLONG;
    }
    snprintf(tree->names[index], 96, "%s", name);
    strcat(tree->log, "rename;");
    return 0;
}

static int fake_remove(void* c, const char* path, int directory)
{
    struct fake_tree* tree = c;
    int index = fake_index(tree, path);
    if (index < 0 || tree->directory[index] != directory)
    {
        return ENOENT;
    }
    tree->directory[index] = tree->directory[tree->count - 1];
    memcpy(tree->names[index], tree->names[tree->count - 1], 96);
    memcpy(tree->dirs[index], tree->dirs[tree->count - 1], 96);
    --tree->count;
    strcat(tree->log, "remove;");
    return 0;
}

static int fake_mkdir(void* c, const char* path)
{
    return fake_add(c, path, 1);
}

static int fake_open(void* c, const char* path)
{
    snprintf(((struct fake_tree*)c)->opened, 256, "%s", path);
    return 0;
}

static void press_mod(files_app* app, uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    files_key(app, &key);
}

static void test_files(gui_fontset* fonts)
{
    static struct fake_tree tree;
    fake_add(&tree, "/root/notes.txt", 0);
    fake_add(&tree, "/root/b.txt", 0);
    fake_add(&tree, "/root/docs", 1);
    fake_add(&tree, "/root/docs/inner.txt", 0);
    files_io io = {
        .list = fake_list,
        .copy = fake_copy,
        .rename = fake_rename,
        .remove = fake_remove,
        .mkdir = fake_mkdir,
        .open = fake_open,
        .context = &tree
    };
    static files_app app;
    CHECK(files_init(&app, fonts, NULL, &io, 560, 420 + GUI_CONTENT_Y) == 0);
    files_reveal(&app, "/root", "notes.txt");
    CHECK(app.list->selected == 2 && !strcmp(app.name_entry->text, "notes.txt"));
    gui_focus(&app.ui, app.name_entry);
    gui_set_text(app.name_entry, "a👨‍👩‍👧‍👦");
    press_mod(&app, 107, 0);
    press_mod(&app, 105, GUI_MOD_SHIFT);
    CHECK(app.name_entry->caret == 1 && app.name_entry->marked);
    press_mod(&app, 111, 0);
    CHECK(!strcmp(app.name_entry->text, "a"));
    gui_focus(&app.ui, app.list);
    files_chdir(&app, "/root");
    /* Folders first, then names in byte order; the name field follows the selection. */
    CHECK(
        app.count == 3 && !strcmp(app.entries[0].name, "docs") && !strcmp(app.entries[1].name, "b.txt")
        && !strcmp(app.entries[2].name, "notes.txt")
    );
    CHECK(!strcmp(app.name_entry->text, "docs") && !strcmp(app.message, "3 entries"));
    app.ui.dirty = 0;
    files_wheel(&app, app.list->x + 2, app.list->y + 2, -1);
    CHECK(!app.ui.dirty && !app.list->top);
    /* Size changes reorder the list, but the same file should stay marked. */
    press_mod(&app, 31, GUI_MOD_CTRL);
    CHECK(!strcmp(app.entries[1].name, "notes.txt"));
    press_mod(&app, 108, 0);
    press_mod(&app, 57, 0);
    press_mod(&app, 103, GUI_MOD_CTRL);
    tree.size[0] = 1;
    files_refresh(&app);
    CHECK(app.marked == 1 && app.entries[2].selected && !strcmp(app.entries[2].name, "notes.txt"));
    press_mod(&app, 30, GUI_MOD_CTRL);
    CHECK(app.marked == app.count);
    press_mod(&app, 108, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    CHECK(app.marked == app.count);
    press_mod(&app, 102, 0);
    CHECK(!app.marked);
    press_mod(&app, 31, GUI_MOD_CTRL);
    press_mod(&app, 31, GUI_MOD_CTRL);
    gui_focus(&app.ui, app.name_entry);
    press_mod(&app, 30, GUI_MOD_CTRL);
    press_mod(&app, 45, GUI_MOD_CTRL); /* No clipboard installed. */
    CHECK(!strcmp(app.message, "Copy failed") && !strcmp(app.name_entry->text, "docs") && app.name_entry->marked);
    gui_focus(&app.ui, app.list);
    press_mod(&app, 28, 0); /* Enter opens the folder */
    CHECK(!strcmp(app.cwd, "/root/docs") && app.count == 1);
    press_mod(&app, 14, 0); /* Backspace: the parent */
    CHECK(!strcmp(app.cwd, "/root") && app.count == 3);
    files_chdir(&app, "/root/docs/./..");
    CHECK(!strcmp(app.cwd, "/root") && app.count == 3);
    files_chdir(&app, "/root/../..//root/docs/");
    CHECK(!strcmp(app.cwd, "/root/docs"));
    files_chdir(&app, "/root");
    press_mod(&app, 107, 0); /* End: notes.txt */
    CHECK(!strcmp(app.name_entry->text, "notes.txt"));
    press_mod(&app, 28, 0);
    CHECK(!strcmp(tree.opened, "/root/notes.txt") && strstr(app.message, "in the editor"));
    /* Copy to the name field's text. */
    gui_set_text(app.name_entry, "copy.txt");
    press_mod(&app, 63, 0); /* F5 */
    CHECK(
        app.count == 4 && !strcmp(app.message, "Copied to copy.txt")
        && !strcmp(app.entries[app.list->selected].name, "copy.txt")
    );
    gui_set_text(app.name_entry, "copy.txt");
    press_mod(&app, 63, 0);
    CHECK(!strcmp(app.message, "The new name is the same"));
    gui_set_text(app.name_entry, "b.txt");
    press_mod(&app, 63, 0);
    CHECK(!strcmp(app.message, "Destination already exists"));
    /* Rename the selection; a name the fake refuses as too long. */
    gui_set_text(app.name_entry, "renamed.txt");
    press_mod(&app, 60, 0); /* F2 */
    CHECK(!strcmp(app.message, "Renamed to renamed.txt") && fake_index(&tree, "/root/renamed.txt") >= 0);
    gui_set_text(app.name_entry, "a-name-that-is-longer-than-31-bytes.txt");
    press_mod(&app, 60, 0);
    CHECK(!strcmp(app.message, "Name too long. Try a shorter name."));
    /* Delete asks once; moving the selection cancels the question. */
    int before = tree.count;
    gui_focus(&app.ui, app.list);
    press_mod(&app, 57, 0); /* Mark the file and move only the cursor. */
    press_mod(&app, 103, GUI_MOD_CTRL);
    press_mod(&app, 111, 0);
    CHECK(strstr(app.message, "renamed.txt") && app.confirm_delete >= 0);
    files_pointer_button(&app, app.list->x + 5, app.list->y + app.list->height - 5, 0x110, 1);
    CHECK(app.confirm_delete == -1 && !strstr(app.message, "Press Delete again"));
    press_mod(&app, 111, 0);
    press_mod(&app, 108, 0);
    CHECK(app.confirm_delete == -1 && !strstr(app.message, "Press Delete again"));
    gui_focus(&app.ui, app.delete_button);
    press_mod(&app, 28, 0);
    CHECK(gui_focused(&app.ui) == app.list && app.confirm_delete >= 0);
    press_mod(&app, 1, 0);
    CHECK(app.confirm_delete == -1 && tree.count == before);
    press_mod(&app, 111, 0);
    CHECK(strstr(app.message, "Press Delete again") && tree.count == before);
    gui_widget* remove = app.delete_button;
    int x = remove->x + 2, y = remove->y + 2;
    files_pointer_button(&app, x, y, 0x110, 1);
    CHECK(remove->pressed);
    gui_ui_pointer_cancel(&app.ui);
    files_pointer_button(&app, x, y, 0x110, 0);
    CHECK(!remove->pressed && tree.count == before);
    gui_key repeat;
    gui_key_translate(57, 0, 2, &repeat);
    files_key(&app, &repeat);
    gui_key_translate(28, 0, 2, &repeat);
    files_key(&app, &repeat);
    CHECK(app.confirm_delete == app.list->selected && tree.count == before);
    gui_focus(&app.ui, app.list);
    /* Whatever replaces the question withdraws it: opening, a refusal, Esc. */
    press_mod(&app, 107, 0); /* End: a file */
    press_mod(&app, 111, 0);
    CHECK(app.confirm_delete == app.list->selected && !app.entries[app.list->selected].directory);
    press_mod(&app, 28, 0);
    CHECK(strstr(app.message, "in the editor") && app.confirm_delete == -1);
    press_mod(&app, 111, 0);
    CHECK(strstr(app.message, "Press Delete again") && tree.count == before);
    gui_set_text(app.name_entry, app.entries[app.list->selected].name);
    press_mod(&app, 60, 0);
    CHECK(!strcmp(app.message, "The new name is the same") && app.confirm_delete == -1);
    press_mod(&app, 111, 0);
    CHECK(strstr(app.message, "Press Delete again") && tree.count == before);
    press_mod(&app, 1, 0);
    CHECK(!*app.message && app.confirm_delete == -1);
    press_mod(&app, 103, 0);
    press_mod(&app, 108, 0);
    press_mod(&app, 111, 0);
    CHECK(tree.count == before);
    press_mod(&app, 111, 0);
    CHECK(tree.count == before - 1 && !strncmp(app.message, "Moved to Trash: ", 16));
    /* A new folder from the name field (F7); a slash is refused. */
    gui_set_text(app.name_entry, "archive");
    press_mod(&app, 65, 0);
    CHECK(!strcmp(app.message, "Created folder archive") && app.entries[app.list->selected].directory);
    gui_set_text(app.name_entry, "a/b");
    press_mod(&app, 65, 0);
    CHECK(strstr(app.message, "without /") != NULL);
    char joined[16];
    CHECK(files_join(joined, sizeof(joined), "/", "x") == 0 && !strcmp(joined, "/x"));
    CHECK(files_join(joined, sizeof(joined), "/a-long-directory", "x") == -1);
    uint32_t* pixels = calloc(560 * 420, 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 560, 420, 560);
    files_draw(&app, &canvas);
    uint32_t digest = gui_canvas_digest(&canvas);
    files_draw(&app, &canvas);
    CHECK(digest == gui_canvas_digest(&canvas));
    /* A path without a slash starts at the folder on the screen. */
    files_chdir(&app, "/root");
    gui_set_text(app.path_entry, "docs");
    gui_focus(&app.ui, app.path_entry);
    press_mod(&app, 28, 0);
    CHECK(!strcmp(app.cwd, "/root/docs"));
    /* A refusal leaves nothing to retry; a write that failed does. */
    app.write_error = EIO;
    press_mod(&app, 16, GUI_MOD_CTRL);
    CHECK(!app.quit && strstr(app.message, "Write failed"));
    app.write_error = EACCES;
    press_mod(&app, 16, GUI_MOD_CTRL);
    CHECK(app.quit);
    free(pixels);
    files_free(&app);
}

/* ---- Logs with fake files ---- */

struct fake_logs
{
    const char* path;
    char data[512];
    logs_identity identity;
    int reads, sizes, failures, error, read_error;
    char step[8];
};

static int fake_size(void* context, const char* path, unsigned long long* size, logs_identity* identity)
{
    struct fake_logs* logs = context;
    *identity = logs->identity;
    ++logs->sizes;
    if (strcmp(path, logs->path))
    {
        return ENOENT;
    }
    *size = strlen(logs->data);
    return 0;
}

static int fake_read(void* context, const char* path, char** data, size_t* length)
{
    struct fake_logs* logs = context;
    ++logs->reads;
    if (logs->read_error)
    {
        return logs->read_error;
    }
    if (strcmp(path, logs->path))
    {
        return ENOENT;
    }
    *length = strlen(logs->data);
    *data = malloc(*length + 1);
    memcpy(*data, logs->data, *length + 1);
    return 0;
}

static void fake_failed(void* context, const char* step, int error)
{
    struct fake_logs* logs = context;
    ++logs->failures;
    logs->error = error;
    snprintf(logs->step, sizeof(logs->step), "%s", step);
}

static int hold_work(void* context, gui_io_work work)
{
    gui_io_work* pending = context;
    CHECK(!pending->run);
    *pending = work;
    return 0;
}

static void complete_work(gui_io_work* pending)
{
    gui_io_work work = *pending;
    *pending = (gui_io_work){0};
    work.run(work.data);
    work.done(work.data, 0);
}

static int cannot_start(void* context, gui_io_work work)
{
    return *(int*)context;
}

static void test_foreground(gui_fontset* fonts)
{
    int error = EAGAIN;
    gui_io_queue queue = {.submit = cannot_start, .context = &error};
    struct fake_fs fs = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs, .queue = queue};
    static editor ed;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    type(&ed, "abc");
    editor_save(&ed);
    CHECK(!ed.pending && !ed.dirty && fs.saves == 1 && fs.length == 3 && !memcmp(fs.data, "abc", 3));
    error = EBUSY;
    type(&ed, "d");
    editor_save(&ed);
    CHECK(ed.dirty && fs.saves == 1);
    error = EMFILE;
    fs.fail_save = ENOSPC;
    editor_save(&ed);
    CHECK(ed.dirty && fs.saves == 2 && strstr(ed.status->text, "Save failed"));
    editor_free(&ed);

    static struct fake_tree tree;
    files_io manager = {.list = fake_list, .mkdir = fake_mkdir, .context = &tree, .queue = queue};
    static files_app files;
    CHECK(!files_init(&files, fonts, NULL, &manager, 560, 432));
    files_chdir(&files, "/home");
    gui_set_text(files.name_entry, "new");
    press_mod(&files, 65, 0);
    CHECK(!files.pending && files.count == 1 && fake_index(&tree, "/home/new") >= 0);
    files_free(&files);
}

static void test_input_during_open(gui_fontset* fonts)
{
    struct fake_fs fs = {.path = "note", .data = "old", .length = 3, .exists = 1};
    gui_io_work work = {0};
    editor_io io =
        {.load = fake_load, .save = fake_save, .context = &fs, .queue = {.submit = hold_work, .context = &work}};
    static editor ed;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    type(&ed, "xy");
    editor_press(&ed, 107, 0);
    gui_text_edit edit = {.commit = "!", .commit_length = 1, .preedit = ""};
    editor_text_edit(&ed, &edit);
    ctrl(&ed, 31);
    type(&ed, "z");
    editor_request_quit(&ed);
    CHECK(!ed.quit);
    complete_work(&work);
    CHECK(ed.dirty && !strcmp(ed.data, "xyold!z") && !strcmp(ed.path_entry->text, "note"));
    CHECK(work.run);
    if (work.run)
    {
        complete_work(&work);
    }
    CHECK(!ed.quit && fs.length == 6 && !memcmp(fs.data, "xyold!", 6));
    editor_undo(&ed);
    CHECK(!ed.dirty && !strcmp(ed.data, "xyold!"));
    editor_open(&ed, "other");
    ctrl(&ed, 24);
    ctrl(&ed, 30);
    type(&ed, "next");
    if (work.run)
    {
        complete_work(&work);
    }
    CHECK(!strcmp(ed.path, "other") && !strcmp(ed.path_entry->text, "next") && gui_focused(&ed.ui) == ed.path_entry);
    editor_free(&ed);

    fs.fail_load = EIO;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    type(&ed, "keep");
    ctrl(&ed, 31);
    editor_logout(&ed);
    complete_work(&work);
    CHECK(!ed.quit && ed.write_error);
    CHECK(!work.run && !ed.path[0] && !strcmp(ed.data, "keep") && ed.dirty && strstr(ed.message, "Open failed"));
    editor_free(&ed);
}

static int full_load(void* context, const char* path, char** data, size_t* length)
{
    *length = EDITOR_MAX_DOCUMENT;
    *data = malloc(*length);
    if (*data)
    {
        memset(*data, 'a', *length);
    }
    return *data ? 0 : ENOMEM;
}

static int full_save(void* context, const char* path, const char* data, size_t length)
{
    CHECK(length == EDITOR_MAX_DOCUMENT);
    return 0;
}

static void test_operation_order(gui_fontset* fonts)
{
    gui_io_work work = {0};
    struct fake_fs fs = {.path = "note", .data = "old", .length = 3, .exists = 1};
    editor_io io =
        {.load = fake_load, .save = fake_save, .context = &fs, .queue = {.submit = hold_work, .context = &work}};
    static editor ed;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    type(&ed, "a");
    editor_save(&ed);
    type(&ed, "b");
    ctrl(&ed, 44);
    editor_save(&ed);
    editor_request_quit(&ed);
    complete_work(&work);
    CHECK(!strcmp(ed.data, "aold") && !ed.quit && work.run);
    complete_work(&work);
    CHECK(ed.quit && fs.length == 4 && !memcmp(fs.data, "aold", 4));
    editor_free(&ed);

    struct fake_clip clip = {.text = "stale", .length = 5};
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    ed.ui.clipboard = (gui_clipboard){.copy = fake_clip_copy, .paste = fake_clip_paste, .context = &clip};
    editor_open(&ed, "note");
    ctrl(&ed, 30);
    ctrl(&ed, 45);
    ctrl(&ed, 47);
    ctrl(&ed, 47);
    type(&ed, "z");
    editor_save(&ed);
    editor_request_quit(&ed);
    CHECK(!clip.asks && editor_saving(&ed) && !ed.quit);
    complete_work(&work);
    CHECK(clip.asks == 1 && clip_is(&clip, "aold") && !work.run && !ed.length && !ed.quit);
    editor_paste(&ed, clip.text, clip.length);
    CHECK(clip.asks == 2 && !work.run && !ed.quit && !strcmp(ed.data, "aold"));
    editor_paste(&ed, "b", 1);
    CHECK(!ed.quit && work.run && !strcmp(ed.data, "aoldbz"));
    complete_work(&work);
    CHECK(ed.quit && fs.length == 6 && !memcmp(fs.data, "aoldbz", 6));
    editor_free(&ed);

    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    ed.ui.clipboard = (gui_clipboard){.paste = fake_clip_paste, .context = &clip};
    editor_open(&ed, "note");
    complete_work(&work);
    ctrl(&ed, 47);
    type(&ed, "x");
    editor_save(&ed);
    editor_request_quit(&ed);
    CHECK(!work.run && !ed.quit);
    editor_paste_failed(&ed, ETIMEDOUT);
    CHECK(work.run && !strcmp(ed.data, "xaoldbz"));
    complete_work(&work);
    CHECK(!ed.quit && !strstr(ed.message, "Saved") && strstr(ed.message, "did not answer"));
    editor_free(&ed);

    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    editor_save(&ed);
    editor_request_quit(&ed);
    size_t held = ed.input_bytes;
    ed.input_bytes = EDITOR_MAX_HISTORY;
    type(&ed, "b");
    ed.input_bytes = held;
    complete_work(&work);
    complete_work(&work);
    CHECK(!ed.quit && strstr(ed.message, "Cannot buffer") && !strstr(ed.status->text, "Saved"));
    editor_free(&ed);

    fs.fail_load = EIO;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    ed.ui.clipboard = (gui_clipboard){.paste = fake_clip_paste, .context = &clip};
    editor_open(&ed, "note");
    ctrl(&ed, 47);
    editor_save(&ed);
    editor_logout(&ed);
    complete_work(&work);
    editor_paste(&ed, "keep", 4);
    CHECK(!ed.quit && ed.write_error && !ed.text->disabled && !strcmp(ed.data, "keep"));
    editor_free(&ed);

    io.load = full_load;
    io.save = full_save;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    type(&ed, "x");
    editor_save(&ed);
    editor_request_quit(&ed);
    complete_work(&work);
    complete_work(&work);
    CHECK(!ed.quit && strstr(ed.message, "too large") && !strstr(ed.status->text, "Saved"));
    gui_text_edit edit = {.commit = "xy", .commit_length = 2, .after = 1, .preedit = ""};
    editor_text_edit(&ed, &edit);
    CHECK(ed.length == EDITOR_MAX_DOCUMENT && !ed.dirty && !ed.change_at);
    editor_free(&ed);
}

static void test_queued_save(gui_fontset* fonts)
{
    gui_io_work work = {0};
    struct fake_fs fs = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    ed.io.queue = (gui_io_queue){.submit = hold_work, .context = &work};
    type(&ed, "a");
    ctrl(&ed, 31);
    type(&ed, "b");
    ctrl(&ed, 31);
    type(&ed, "c");
    ctrl(&ed, 31);
    type(&ed, "d");
    editor_request_quit(&ed);
    complete_work(&work);
    CHECK(!ed.quit && work.run && fs.length == 1 && fs.data[0] == 'a');
    if (work.run)
    {
        complete_work(&work);
    }
    CHECK(!work.run && !ed.quit && ed.dirty && !strcmp(ed.data, "abcd") && !strstr(ed.status->text, "Saved"));
    CHECK(fs.length == 3 && !memcmp(fs.data, "abc", 3));
    editor_undo(&ed);
    CHECK(!ed.dirty && !strcmp(ed.data, "abc"));
    ctrl(&ed, 31);
    editor_undo(&ed);
    ctrl(&ed, 31);
    editor_request_quit(&ed);
    fs.fail_save = ENOSPC;
    complete_work(&work);
    CHECK(!ed.quit && work.run);
    fs.fail_save = 0;
    if (work.run)
    {
        complete_work(&work);
    }
    CHECK(ed.quit && !ed.dirty && fs.length == 2 && !memcmp(fs.data, "ab", 2));
    editor_free(&ed);
}

static int fail_input;

void* __real_malloc(size_t size);

void* __wrap_malloc(size_t size)
{
    if (fail_input && !--fail_input) /* the fail_input-th from here on */
    {
        return NULL;
    }
    return __real_malloc(size);
}

/* What the user did not ask for must not end in the file. */
static void test_kept_text(gui_fontset* fonts)
{
    static editor ed;
    gui_io_work work = {0};
    struct fake_fs fs = {.path = "note", .data = "old", .length = 3, .exists = 1};
    struct fake_clip clip = {0};
    editor_io io =
        {.load = fake_load, .save = fake_save, .context = &fs, .queue = {.submit = hold_work, .context = &work}};

    /* A clipboard whose owner ended before it wrote anything. */
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    ed.ui.clipboard = (gui_clipboard){.copy = fake_clip_copy, .paste = fake_clip_paste, .context = &clip};
    editor_open(&ed, "note");
    complete_work(&work);
    ctrl(&ed, 30);
    ctrl(&ed, 47);
    editor_save(&ed);
    editor_request_quit(&ed);
    editor_paste(&ed, "", 0);
    CHECK(!strcmp(ed.data, "old") && !ed.change_count && work.run);
    complete_work(&work);
    CHECK(!ed.quit && ed.refused[0] && fs.length == 3 && !memcmp(fs.data, "old", 3));
    gui_key escape;
    gui_key_translate(1, 0, 1, &escape);
    editor_key(&ed, &escape);

    /* Composing over a selection and giving up; then with a result. */
    gui_text_edit preedit = {.commit = "", .preedit = "ni", .preedit_length = 2, .begin = 2, .end = 2};
    gui_text_edit nothing = {.commit = "", .preedit = ""},
                  result = {.commit = ZHONG, .commit_length = 3, .preedit = ""};
    ctrl(&ed, 30);
    editor_text_edit(&ed, &preedit);
    editor_text_edit(&ed, &nothing);
    CHECK(!strcmp(ed.data, "old") && !ed.dirty && !ed.change_count && ed.marked);
    editor_text_edit(&ed, &preedit);
    editor_text_edit(&ed, &result);
    CHECK(!strcmp(ed.data, ZHONG) && ed.change_count == 1);
    editor_undo(&ed);
    CHECK(!strcmp(ed.data, "old") && !ed.dirty);

    /* A conversion that was lost on its way. */
    gui_text_edit lost = {.commit = "", .preedit = "", .refused = 1};
    editor_text_edit(&ed, &lost);
    editor_save(&ed);
    editor_request_quit(&ed);
    complete_work(&work);
    CHECK(!ed.quit && ed.refused[0]);
    editor_free(&ed);

    /* Copying from the path while the document's paste waits for the file. */
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    ed.ui.clipboard = (gui_clipboard){.copy = fake_clip_copy, .paste = fake_clip_paste, .context = &clip};
    clip = (struct fake_clip){0};
    editor_open(&ed, "note");
    ctrl(&ed, 30);
    ctrl(&ed, 47);
    ctrl(&ed, 24);
    ctrl(&ed, 30);
    ctrl(&ed, 46);
    CHECK(!clip.copies && strstr(ed.message, "in progress"));
    complete_work(&work);
    CHECK(clip.asks == 1);
    editor_paste(&ed, "xyz", 3);
    CHECK(!strcmp(ed.data, "xyz"));
    ctrl(&ed, 24);
    ctrl(&ed, 30);
    ctrl(&ed, 46);
    CHECK(clip.copies == 1);
    editor_free(&ed);

    /* The memory for undoing runs out somewhere in the replay. */
    for (int count = 1; count < 16; ++count)
    {
        fs = (struct fake_fs){.path = "note", .data = "old", .length = 3, .exists = 1};
        CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
        editor_open(&ed, "note");
        ctrl(&ed, 30);
        type(&ed, "x");
        editor_undo(&ed);
        editor_save(&ed);
        editor_request_quit(&ed);
        fail_input = count;
        while (work.run)
        {
            complete_work(&work);
        }
        fail_input = 0;
        CHECK(fs.length == 3 && !memcmp(fs.data, "old", 3) && (!ed.path[0] || !strcmp(ed.data, "old")));
        editor_free(&ed);
    }

    /* Neither a full queue nor a refusal takes the way out away. */
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    static char block[1u << 20];
    memset(block, 'a', sizeof(block));
    gui_text_edit much = {.commit = block, .commit_length = sizeof(block), .preedit = ""};
    for (int count = 0; count < 3; ++count)
    {
        editor_text_edit(&ed, &much);
    }
    while (!ed.refused[0])
    {
        type(&ed, "a");
    }
    ctrl(&ed, 16);
    CHECK(!ed.quit && strstr(ed.status->text, "Ctrl+Shift+Q"));
    ctrl(&ed, 16);
    type(&ed, "a");
    CHECK(!ed.quit && !ed.quit_after_save);
    gui_key force;
    gui_key_translate(16, GUI_MOD_CTRL | GUI_MOD_SHIFT, 1, &force);
    editor_key(&ed, &force);
    CHECK(ed.quit && ed.force_quit);
    editor_free(&ed);

    /* Logging out asks before it discards what was typed since the last save. */
    work = (gui_io_work){0};
    fs = (struct fake_fs){.path = "note", .data = "old", .length = 3, .exists = 1};
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    complete_work(&work);
    type(&ed, "a");
    editor_save(&ed);
    type(&ed, "b");
    editor_logout(&ed);
    complete_work(&work);
    CHECK(!ed.quit && ed.dirty && !strcmp(ed.data, "abold") && fs.length == 4);
    editor_logout(&ed);
    CHECK(!ed.quit && ed.quit_armed);
    editor_undo(&ed);
    editor_logout(&ed);
    CHECK(ed.quit && !ed.dirty);
    editor_free(&ed);
}

/* Compute the requested text without using the load, clipboard or write schedule. */
static void test_loading_model(gui_fontset* fonts)
{
    static editor ed;
    uint32_t random = 7;
    for (int run = 0; run < 500; ++run)
    {
        gui_io_work work = {0};
        struct fake_fs fs = {.path = "note", .data = "old", .length = 3, .exists = 1};
        struct fake_clip clip = {0};
        editor_io io =
            {.load = fake_load, .save = fake_save, .context = &fs, .queue = {.submit = hold_work, .context = &work}};
        CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
        ed.ui.clipboard = (gui_clipboard){.paste = fake_clip_paste, .context = &clip};
        editor_open(&ed, "note");
        editor_press(&ed, 107, GUI_MOD_CTRL);
        char history[50][160] = {"old"};
        int at = 0, end = 0, sealed = 1, refused = 0;
        int answers[48], count = 0;
        for (int step = 0; step < 48; ++step)
        {
            random = random * 1664525u + 1013904223u;
            int action = (int)(random >> 28);
            if (action < 9)
            {
                int paste = action >= 7;
                if (paste)
                {
                    ctrl(&ed, 47);
                    answers[count++] = (random & 15) != 0;
                    if (!answers[count - 1])
                    {
                        refused = 1;
                        continue;
                    }
                }
                else if (!(random & 31))
                {
                    fail_input = 1;
                    type(&ed, "x");
                    CHECK(!fail_input);
                    refused = 1;
                    continue;
                }
                else
                {
                    type(&ed, "ab");
                }
                if (sealed || paste)
                {
                    memcpy(history[at + 1], history[at], sizeof(history[at]));
                    ++at;
                }
                strcat(history[at], paste ? "xyz" : "ab");
                sealed = paste;
                end = at;
            }
            else if (action < 11 && at)
            {
                editor_undo(&ed);
                --at;
                sealed = 1;
            }
            else if (action == 11 && at < end)
            {
                editor_redo(&ed);
                ++at;
                sealed = 1;
            }
            else
            {
                editor_save(&ed);
                sealed = 1;
            }
        }
        editor_save(&ed);
        if (run & 1)
        {
            editor_logout(&ed);
        }
        else
        {
            editor_request_quit(&ed);
        }
        CHECK(!ed.quit && !clip.asks && !fs.saves && !fs.loads);
        complete_work(&work);
        for (int index = 0; index < count; ++index)
        {
            CHECK(!ed.quit && clip.asks == index + 1);
            random = random * 1664525u + 1013904223u;
            if (work.run && (random & 1))
            {
                fs.fail_save = random & 2 ? ENOSPC : 0;
                complete_work(&work);
            }
            if (answers[index])
            {
                editor_paste(&ed, "xyz", 3);
            }
            else
            {
                editor_paste_failed(&ed, ETIMEDOUT);
            }
        }
        CHECK(!ed.quit && work.run && !strcmp(ed.data, history[at]) && ed.change_at == at);
        fs.fail_save = run % 5 == 0 ? ENOSPC : 0;
        fs.fail_sync = run % 7 == 0 ? EIO : 0;
        while (work.run)
        {
            complete_work(&work);
        }
        int failed = fs.fail_save || fs.fail_sync;
        CHECK(ed.dirty == failed && ed.write_error == (fs.fail_save ? fs.fail_save : fs.fail_sync));
        CHECK(ed.quit == (!failed && !refused));
        CHECK(!!strstr(ed.status->text, "Saved") == (!failed && !refused));
        if (!fs.fail_save)
        {
            CHECK(fs.length == strlen(history[at]) && !memcmp(fs.data, history[at], fs.length));
        }
        editor_free(&ed);
    }
}

/* Check every completion and redo branch with an already loaded document. */
static void test_save_model(gui_fontset* fonts)
{
    static editor ed;
    uint32_t random = 1;
    for (int run = 0; run < 500; ++run)
    {
        struct fake_fs fs = {0};
        editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
        CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
        editor_open(&ed, "note");
        gui_io_work work = {0};
        ed.io.queue = (gui_io_queue){.submit = hold_work, .context = &work};
        char version[97][97] = {0};
        int history[97] = {0}, at = 0, end = 0;
        int disk = 0, clean = 0, writing = -1, waiting = -1, closing = 0;
        for (int step = 1; step <= 96 || writing >= 0; ++step)
        {
            random = random * 1664525u + 1013904223u;
            int action = step <= 96 ? (int)(random >> 28) : 15;
            if (action < 5)
            {
                char letter[] = {(char)('a' + action), 0};
                memmove(version[step], version[history[at]], (size_t)at);
                version[step][at] = letter[0];
                history[++at] = step;
                end = at;
                editor_press(&ed, 107, 0);
                type(&ed, letter);
            }
            else if (action == 5 && at)
            {
                --at;
                editor_undo(&ed);
            }
            else if (action == 6 && at < end)
            {
                ++at;
                editor_redo(&ed);
            }
            else if (action >= 7 && action <= 10)
            {
                if (writing < 0)
                {
                    writing = history[at];
                }
                else
                {
                    waiting = history[at];
                }
                ctrl(&ed, 31);
            }
            else if (action == 11 && writing >= 0)
            {
                closing = 1;
                editor_request_quit(&ed);
            }
            else if (action == 12 && closing)
            {
                closing = 0;
                editor_press(&ed, 1, 0);
            }
            else if (action >= 13 && writing >= 0)
            {
                fs.fail_save = action == 13 ? ENOSPC : 0;
                fs.fail_sync = action == 14 ? EIO : 0;
                if (!fs.fail_save)
                {
                    disk = writing;
                }
                clean = fs.fail_save || fs.fail_sync ? -1 : writing;
                writing = waiting;
                waiting = -1;
                complete_work(&work);
                if (writing < 0)
                {
                    CHECK(ed.quit == (closing && clean == history[at]));
                    closing = 0;
                    if (clean < 0)
                    {
                        CHECK(strstr(ed.status->text, "Save failed"));
                    }
                }
            }
            int current = history[at];
            CHECK(!strcmp(ed.data, version[current]));
            CHECK(fs.length == strlen(version[disk]) && !memcmp(fs.data, version[disk], fs.length));
            CHECK(ed.dirty == (current != clean) && !!strstr(ed.status->text, "[modified]") == ed.dirty);
            CHECK(!strstr(ed.status->text, "Saved") || (current == clean && current == disk));
            CHECK(!closing || strstr(ed.status->text, "Waiting"));
            CHECK(!!work.run == (writing >= 0) && !(ed.quit && work.run));
            if (ed.quit || !!work.run != (writing >= 0))
            {
                break;
            }
        }
        editor_free(&ed);
    }
}

static void test_close_during_write(gui_fontset* fonts)
{
    gui_io_work work = {0};
    gui_io_queue queue = {.submit = hold_work, .context = &work};
    struct fake_fs fs = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    ed.io.queue = queue;
    type(&ed, "a");
    editor_save(&ed);
    editor_undo(&ed);
    for (int i = 0; i < 4; ++i)
    {
        editor_request_quit(&ed);
    }
    CHECK(!ed.quit && strstr(ed.status->text, "Waiting") && strstr(ed.status->text, "Esc"));
    editor_press(&ed, 1, 0);
    editor_redo(&ed);
    complete_work(&work);
    CHECK(!ed.quit && !ed.dirty && fs.length == 1);
    type(&ed, "b");
    editor_save(&ed);
    editor_request_quit(&ed);
    fs.fail_save = EIO;
    complete_work(&work);
    CHECK(!ed.quit && ed.dirty && strstr(ed.status->text, "Save failed"));
    editor_save(&ed);
    editor_request_quit(&ed);
    editor_press(&ed, 16, GUI_MOD_CTRL | GUI_MOD_SHIFT);
    CHECK(ed.quit && ed.force_quit && work.run);
    complete_work(&work);
    editor_free(&ed);

    static struct fake_tree tree;
    fake_add(&tree, "/root/note", 0);
    files_io manager = {.list = fake_list, .copy = fake_copy, .context = &tree, .queue = queue};
    static files_app app;
    CHECK(!files_init(&app, fonts, NULL, &manager, 560, 432));
    files_chdir(&app, "/root");
    complete_work(&work);
    gui_set_text(app.name_entry, "new");
    press_mod(&app, 63, 0);
    press_mod(&app, 16, GUI_MOD_CTRL);
    CHECK(!app.quit && strstr(app.status->text, "Waiting") && strstr(app.status->text, "Ctrl+Shift+Q"));
    press_mod(&app, 1, 0);
    CHECK(!app.quit && !strstr(app.status->text, "Waiting"));
#ifdef OK_GUI_SERVER_FRAME
    files_request_quit(&app);
#else
    files_pointer_button(&app, app.width - 15, 15, 0x110, 1);
#endif
    CHECK(!app.quit && strstr(app.status->text, "Waiting"));
    complete_work(&work);
    CHECK(app.quit && fake_index(&tree, "/root/new") >= 0);
    files_free(&app);
}

static void test_pending_files(gui_fontset* fonts)
{
    gui_io_work pending = {0};
    gui_io_queue queue = {.submit = hold_work, .context = &pending};
    static struct fake_tree tree;
    fake_add(&tree, "/root/note", 0);
    files_io io = {.list = fake_list, .copy = fake_copy, .context = &tree, .queue = queue};
    static files_app files;
    CHECK(!files_init(&files, fonts, NULL, &io, 560, 420 + GUI_CONTENT_Y));
    files_chdir(&files, "/root");
    CHECK(!files.count && pending.run);
    complete_work(&pending);
    gui_set_text(files.name_entry, "target");
    press_mod(&files, 63, 0);
    CHECK(tree.count == 1 && !tree.log[0]);
    gui_set_text(files.name_entry, "changed");
    press_mod(&files, 63, 0);
    complete_work(&pending);
    CHECK(pending.run && files.pending && !files_writing(&files) && strstr(files.message, "Copied"));
    if (pending.run)
    {
        complete_work(&pending);
    }
    CHECK(files.count == 2 && !strcmp(tree.log, "copy;") && fake_index(&tree, "/root/target") >= 0);
    CHECK(!strcmp(files.name_entry->text, "changed"));
    gui_set_text(files.name_entry, "a");
    press_mod(&files, 63, 0);
    press_mod(&files, 102, 0); /* Home: note, which will move down one row. */
    CHECK(!strcmp(files.name_entry->text, "note"));
    press_mod(&files, 49, GUI_MOD_CTRL);
    press_mod(&files, 45, 0);
    press_mod(&files, 38, GUI_MOD_CTRL);
    press_mod(&files, 21, 0);
    complete_work(&pending);
    CHECK(pending.run && files.pending && !files_writing(&files) && strstr(files.message, "Copied"));
    if (pending.run)
    {
        complete_work(&pending);
    }
    CHECK(files.list->selected == 1 && !strcmp(files.entries[1].name, "note"));
    CHECK(!strcmp(files.name_entry->text, "notex") && !strcmp(files.path_entry->text, "/rooty"));
    CHECK(files.confirm_delete == -1 && !strcmp(files.cwd, "/root"));
    press_mod(&files, 1, 0);
    press_mod(&files, 108, 0);
    CHECK(!strcmp(files.name_entry->text, "target"));
    gui_set_text(files.name_entry, "last");
    press_mod(&files, 63, 0);
    complete_work(&pending);
    files_request_quit(&files);
    CHECK(files.quit && pending.run && !files_writing(&files));
    if (pending.run)
    {
        complete_work(&pending);
    }
    files_free(&files);

    struct fake_logs fake = {.path = "/var/log/system.log", .data = "first"};
    logs_io log_io = {.size = fake_size, .read = fake_read, .context = &fake, .queue = queue};
    static logs_app logs;
    CHECK(!logs_init(&logs, fonts, NULL, &log_io, 600, 420 + GUI_CONTENT_Y));
    logs_select(&logs, 1);
    logs_tick(&logs);
    logs_select(&logs, 2);
    CHECK(!fake.sizes && !fake.reads && logs.current == 2);
    complete_work(&pending);
    CHECK(fake.reads == 1 && !logs.line_count && pending.run);
    fake.path = "/var/log/system.prev";
    strcpy(fake.data, "second");
    complete_work(&pending);
    CHECK(logs.line_count == 1 && !strcmp(logs.lines[0], "second") && !pending.run);
    logs_free(&logs);
}

/* A log that is not there is said once and looked for slowly. */
static void test_missing_log(gui_fontset* fonts)
{
    static struct fake_logs fake = {.path = "/later", .data = "here\n"};
    logs_io io = {.size = fake_size, .read = fake_read, .failed = fake_failed, .context = &fake};
    static logs_app app;
    CHECK(logs_init(&app, fonts, NULL, &io, 600, 420 + GUI_CONTENT_Y) == 0);
    logs_select(&app, 1);
    CHECK(fake.sizes == 1 && fake.failures == 1 && fake.error == ENOENT && !strcmp(fake.step, "size"));
    CHECK(strstr(app.status->text, "not present"));
    CHECK(app.text->empty_text && strstr(app.text->empty_text, "unavailable"));
    app.ui.dirty = 0;
    for (int tick = 0; tick < 1 + 2 + 4 + 8 + 3 * LOGS_RETRY_TICKS; ++tick)
    {
        logs_tick(&app);
    }
    CHECK(fake.sizes == 8 && fake.failures == 1 && !app.ui.dirty);
    gui_key reload;
    gui_key_translate(19, GUI_MOD_CTRL, 1, &reload); /* asked for: at once */
    logs_key(&app, &reload);
    CHECK(fake.sizes == 9 && fake.failures == 1);
    fake.path = "/var/log/system.log";
    for (int tick = 0; tick < LOGS_RETRY_TICKS; ++tick)
    {
        CHECK(app.line_count == 0);
        logs_tick(&app);
    }
    CHECK(app.line_count == 1 && fake.failures == 1);
    logs_tick(&app); /* found: every tick again */
    CHECK(fake.sizes == 11);
    fake.path = "/later"; /* rotated */
    logs_tick(&app);
    CHECK(app.line_count == 0 && fake.failures == 2);
    fake.path = "/var/log/system.log";
    logs_tick(&app);
    CHECK(app.line_count == 1);
    fake.path = "/later";
    /* A new choice says it again; one of several paths is no news while another works. */
    logs_select(&app, 1);
    CHECK(fake.failures == 3);
    fake.path = "/tmp/kernel.log";
    logs_select(&app, 0);
    logs_tick(&app);
    CHECK(app.line_count == 1 && fake.failures == 3);
    /* A failed reload must retry even if the size still matches. */
    fake.read_error = EIO;
    logs_key(&app, &reload);
    CHECK(app.error == EIO && fake.failures == 4);
    fake.read_error = 0;
    logs_tick(&app);
    CHECK(!app.error && app.line_count == 1);
    logs_free(&app);
}

static void test_logs(gui_fontset* fonts)
{
    char out[256];
    /* A record as apps/logging/protocol.c writes it: "hi" from pid 0x2a. */
    const char* record = "OKLR1 0000000000000007 00000000000004d2 0000002a 00000000 00000000 002 6869 #0badc0de";
    CHECK(logs_decode_line(record, strlen(record), out, sizeof(out)) && !strcmp(out, "#7  1.234s  pid 42: hi"));
    const char* base = "OKLB1 0000000000000003 #01234567";
    logs_decode_line(base, strlen(base), out, sizeof(out));
    CHECK(!strcmp(out, "-- log continues after record #3 --"));
    logs_decode_line("plain\ttext\x01", 11, out, sizeof(out));
    CHECK(!strcmp(out, "plain text."));
    static struct fake_logs fake = {.path = "/var/log/system.log"};
    snprintf(fake.data, sizeof(fake.data), "%s\nline two\n", record);
    logs_io io = {.size = fake_size, .read = fake_read, .context = &fake};
    static logs_app app;
    CHECK(logs_init(&app, fonts, NULL, &io, 600, 420 + GUI_CONTENT_Y) == 0);
    CHECK(app.source_count == 3 && logs_add_file(&app, "/tmp/gate.log") == 3);
    logs_select(&app, 0);
    CHECK(!strchr(app.status->text, '/') && strstr(app.status->text, "Ctrl+R"));
    CHECK(app.line_count == 0 && strstr(app.status->text, "Kernel log unavailable") && fake.sizes == 3);
    logs_select(&app, 1);
    CHECK(app.line_count == 2 && !strcmp(app.lines[0], "#7  1.234s  pid 42: hi") && fake.reads == 1);
    /* Follow: skip only when size and identity are unchanged. */
    logs_tick(&app);
    CHECK(fake.reads == 1);
    strcat(fake.data, "line three\n");
    logs_tick(&app);
    CHECK(fake.reads == 2 && app.line_count == 3 && !strcmp(app.lines[2], "line three"));
    ++fake.identity.device;
    logs_tick(&app);
    CHECK(fake.reads == 3);
    ++fake.identity.generation;
    logs_tick(&app);
    CHECK(fake.reads == 4);
    gui_key key;
    gui_key_translate(33, GUI_MOD_CTRL | GUI_MOD_SHIFT, 1, &key); /* Ctrl+Shift+F: follow off */
    logs_key(&app, &key);
    strcat(fake.data, "line four\n");
    logs_tick(&app);
    CHECK(!app.follow && app.line_count == 3);
    gui_key_translate(19, GUI_MOD_CTRL, 1, &key); /* Ctrl+R */
    logs_key(&app, &key);
    CHECK(app.line_count == 4);
    /* Selecting another source in the list switches to it. */
    gui_focus(&app.ui, app.sources);
    gui_key_translate(108, 0, 1, &key);
    logs_key(&app, &key);
    CHECK(app.current == 2 && strstr(app.status->text, "not present"));
    uint32_t* pixels = calloc(600 * 420, 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 600, 420, 600);
    logs_draw(&app, &canvas);
    uint32_t digest = gui_canvas_digest(&canvas);
    logs_draw(&app, &canvas);
    CHECK(digest == gui_canvas_digest(&canvas));
    free(pixels);
    logs_free(&app);
}

static void test_names(const char* registry_path)
{
    char* text = NULL;
    size_t length = 0;
    CHECK(gui_read_file(registry_path, 65536, &text, &length) == 0);
    /* A fresh install has no settings file: plain names (decision 0009). */
    CHECK(gui_names_load(registry_path, "/nonexistent/okgui/settings.conf") == 0);
    CHECK(gui_names_style() == GUI_NAMES_PLAIN);
    CHECK(!strcmp(gui_display_name("terminal", "x"), gui_names_locale() == GUI_LOCALE_ZH ? "终端" : "Terminal"));
    {
        gui_name_style style = GUI_NAMES_FUN;
        gui_locale locale;
        int locale_set = 1;
        setenv("OKGUI_SETTINGS", "/nonexistent/okgui/settings.conf", 1);
        CHECK(gui_settings_read(&style, &locale, &locale_set) != 0 && style == GUI_NAMES_PLAIN && !locale_set);
        unsetenv("OKGUI_SETTINGS");
    }
    CHECK(gui_names_parse(text) == 0);
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    CHECK(
        !strcmp(gui_display_name("terminal", "x"), "Terminal") && !strcmp(gui_display_name("settings", "x"), "Settings")
    );
    CHECK(
        !strcmp(gui_display_name("tasks", "x"), "Task Manager")
        && !strcmp(gui_display_name("nope", "fallback"), "fallback")
    );
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    CHECK(!strcmp(gui_display_name("files", "x"), "文件管理器") && !strcmp(gui_display_name("terminal", "x"), "终端"));
    gui_names_configure(GUI_NAMES_FUN, GUI_LOCALE_ZH);
    CHECK(!strcmp(gui_display_name("terminal", "x"), "超级装端") && !strcmp(gui_display_name("greeter", "x"), "哄迎"));
    gui_names_configure(GUI_NAMES_FUN, GUI_LOCALE_EN);
    CHECK(
        !strcmp(gui_display_name("terminal", "x"), "Fauxminal")
        && !strcmp(gui_display_name("settings", "x"), "Upsettings")
    );
    CHECK(!strcmp(gui_display_name_as("settings", GUI_NAMES_PLAIN, "x"), "Settings"));

    /* Platform names are proper names: the same in both styles. */
    static const struct
    {
        const char *id, *zh, *en, *description_zh;
        int kind;
    } platform[] = {
        {"kernel", "哄蒙内核", "Obfuscation Kernel", "内核", GUI_NAME_PLATFORM},
        {"okgui", "葫芦UI", "LArkUI", "界面工具包", GUI_NAME_PLATFORM},
        {"toolchain", "葫芦编译器", "LArk Compiler", "工具链", GUI_NAME_PLATFORM},
        {"native", "纯血", "Pureblood", "纯血原生模式", GUI_NAME_PLATFORM},
        {"linux", "混血层", "Halfblood", "混血层 Linux 模式", GUI_NAME_PLATFORM},
        {"maliang", "马良", "Maliang", "马良图形接口", GUI_NAME_RESERVED},
    };

    for (size_t index = 0; index < sizeof(platform) / sizeof(platform[0]); ++index)
    {
        CHECK(gui_name_kind_of(platform[index].id) == platform[index].kind);
        for (int style = GUI_NAMES_PLAIN; style <= GUI_NAMES_FUN; ++style)
        {
            gui_names_configure((gui_name_style)style, GUI_LOCALE_ZH);
            CHECK(!strcmp(gui_display_name(platform[index].id, "x"), platform[index].zh));
            CHECK(!strcmp(gui_display_description(platform[index].id, "x"), platform[index].description_zh));
            gui_names_configure((gui_name_style)style, GUI_LOCALE_EN);
            CHECK(!strcmp(gui_display_name(platform[index].id, "x"), platform[index].en));
        }
    }
    CHECK(gui_name_kind_of("terminal") == GUI_NAME_APP && gui_name_kind_of("nope") == -1);
    /* The desktop is plain only (decision 0010): 桌面 / Desktop in both styles. */
    CHECK(gui_name_kind_of("desktop") == GUI_NAME_APP && gui_name_kind_of("shell") == -1);
    for (int style = GUI_NAMES_PLAIN; style <= GUI_NAMES_FUN; ++style)
    {
        gui_names_configure((gui_name_style)style, GUI_LOCALE_ZH);
        CHECK(!strcmp(gui_display_name("desktop", "x"), "桌面"));
        CHECK(!strcmp(gui_display_name("disks", "x"), "磁盘"));
        CHECK(!strcmp(gui_display_name("clock", "x"), "时钟"));
        gui_names_configure((gui_name_style)style, GUI_LOCALE_EN);
        CHECK(!strcmp(gui_display_name("desktop", "x"), "Desktop"));
        CHECK(!strcmp(gui_display_name("disks", "x"), "Disks"));
        CHECK(!strcmp(gui_display_name("clock", "x"), "Clock"));
    }
    /* Every user-visible id the rounds name exists; every entry resolves in
     * zh and en, in both styles; apps differ between the styles. */
    static const char* const ids[] = {"desktop",  "installer", "recovery", "pkg",      "repo",     "lockscreen",
                                      "shutdown", "terminal",  "editor",   "files",    "settings", "tasks",
                                      "logs",     "statusbar", "greeter",  "native",   "linux",    "session-switch",
                                      "maliang",  "kernel",    "okgui",    "toolchain"};
    CHECK(gui_name_kind_of("screenshot") == GUI_NAME_APP);
    for (size_t index = 0; index < sizeof(ids) / sizeof(ids[0]); ++index)
    {
        CHECK(strcmp(gui_display_name(ids[index], "missing"), "missing"));
    }
    CHECK(gui_name_kind_of("viewer") == GUI_NAME_APP);
    int entries = 0, apps = 0, plain_only = 0;
    for (const char* id; (id = gui_names_id(entries)) != NULL; ++entries)
    {
        const char* seen[2][2];
        for (int locale = 0; locale < 2; ++locale)
        {
            for (int style = 0; style < 2; ++style)
            {
                gui_names_configure((gui_name_style)style, locale ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
                seen[locale][style] = gui_display_name(id, NULL);
                CHECK(seen[locale][style] && seen[locale][style][0]);
            }
        }
        CHECK(strcmp(seen[0][0], seen[1][0]) && strcmp(seen[0][1], seen[1][1])); /* en differs from zh */
        if (gui_name_kind_of(id) == GUI_NAME_APP)
        {
            ++apps;
            /* An app has a fun name in both languages, or (plain only) in neither. */
            const int en_same = !strcmp(seen[0][GUI_NAMES_PLAIN], seen[0][GUI_NAMES_FUN]);
            const int zh_same = !strcmp(seen[1][GUI_NAMES_PLAIN], seen[1][GUI_NAMES_FUN]);
            CHECK(en_same == zh_same);
            plain_only += en_same;
        }
    }
    CHECK(gui_name_kind_of("calc") == GUI_NAME_APP);
    CHECK(gui_name_kind_of("clock") == GUI_NAME_APP);
    CHECK(entries >= 29 && apps >= 23 && plain_only == 4);
    CHECK(gui_names_parse("bad\tline\n") != 0);
    CHECK(gui_names_parse("id\tapp\ta\tb\tc\t\n") != 0);
    CHECK(gui_names_parse("id\tjoke\ta\tb\tc\td\n") != 0);                     /* unknown kind */
    CHECK(gui_names_parse("id\tapp\ta\tb\tc\td\nid\tapp\ta\tb\tc\td\n") != 0); /* one entry per id */
    CHECK(gui_names_parse("id\tplatform\ta\tb\tc\td\n") == 0 && gui_name_kind_of("id") == GUI_NAME_PLATFORM);
    CHECK(gui_names_parse(text) == 0);
    free(text);
    gui_name_style style = GUI_NAMES_PLAIN;
    gui_locale locale = GUI_LOCALE_EN;
    int locale_set = 0;
    CHECK(
        gui_settings_parse("# c\nnames = fun\n locale=zh \n", &style, &locale, &locale_set) == 0
        && style == GUI_NAMES_FUN && locale == GUI_LOCALE_ZH && locale_set
    );
    CHECK(gui_settings_parse("names = plain\n", &style, &locale, &locale_set) == 0 && style == GUI_NAMES_PLAIN);
    CHECK(gui_settings_parse("names = loud\n", &style, &locale, &locale_set) != 0);
    CHECK(gui_settings_parse("other = 1\n", &style, &locale, &locale_set) == 0 && !locale_set);
}

/* WCAG 2 relative luminance contrast, times 100. */
static double channel(unsigned value)
{
    double c = value / 255.0;
    return c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static double luminance(uint32_t rgb)
{
    return 0.2126 * channel((rgb >> 16) & 0xffu) + 0.7152 * channel((rgb >> 8) & 0xffu) + 0.0722 * channel(rgb & 0xffu);
}

static double contrast(uint32_t a, uint32_t b)
{
    double x = luminance(a) + 0.05, y = luminance(b) + 0.05;
    return x > y ? x / y : y / x;
}

static void test_theme(gui_fontset* ui, const char* font_dir)
{
    /* Every text pair the apps draw stays at 4.5:1 or more
     * (docs/design/ART_DIRECTION.md). */
    static const uint32_t pairs[][2] = {
        {OK_THEME_TEXT, OK_THEME_PAPER},
        {OK_THEME_TEXT, OK_THEME_PAPER_HI},
        {OK_THEME_TEXT, OK_THEME_AGED},
        {OK_THEME_MUTED, OK_THEME_PAPER},
        {OK_THEME_MUTED_ON_AGED, OK_THEME_AGED},
        {OK_THEME_MUTED, OK_THEME_PAPER_HI},
        {OK_THEME_PAPER_HI, OK_THEME_INK},
        {OK_THEME_PAPER_HI, OK_THEME_CINNABAR},
        {OK_THEME_SMOKE, OK_THEME_INK},
        {OK_THEME_TITLE_INACTIVE_TEXT, OK_THEME_TITLE_INACTIVE},
        {OK_THEME_TERM_FG, OK_THEME_TERM_BG},
        {OK_THEME_GAMBOGE, OK_THEME_TERM_BG},
        {OK_THEME_TERM_BG, OK_THEME_GAMBOGE},
        {OK_THEME_NOTE_TEXT, OK_THEME_DAI},
    };
    for (size_t index = 0; index < sizeof(pairs) / sizeof(pairs[0]); ++index)
    {
        double ratio = contrast(pairs[index][0], pairs[index][1]);
        if (ratio < 4.5)
        {
            printf("contrast %06x on %06x: %.2f\n", pairs[index][0], pairs[index][1], ratio);
        }
        CHECK(ratio >= 4.5);
    }
    /* The chrome: aged bar, a cinnabar focus line and close square, the ink
     * border; unfocused, the inactive bar and no focus line. */
    gui_chrome chrome;
    CHECK(gui_chrome_open(&chrome, font_dir, "Fauxminal") == 0);

    enum
    {
        W = 300,
        H = 120
    };

    static uint32_t pixels[W * H];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, W, H, W);
    gui_fill(&canvas, 0, 0, W, H, OK_THEME_PAPER);
    chrome.focused = 1;
    gui_chrome_status(&chrome, &canvas, W, H, "Saved.");
    gui_chrome_draw(&chrome, &canvas, W, H, "notes.txt");
#ifdef OK_GUI_SERVER_FRAME
    CHECK(pixels[0] == OK_THEME_PAPER && gui_chrome_hit(W, 40, 10) == GUI_CHROME_NONE);
#else
    CHECK(pixels[0] == OK_THEME_CINNABAR && pixels[2 * W] == OK_THEME_CINNABAR && pixels[3 * W] == OK_THEME_INK);
    CHECK(pixels[(H / 2) * W] == OK_THEME_INK && pixels[(H / 2) * W + 1] == OK_THEME_INK);
    CHECK(pixels[2 * W + W / 2] == OK_THEME_CINNABAR && pixels[3 * W + W / 2] == OK_THEME_AGED);
    CHECK(pixels[(OK_THEME_TITLE_HEIGHT - 1) * W + W / 2] == OK_THEME_AGED_LINE);
    int close = W - OK_THEME_BORDER_WINDOW - 6 - OK_THEME_CLOSE_SIZE;
    CHECK(pixels[(OK_THEME_FOCUS_LINE + 5) * W + close + 3] == OK_THEME_CINNABAR);
    CHECK(gui_chrome_hit(W, close + 3, OK_THEME_FOCUS_LINE + 5) == GUI_CHROME_CLOSE);
    CHECK(gui_chrome_hit(W, close - 20, OK_THEME_FOCUS_LINE + 5) == GUI_CHROME_MINIMIZE);
    CHECK(gui_chrome_hit(W, 40, 10) == GUI_CHROME_TITLE && gui_chrome_hit(W, 40, 60) == GUI_CHROME_NONE);
    CHECK(pixels[(H - OK_THEME_BORDER_WINDOW - 3) * W + W - 10] == OK_THEME_AGED);
    int title_ink = 0;
    for (int y = OK_THEME_FOCUS_LINE; y < OK_THEME_TITLE_HEIGHT - 1; ++y)
    {
        for (int x = 10; x < 120; ++x)
        {
            title_ink += pixels[y * W + x] != OK_THEME_AGED;
        }
    }
    CHECK(title_ink > 100);
    chrome.focused = 0;
    gui_chrome_draw(&chrome, &canvas, W, H, NULL);
    CHECK(pixels[2 * W + W / 2] == OK_THEME_TITLE_INACTIVE && pixels[W / 2] == OK_THEME_INK);
#endif
    gui_chrome_close(&chrome);
    /* Rounded boxes: square corners are cut, the shadow is offset. */
    gui_fill(&canvas, 0, 0, W, H, OK_THEME_PAPER);
    gui_box_shadow(&canvas, 10, 10, 60, 30, 6, 3, OK_THEME_SHADOW);
    gui_box(&canvas, 10, 10, 60, 30, 6, OK_THEME_PAPER_HI, OK_THEME_INK, 1);
    CHECK(pixels[10 * W + 10] == OK_THEME_PAPER && pixels[25 * W + 10] == OK_THEME_INK);
    CHECK(pixels[25 * W + 40] == OK_THEME_PAPER_HI && pixels[41 * W + 40] == OK_THEME_SHADOW);
    /* A segmented toggle: Right chooses the next segment and acts at once. */
    gui_ui toggles;
    gui_ui_init(&toggles, ui);
    actions = 0;
    gui_widget* seg = gui_segmented(&toggles, 0, 0, 200, 32, count_action, NULL);
    CHECK(seg && gui_list_add(seg, "整活名") == 0 && gui_list_add(seg, "正常名") == 0);
    gui_focus(&toggles, seg);
    gui_key right;
    gui_key_translate(106, 0, 2, &right);
    gui_ui_key(&toggles, &right);
    CHECK(seg->selected == 0 && !actions);
    gui_key_translate(106, 0, 1, &right);
    CHECK(gui_ui_key(&toggles, &right) == 1 && seg->selected == 1 && actions == 2); /* index 1 */
    CHECK(gui_ui_key(&toggles, &right) == 1 && seg->selected == 1 && actions == 2); /* at the end: no action */
    gui_ui_pointer_button(&toggles, 20, 10, 0x110, 1);
    CHECK(seg->selected == 0 && actions == 3);
    gui_ui_draw(&toggles, &canvas);
    CHECK(pixels[16 * W + 50] == OK_THEME_INK); /* the selected segment */
    gui_ui_free(&toggles);
}

static int prefs_saves, prefs_plain, prefs_locale, prefs_wallpaper, prefs_error;

static int fake_prefs_save(void* context, const char* key, const char* value)
{
    (void)context;
    ++prefs_saves;
    if (!strcmp(key, "names"))
    {
        prefs_plain = !strcmp(value, "plain");
    }
    else if (!strcmp(key, "locale"))
    {
        prefs_locale = !value ? PREFS_LOCALE_AUTO : !strcmp(value, "zh") ? PREFS_LOCALE_ZH : PREFS_LOCALE_EN;
    }
    else if (!strcmp(key, "wallpaper"))
    {
        prefs_wallpaper = gui_wallpaper_find(value);
    }
    return prefs_error;
}

static void try_size(void* data, unsigned index)
{
    *(int*)data = (int)index;
}

static void finish_size(void* data, int keep)
{
    *(int*)data = keep ? -1 : -2;
}

static void click_pref(prefs_app* app, gui_widget* button)
{
    prefs_pointer_button(app, button->x + 10, button->y + 10, 0x110, 1);
    prefs_pointer_button(app, button->x + 10, button->y + 10, 0x110, 0);
}

static void test_screen_sizes(prefs_app* app, gui_canvas* canvas)
{
    const int before = prefs_saves;
    int request = 0;
    gui_display output = {
        .count = 8,
        .active = 2,
        .suggested = 5,
        .modes =
            {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 800}, {1366, 768}, {1600, 900}, {1920, 1080}},
        .context = &request,
        .try_mode = try_size,
        .finish = finish_size
    };
    click_pref(app, app->display);
    CHECK(app->display_page && app->apply->disabled && !app->wallpaper->visible);
    click_pref(app, app->back);
    prefs_display(app, &output);
    click_pref(app, app->display);
    CHECK(app->sizes->item_count == 8 && app->sizes->selected == 2 && strstr(app->sizes->items[5], "Host suggestion"));
    gui_key end, enter, escape;
    gui_key_translate(107, 0, 1, &end);
    gui_key_translate(28, 0, 1, &enter);
    gui_key_translate(1, 0, 1, &escape);
    prefs_key(app, &end);
    prefs_key(app, &enter);
    CHECK(request == 7 && !strcmp(app->apply->text, "Try size"));
    prefs_draw(app, canvas);
    output.status = GUI_DISPLAY_TRIAL;
    output.active = 7;
    output.seconds = 15;
    prefs_display(app, &output);
    CHECK(app->sizes->disabled && !strcmp(app->apply->text, "Keep") && !strcmp(app->back->text, "Revert"));
    click_pref(app, app->apply);
    CHECK(request == 7 && app->apply->disabled && !prefs_presented(app));
    prefs_draw(app, canvas);
    click_pref(app, app->apply);
    CHECK(request == 7);
    uint32_t digest = gui_canvas_digest(canvas);
    output.seconds = 1;
    prefs_display(app, &output);
    CHECK(app->apply->disabled && prefs_presented(app) && !app->apply->disabled);
    prefs_draw(app, canvas);
    CHECK(gui_canvas_digest(canvas) != digest);
    click_pref(app, app->apply);
    CHECK(request == -1);
    output.status = GUI_DISPLAY_SAVED;
    prefs_display(app, &output);
    CHECK(!app->sizes->disabled && app->sizes->selected == 7);
    prefs_pointer_button(app, app->sizes->x + 10, app->sizes->y + 8, 0x110, 1);
    click_pref(app, app->apply);
    CHECK(request == 0);
    output.status = GUI_DISPLAY_TRIAL;
    output.active = 0;
    prefs_display(app, &output);
    CHECK(!prefs_presented(app) && app->apply->disabled);
    gui_key tab;
    gui_key_translate(15, 0, 1, &tab);
    prefs_key(app, &tab);
    prefs_key(app, &enter);
    CHECK(request != -1);
    prefs_key(app, &escape);
    CHECK(request == -2 && app->display_page);
    output.status = GUI_DISPLAY_REVERTED;
    output.active = 7;
    prefs_display(app, &output);
    CHECK(app->sizes->selected == 7 && !app->apply->disabled);
    output.status = GUI_DISPLAY_BUSY;
    prefs_display(app, &output);
    click_pref(app, app->apply);
    CHECK(app->apply->disabled && request == -2);
    output.status = GUI_DISPLAY_FAILED;
    prefs_display(app, &output);
    CHECK(!app->apply->disabled);
    output.active = 0;
    prefs_display(app, &output);
    gui_focus(&app->ui, app->sizes);
    prefs_key(app, &end);
    output.count = 3;
    prefs_display(app, &output);
    CHECK(app->sizes->selected == 2 && !app->sizes->top && app->sizes->item_count == 3);
    output.count = 0;
    prefs_display(app, &output);
    CHECK(app->apply->disabled && gui_focused(&app->ui) == app->back && app->sizes->empty_text);
    prefs_key(app, &escape);
    CHECK(!app->display_page && app->wallpaper->visible && prefs_saves == before);
}

static int audio_count;

static int sound_sample(enum audio_action action, const char* program, int value, struct audio_state* state)
{
    CHECK(action == AUDIO_GET);
    if (audio_count < 0)
    {
        return -1;
    }
    state->count = audio_count;
    strcpy(state->programs[0].name, "Viewer");
    strcpy(state->programs[1].name, "Terminal");
    return 0;
}

static void test_prefs(gui_fontset* fonts)
{
    static prefs_app app;
    prefs_io io = {.save = fake_prefs_save};
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    CHECK(prefs_init(&app, fonts, NULL, &io, 440, 420) == 0 && !strcmp(app.done->text, "完成"));
    prefs_free(&app);
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    CHECK(prefs_init(&app, fonts, NULL, &io, 440, 420) == 0 && !strcmp(app.done->text, "Done"));
    /* 正常名 (plain) is selected before any stored choice. */
    CHECK(app.plain == 1 && app.names->selected == 1 && prefs_title(&app) == NULL);
    prefs_titles(&app, "Upsettings", "Settings");
    CHECK(!strcmp(prefs_title(&app), "Settings"));
    prefs_set(&app, 1, PREFS_LOCALE_AUTO, GUI_WALLPAPER_MOUNTAINS);
    gui_key right, left, tab;
    gui_key_translate(106, 0, 1, &right);
    gui_key_translate(105, 0, 1, &left);
    gui_key_translate(15, 0, 1, &tab);
    prefs_key(&app, &left); /* 整活名 */
    CHECK(prefs_saves == 1 && prefs_plain == 0 && prefs_locale == PREFS_LOCALE_AUTO && app.plain == 0);
    CHECK(!strcmp(prefs_title(&app), "Upsettings"));
    prefs_key(&app, &right); /* 正常名 again */
    CHECK(prefs_saves == 2 && prefs_plain == 1 && !strcmp(prefs_title(&app), "Settings"));
    prefs_key(&app, &tab);
    prefs_key(&app, &right); /* 中文 */
    CHECK(prefs_saves == 3 && prefs_locale == PREFS_LOCALE_ZH && prefs_plain == 1);
    CHECK(strstr(app.status->text, "Saved") != NULL);
    prefs_key(&app, &tab);
    prefs_key(&app, &right); /* the paper wallpaper; the others keep their values */
    CHECK(
        prefs_saves == 4 && prefs_wallpaper == GUI_WALLPAPER_PAPER && prefs_plain == 1
        && prefs_locale == PREFS_LOCALE_ZH
    );
    prefs_error = ESTALE;
    prefs_key(&app, &left);
    CHECK(strstr(app.status->text, "conflict"));
    prefs_error = EIO;
    prefs_key(&app, &left);
    CHECK(strstr(app.status->text, "Not saved") && !strstr(app.status->text, "errno"));
    prefs_error = -EIO;
    prefs_key(&app, &left);
    CHECK(strstr(app.status->text, "restart") && !strstr(app.status->text, "errno"));
    CHECK(app.outputs->empty_text && app.net_status->empty_text && app.sizes->empty_text);
    prefs_error = 0;
    static uint32_t pixels[440 * 420];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 440, 420, 440);
    prefs_draw(&app, &canvas);
    uint32_t digest = gui_canvas_digest(&canvas);
    prefs_draw(&app, &canvas);
    CHECK(gui_canvas_digest(&canvas) == digest);
    app.io.sound = sound_sample;
    audio_count = 2;
    click_pref(&app, app.sound);
    prefs_key(&app, &(gui_key){.pressed = 1, .sym = GUI_KEY_CHAR, .utf8 = "t"});
    CHECK(app.outputs->selected == 2);
    gui_focus(&app.ui, app.mute);
    audio_count = 1;
    prefs_refresh_sound(&app);
    CHECK(app.outputs->selected == -1 && gui_focused(&app.ui) == app.outputs);
    prefs_key(&app, &(gui_key){.pressed = 1, .sym = GUI_KEY_DOWN});
    CHECK(app.outputs->selected == 0);
    audio_count = -1;
    prefs_refresh_sound(&app);
    CHECK(app.outputs->disabled && gui_focused(&app.ui) == app.sound_back);
    click_pref(&app, app.sound_back);
    gui_key ctrl_q;
    gui_key_translate(16, GUI_MOD_CTRL, 1, &ctrl_q);
    prefs_key(&app, &ctrl_q);
    CHECK(app.quit == 1);
    prefs_free(&app);
}

static void test_prefs_title(gui_fontset* fonts, const char* font_dir)
{
    /* With a chrome, the style's title is drawn and the caller told to
     * retitle the window. */
    static prefs_app app;
    static gui_chrome chrome;
    prefs_io io = {.save = fake_prefs_save};
    CHECK(gui_chrome_open(&chrome, font_dir, "Settings") == 0);
    CHECK(prefs_init(&app, fonts, &chrome, &io, 440, 420) == 0);
    prefs_titles(&app, "Upsettings", "Settings");
    CHECK(!app.retitled && !strcmp(chrome.name, "Settings"));
    gui_key left;
    gui_key_translate(105, 0, 1, &left);
    prefs_key(&app, &left);
    CHECK(app.retitled && !strcmp(chrome.name, "Upsettings") && app.plain == 0);
    static uint32_t pixels[440 * 420];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 440, 420, 440);
    test_screen_sizes(&app, &canvas);
    prefs_free(&app);
    gui_chrome_close(&chrome);
}

static void test_tasks_text(void)
{
    /* A name with every awkward character, and a cut of the fields. */
    const char* stat = "42 (a) b (c) R 7 42 42 0 -1 0 0 0 0 0 120 3 0 0 20 0 3 0 500 102400 25 0 0";
    tasks_row row;
    CHECK(tasks_parse_stat(stat, strlen(stat), 4, &row) == 0);
    CHECK(row.pid == 42 && !strcmp(row.name, "a) b (c") && row.state == 'R' && row.parent == 7);
    CHECK(row.ticks == 123 && row.start == 500 && row.resident_kb == 100);
    CHECK(
        tasks_parse_stat(stat, 30, 4, &row) && tasks_parse_stat("42 a R", 6, 4, &row)
        && tasks_parse_stat("", 0, 4, &row)
    );
    CHECK(
        tasks_parse_stat("7 (x\ny\x1b) S 1 7 7 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 5 0 -3 0", 58, 4, &row) == 0
        && !strcmp(row.name, "x?y?") && row.resident_kb == 0
    );
    unsigned long long busy, all;
    CHECK(tasks_parse_cpu("cpu  10 1 5 80 4 0 0 0 0 0\ncpu0 1", &busy, &all) == 0 && busy == 16 && all == 100);
    CHECK(tasks_parse_cpu("intr 5", &busy, &all) == -1);
    unsigned long total, available;
    CHECK(
        tasks_parse_memory("MemTotal:  65536 kB\nMemFree: 9 kB\nMemAvailable: 40000 kB\n", &total, &available) == 0
        && total == 65536 && available == 40000
    );
    CHECK(tasks_parse_memory("MemTotal: 5 kB\nMemFree: 3 kB\n", &total, &available) == 0 && available == 3);
    CHECK(tasks_parse_memory("MemFree: 3 kB\n", &total, &available) == -1);
}

struct fake_kill
{
    int count, signal, result;
    long pid;
    unsigned long long start;
};

static int fake_kill(void* context, long pid, unsigned long long start, int signal)
{
    struct fake_kill* fake = context;
    ++fake->count;
    fake->pid = pid;
    fake->start = start;
    fake->signal = signal;
    return fake->result;
}

static void tasks_text(tasks_app* app, const char* text)
{
    tasks_sample(app, text, strlen(text));
}

static void tasks_press(tasks_app* app, uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    tasks_key(app, &key);
}

static const char* task_at(const tasks_app* app, int index)
{
    return index < app->shown_count ? app->rows[app->shown[index]].name : "";
}

static void paint_tasks(void* user, gui_canvas* canvas)
{
    tasks_draw(user, canvas);
}

static void test_samples(gui_fontset* fonts, const char* directory)
{
    CHECK(!tasks_complete("1/stat", "1 (split\nname) S 1"));
    CHECK(!tasks_complete("1/stat", "1 (split\nname) S 1\n"));
    CHECK(!tasks_complete("42/stat", "42 (a)\n"));
    CHECK(tasks_complete("42/stat", "42 (a)\nb) S 7 42 42 0 -1 0 0 0 0 0 120 3 0 0 20 0 3 0 500 102400 25\n"));
    CHECK(tasks_complete("stat", "cpu 1 2 3 4\ncpu0 "));
    CHECK(!tasks_complete("meminfo", "MemTotal: 12\nMemAvailable: 4"));
    CHECK(!tasks_complete("meminfo", "MemAvailable: 4\nMemTotal: 12"));
    CHECK(tasks_complete("meminfo", "MemTotal: 12\nMemAvailable: 4\n"));

    enum
    {
        W = 600,
        H = 452
    };

    static tasks_app app;
    static tasks_snapshot next;
    static uint32_t pixels[3][W * H];
    gui_buffer_age age[2] = {0};
    tasks_io io = {0};
    gui_chrome chrome;
    CHECK(!gui_chrome_open(&chrome, directory, "Tasks"));
    CHECK(tasks_init(&app, fonts, &chrome, &io, W, H) == 0);
    const int sizes[] = {10, 34, 100};
    for (int size = 0; size < 3; ++size)
    {
        int n = sizes[size];
        next.count = n;
        for (int i = 0; i < n; ++i)
        {
            next.rows[i] = (tasks_row){
                .pid = i + 1,
                .start = 10,
                .state = 'S',
                .may = i > 0,
                .resident_kb = 80,
                .name = "test",
                .user = "root"
            };
        }
        for (int frame = 0; frame < 6; ++frame)
        {
            gui_damage damage = {0};
            if (frame == 1 || frame == 3)
            {
                next.uptime += 100;
            }
            if (frame == 2)
            {
                next.rows[2].state = 'R';
            }
            if (frame == 4)
            {
                next.rows[1].resident_kb = 120;
            }
            tasks_apply(&app, &next, &damage);
            if (frame == 5)
            {
                CHECK(!damage.count);
                continue;
            }
            CHECK(damage.count == 1);
            if (frame)
            {
                CHECK(damage.rects[0].height < 80);
            }
            gui_canvas canvas;
            gui_canvas_init(&canvas, pixels[frame % 2], W, H, W);
            gui_paint(&canvas, age, frame % 2, &damage, paint_tasks, &app);
            if (frame == 1 || frame == 3)
            {
                const int top = H - OK_THEME_BORDER_WINDOW - OK_THEME_STATUS_HEIGHT;
                const gui_rect r = damage.rects[0];
                int changed = 0, missed = 0;
                for (int y = top; y < H - OK_THEME_BORDER_WINDOW; ++y)
                {
                    for (int x = 0; x < W; ++x)
                    {
                        if (pixels[2][y * W + x] != pixels[frame % 2][y * W + x])
                        {
                            ++changed;
                            missed |= x < r.x || x >= r.x + r.width || y < r.y || y >= r.y + r.height;
                        }
                    }
                }
                CHECK(changed && !missed);
            }
            gui_canvas_init(&canvas, pixels[2], W, H, W);
            tasks_draw(&app, &canvas);
            CHECK(!memcmp(pixels[2], pixels[frame % 2], sizeof(pixels[2])));
        }
    }
    tasks_free(&app);
    gui_chrome_close(&chrome);
}

static void test_tasks(gui_fontset* fonts)
{
    enum
    {
        DELETE = 111,
        ENTER = 28,
        TAB = 15,
        ESC = 1,
        DOWN = 108,
        KEY_1 = 2,
        KEY_2 = 3,
        KEY_6 = 7
    };
    static struct fake_kill fake;
    tasks_io io = {.kill = fake_kill, .context = &fake};
    static tasks_app app;
    CHECK(tasks_init(&app, fonts, NULL, &io, 600, 420 + GUI_CONTENT_Y) == 0);
    tasks_text(
        &app,
        "T 1000 100 2000 65536 40000\nP 1 0 0 S 1 0 50 400 root init\nP 9 1 1000 S 1 10 20 2048 tab my editor\n"
        "P 12 1 1000 R 1 20 30 100 tab Runaway\nP 5 1 0 S 0 5 0 900 root netd\nP 20 9 1000 Z 1 30 0 0 tab gone\n"
    );
    CHECK(app.count == 5 && app.shown_count == 5 && app.permille == 0 && app.end_button->disabled);
    /* Shares since the last sample; a new process counts from its start. */
    tasks_text(
        &app,
        "T 1200 300 2400 65536 40000\nP 1 0 0 S 1 0 50 400 root init\nP 9 1 1000 S 1 10 60 2048 tab my editor\n"
        "P 12 1 1000 R 1 20 180 100 tab Runaway\nP 5 1 0 S 0 5 0 900 root netd\nP 20 9 1000 Z 1 30 0 0 tab gone\n"
        "P 30 9 1000 S 1 1100 10 8 tab new\nbroken line\nP 31 x\n"
    );
    CHECK(
        app.count == 6 && app.permille == 500 && !strcmp(task_at(&app, 0), "Runaway")
        && app.rows[app.shown[0]].permille == 375 && !strcmp(task_at(&app, 1), "my editor")
        && app.rows[app.shown[1]].permille == 100 && !strcmp(task_at(&app, 2), "new")
        && !strcmp(task_at(&app, 3), "init")
    );
    CHECK(
        strstr(app.status->text, "6 tasks") && strstr(app.status->text, "CPU 50.0%")
        && strstr(app.status->text, "24.9 of 64.0 MiB") && strstr(app.status->text, "Up 0:00:12")
    );
    tasks_press(&app, 49, 0);
    tasks_press(&app, 18, 0);
    tasks_press(&app, 20, 0);
    CHECK(app.selected == 5);
    app.selected = 0;
    /* Sorting: a column again turns the order round. */
    tasks_press(&app, KEY_2, GUI_MOD_CTRL);
    CHECK(!strcmp(task_at(&app, 0), "init") && !strcmp(task_at(&app, 1), "netd"));
    tasks_press(&app, KEY_2, GUI_MOD_CTRL);
    CHECK(!strcmp(task_at(&app, 0), "new"));
    tasks_press(&app, KEY_1, GUI_MOD_CTRL);
    CHECK(!strcmp(task_at(&app, 0), "gone") && !strcmp(task_at(&app, 5), "Runaway"));
    tasks_press(&app, KEY_6, GUI_MOD_CTRL);
    CHECK(!strcmp(task_at(&app, 0), "my editor") && !strcmp(task_at(&app, 1), "netd"));
    tasks_pointer_button(&app, app.list->x + app.list->width - 160, app.list->y - 5, 0x110, 1);
    CHECK(app.sort == TASKS_CPU && !strcmp(task_at(&app, 0), "Runaway"));

    /* Search by name (any case), user and PID; the selection must match. */
    tasks_press(&app, DOWN, 0);
    CHECK(app.selected == 12 && !app.end_button->disabled);
    tasks_press(&app, 33, GUI_MOD_CTRL);
    CHECK(gui_focused(&app.ui) == app.search);
    tasks_paste(&app, "NET", 3);
    CHECK(!strlen(app.search->text)); /* nothing asked for it */
    tasks_press(&app, 49, 0), tasks_press(&app, 18, GUI_MOD_SHIFT), tasks_press(&app, 20, 0);
    app.ui.dirty = 0;
    tasks_press(&app, 42, 0);
    CHECK(!app.ui.dirty);
    struct fake_clip clip = {.fail = 1};
    app.ui.clipboard = (gui_clipboard){.copy = fake_clip_copy, .context = &clip};
    tasks_press(&app, 30, GUI_MOD_CTRL);
    tasks_press(&app, 45, GUI_MOD_CTRL);
    CHECK(!strcmp(app.message, "Copy failed") && !strcmp(app.search->text, "nEt") && app.search->marked);
    CHECK(app.shown_count == 1 && !strcmp(task_at(&app, 0), "netd") && app.selected == 0 && app.end_button->disabled);
    tasks_press(&app, DOWN, 0);
    CHECK(gui_focused(&app.ui) == app.list && app.selected == app.rows[app.shown[0]].pid);
    tasks_press(&app, ESC, 0);
    CHECK(app.shown_count == 6 && gui_focused(&app.ui) == app.list);
    gui_set_text(app.search, "roo");
    tasks_press(&app, KEY_2, GUI_MOD_CTRL);
    CHECK(app.shown_count == 2);
    gui_set_text(app.search, "3");
    tasks_press(&app, KEY_2, GUI_MOD_CTRL);
    CHECK(app.shown_count == 1 && !strcmp(task_at(&app, 0), "new"));
    gui_set_text(app.search, "nothing");
    tasks_press(&app, KEY_2, GUI_MOD_CTRL);
    tasks_press(&app, DOWN, 0);
    CHECK(app.shown_count == 0 && app.selected == 0);
    tasks_press(&app, ESC, 0);

    /* Refusals: PID 1, another user's, an ended one; no signal is sent. */
    const long refused[] = {1, 5, 20};
    const char* const why[] = {"runs the system", "another user", "already ended"};
    for (int index = 0; index < 3; ++index)
    {
        app.selected = refused[index];
        tasks_press(&app, DELETE, 0);
        CHECK(app.step == TASKS_IDLE && strstr(app.message, why[index]) && app.end_button->disabled);
        tasks_press(&app, DELETE, GUI_MOD_SHIFT);
        CHECK(app.step == TASKS_IDLE);
    }
    CHECK(fake.count == 0);

    /* Asking: Enter alone answers "Cancel", and a held key nothing. */
    app.selected = 12;
    tasks_press(&app, DELETE, 0);
    CHECK(
        app.step == TASKS_ASK && app.confirm_button->visible && gui_focused(&app.ui) == app.cancel_button
        && !strcmp(app.message, "End Runaway? Unsaved work in it is lost.")
    );
    gui_key held;
    gui_focus(&app.ui, app.list);
    tasks_press(&app, ENTER, 0);
    CHECK(gui_focused(&app.ui) == app.cancel_button && !fake.count);
    gui_key_translate(ENTER, 0, 2, &held);
    tasks_key(&app, &held);
    CHECK(app.step == TASKS_ASK);
    tasks_press(&app, TAB, 0);
    CHECK(gui_focused(&app.ui) == app.confirm_button);
    tasks_press(&app, 106, 0);
    CHECK(gui_focused(&app.ui) == app.cancel_button);
    tasks_press(&app, ENTER, 0);
    CHECK(
        app.step == TASKS_IDLE && fake.count == 0 && !app.confirm_button->visible && gui_focused(&app.ui) == app.list
    );

    /* Confirmed: SIGTERM to that very process; ignored, the forced end. */
    tasks_press(&app, DELETE, 0);
    tasks_press(&app, TAB, GUI_MOD_SHIFT);
    CHECK(gui_focused(&app.ui) == app.confirm_button);
    tasks_press(&app, ENTER, 0);
    CHECK(
        app.step == TASKS_WAITING && fake.count == 1 && fake.signal == 15 && fake.pid == 12 && fake.start == 20
        && app.resample
    );
    const char* alive = "T %d 300 2400 65536 40000\nP 12 1 1000 R 1 20 180 100 tab Runaway\n";
    char text[256];
    snprintf(text, sizeof(text), alive, 1400);
    tasks_text(&app, text);
    CHECK(app.step == TASKS_WAITING && !app.resample);
    snprintf(text, sizeof(text), alive, 1500);
    tasks_text(&app, text);
    CHECK(
        app.step == TASKS_ASK_FORCE && strstr(app.message, "has not ended")
        && !strcmp(app.confirm_button->text, "Force end")
    );
    tasks_pointer_button(&app, app.confirm_button->x + 5, app.confirm_button->y + 5, 0x110, 1);
    tasks_pointer_button(&app, app.confirm_button->x + 5, app.confirm_button->y + 5, 0x110, 0);
    CHECK(app.step == TASKS_KILLED && fake.count == 2 && fake.signal == 9);
    tasks_text(&app, "T 1600 300 2400 65536 40000\n");
    CHECK(app.step == TASKS_IDLE && !strcmp(app.message, "Runaway has ended.") && app.selected == 0);
    tasks_text(&app, "T 2200 300 2400 65536 40000\n");
    CHECK(!app.message[0] && !app.question->visible);

    /* The PID now names another process; the kernel refuses; a failure. */
    tasks_text(&app, "T 2300 300 2400 65536 40000\nP 12 1 1000 R 1 20 180 100 tab Runaway\n");
    app.selected = 12;
    const int results[] = {ESRCH, EPERM, EINVAL};
    const char* const said[] = {"has ended", "another user", "Could not end"};
    for (int index = 0; index < 3; ++index)
    {
        fake.result = results[index];
        tasks_press(&app, DELETE, GUI_MOD_SHIFT);
        CHECK(app.step == TASKS_ASK_FORCE);
        tasks_press(&app, TAB, GUI_MOD_SHIFT);
        tasks_press(&app, ENTER, 0);
        CHECK(app.step == TASKS_IDLE && strstr(app.message, said[index]));
    }
    fake.result = 0;
    tasks_press(&app, DELETE, 0);
    tasks_text(&app, "T 2400 300 2400 65536 40000\nP 12 1 1000 R 1 2390 0 100 tab other\n");
    CHECK(app.step == TASKS_IDLE && strstr(app.message, "has ended") && gui_focused(&app.ui) == app.list);

    tasks_text(&app, "T 2450 300 2400 65536 40000\nP 9 1 1000 S 1 10 60 2048 tab editor\n");
    CHECK(app.selected == 9 && gui_focused(&app.ui) == app.list);
    gui_focus(&app.ui, app.search);
    tasks_text(&app, "T 2475 300 2400 65536 40000\nP 10 1 1000 S 1 10 60 2048 tab viewer\n");
    CHECK(gui_focused(&app.ui) == app.search);
    gui_focus(&app.ui, app.list);
    /* In Chinese. */
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    tasks_text(&app, "T 2500 300 2400 65536 40000\nP 12 1 1000 R 1 2390 0 100 tab other\n");
    app.selected = 12;
    tasks_press(&app, DELETE, 0);
    CHECK(!strcmp(app.message, "结束 other？没保存的内容会丢失。") && strstr(app.status->text, "1 个任务"));
    tasks_press(&app, ESC, 0);
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);

    /* More processes than rows; scrolling follows the selection. */
    static char many[TASKS_MAX * 64];
    size_t used = 0;
    for (int index = 0; index < TASKS_MAX + 9; ++index)
    {
        used += (size_t)snprintf(many + used, sizeof(many) - used, "P %d 1 0 S 0 1 0 1 root p\n", index + 100);
    }
    tasks_sample(&app, many, used);
    CHECK(app.count == TASKS_MAX && app.shown_count == TASKS_MAX);
    tasks_press(&app, 107, 0);
    CHECK(app.selected == app.rows[app.shown[TASKS_MAX - 1]].pid && app.list->offset > 0);
    uint32_t* pixels = calloc(600 * (420 + GUI_CONTENT_Y), 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 600, 420 + GUI_CONTENT_Y, 600);
    tasks_draw(&app, &canvas);
    uint32_t digest = gui_canvas_digest(&canvas);
    tasks_draw(&app, &canvas);
    CHECK(digest == gui_canvas_digest(&canvas));
    free(pixels);
    tasks_free(&app);
}

/* ---- input methods -------------------------------------------------------- */

static gui_text_edit composing(const char* preedit)
{
    return (gui_text_edit){
        .commit = "",
        .preedit = preedit,
        .preedit_length = strlen(preedit),
        .begin = (int)strlen(preedit),
        .end = (int)strlen(preedit)
    };
}

static gui_text_edit committing(const char* text, uint32_t before)
{
    return (gui_text_edit){.commit = text, .commit_length = strlen(text), .preedit = "", .before = before};
}

static void test_text_input(gui_fontset* fonts)
{
    gui_ui ui;
    gui_text_state state;
    gui_ui_init(&ui, fonts);
    gui_widget* entry = gui_entry(&ui, 0, 0, 300, 24, "ab", count_action, NULL);
    gui_secret secret = {.bytes = "word", .length = 4};
    gui_widget* field = gui_secret_field(&ui, 0, 30, 300, 24, &secret, NULL, NULL);
    gui_text_edit edit = composing("ni'hao");
    gui_focus(&ui, field);
    CHECK(!gui_ui_text_state(&ui, &state) && !gui_ui_text_edit(&ui, &edit)); /* never for a password */
    CHECK(secret.length == 4 && !ui.preedit.length);
    gui_focus(&ui, entry);
    CHECK(gui_ui_text_state(&ui, &state) && state.length == 2 && !memcmp(state.text, "ab", 2));
    CHECK(gui_ui_text_edit(&ui, &edit) && !strcmp(ui.preedit.text, "ni'hao") && !strcmp(entry->text, "ab"));
    edit = committing(ZHONG WEN, 0);
    size_t caret = entry->caret;
    CHECK(gui_ui_text_edit(&ui, &edit) && !ui.preedit.length && entry->caret == caret + 6 && strlen(entry->text) == 8);
    edit = committing("x", 3); /* the last character deleted, then x */
    CHECK(gui_ui_text_edit(&ui, &edit) && entry->caret == caret + 4 && strstr(entry->text, ZHONG "x"));
    edit = composing("ni");
    gui_ui_text_edit(&ui, &edit);
    unsigned number = ui.text_field;
    gui_ui_text_reset(&ui);
    CHECK(!ui.preedit.length && ui.text_field != number);
    /* A preedit longer than the field keeps is cut at a character. */
    static char longest[4096];
    for (size_t at = 0; at + 3 < sizeof(longest); at += 3)
    {
        memcpy(longest + at, ZHONG, 3);
    }
    edit = composing(longest);
    gui_ui_text_edit(&ui, &edit);
    CHECK(ui.preedit.length < sizeof(ui.preedit.text) && ui.preedit.length % 3 == 0 && ui.preedit.length > 0);
    char* joined = gui_preedit_splice(&(gui_preedit){.text = "--", .length = 2}, "abcd", 4, 1);
    CHECK(joined && !strcmp(joined, "a--bcd"));
    free(joined);
    gui_ui_free(&ui);

    struct fake_fs fs = {0};
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(editor_init(&ed, fonts, NULL, &io, 400, 300 + GUI_CONTENT_Y) == 0);
    editor_open(&ed, "/root/note.txt");
    type(&ed, "one");
    edit = composing("zhong");
    editor_text_edit(&ed, &edit);
    CHECK(document_is(&ed, "one")); /* composing is no part of the document */
    edit = committing(ZHONG, 0);
    editor_text_edit(&ed, &edit);
    CHECK(document_is(&ed, "one" ZHONG) && ed.caret == 6);
    editor_press(&ed, 102, GUI_MOD_SHIFT); /* Shift+Home: only the commit replaces the selection. */
    edit = composing("w");
    editor_text_edit(&ed, &edit);
    CHECK(document_is(&ed, "one" ZHONG) && ed.marked);
    edit = committing(WEN, 0);
    editor_text_edit(&ed, &edit);
    CHECK(document_is(&ed, WEN));
    for (int count = 0; count < 5; ++count)
    {
        ctrl(&ed, 44);
    }
    CHECK(document_is(&ed, "")); /* undo takes commits back as typing */
    CHECK(editor_text_state(&ed, &state));
    editor_free(&ed);
}

/* Every button's label fits its button, with room to its border. */
static void labels_fit(gui_ui* ui, gui_fontset* fonts, const char* app)
{
    for (int index = 0; index < ui->count; ++index)
    {
        const gui_widget* widget = &ui->widgets[index];
        if (widget->kind == GUI_BUTTON && gui_text_width(fonts, widget->text, widget->length) + 6 > widget->width)
        {
            fprintf(
                stderr,
                "%s: \"%s\" is %d wide, its button %d\n",
                app,
                widget->text,
                gui_text_width(fonts, widget->text, widget->length),
                widget->width
            );
            CHECK(!"the label fits");
        }
    }
}

/* The windows in both languages, at the sizes the programs open with. */
static void test_languages(gui_fontset* fonts, const char* font_dir)
{
    gui_fontset* small = gui_open_ui_fonts(font_dir, 14); /* wllogs */
    static struct fake_fs fs;
    static struct fake_tree tree;
    static struct fake_logs log = {.path = "/var/log/system.log"};
    fake_add(&tree, "/root/one.txt", 0);
    CHECK(small != NULL);
    for (int chinese = 0; small && chinese < 2; ++chinese)
    {
        gui_names_configure(GUI_NAMES_PLAIN, chinese ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
        editor_io document = {.load = fake_load, .save = fake_save, .context = &fs};
        static editor ed;
        CHECK(editor_init(&ed, fonts, NULL, &document, 560, 400 + GUI_CONTENT_Y) == 0);
        labels_fit(&ed.ui, fonts, "wledit");
        editor_paste_failed(&ed, ENOENT);
        CHECK(!strcmp(ed.status->text, chinese ? "没有可粘贴的内容  LF  UTF-8" : "Nothing to paste  LF  UTF-8"));
        editor_free(&ed);
        files_io files = {
            .list = fake_list,
            .copy = fake_copy,
            .rename = fake_rename,
            .remove = fake_remove,
            .mkdir = fake_mkdir,
            .open = fake_open,
            .context = &tree
        };
        static files_app app;
        CHECK(files_init(&app, fonts, NULL, &files, 560, 420 + GUI_CONTENT_Y) == 0);
        labels_fit(&app.ui, fonts, "wlfiles");
        files_chdir(&app, "/root");
        CHECK(!strcmp(app.message, chinese ? "1 项" : "1 entry"));
        files_free(&app);
        logs_io logs = {.size = fake_size, .read = fake_read, .context = &log};
        static logs_app viewer;
        CHECK(logs_init(&viewer, small, NULL, &logs, 600, 420 + GUI_CONTENT_Y) == 0);
        labels_fit(&viewer.ui, small, "wllogs");
        logs_select(&viewer, 2);
        CHECK(!strcmp(viewer.title->text, chinese ? "上次的日志" : "Previous log"));
        logs_free(&viewer);
    }
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    gui_fontset_close(small);
}

static void test_find(void)
{
    gui_find bar = {0};
    gui_widget query = {.text = "aa", .length = 2};
    gui_pattern_set(&bar.pattern, &query, 0);
    gui_find_scan(&bar, "aAaaa", 5, 7);
    CHECK(bar.count == 2 && bar.offsets[0] == 7 && bar.offsets[1] == 9);
    gui_find_step(&bar, -1);
    CHECK(bar.current == 1);
    gui_find_step(&bar, 1);
    CHECK(!bar.current);
    gui_find_clear(&bar);
    query = (gui_widget){.text = "a", .length = 1};
    gui_pattern_set(&bar.pattern, &query, 1);
    gui_find_scan(
        &bar,
        "Aa\xcc\x81"
        "a",
        5,
        0
    );
    CHECK(bar.count == 1 && bar.offsets[0] == 4);
    query = (gui_widget){.text = "中", .length = 3};
    gui_pattern_set(&bar.pattern, &query, 0);
    CHECK(gui_pattern_next(&bar.pattern, "中文", 6, 0) == 0);
    query.length = 0;
    gui_pattern_set(&bar.pattern, &query, 0);
    CHECK(gui_pattern_next(&bar.pattern, "abc", 3, 0) == 3);
    gui_find_free(&bar);
}

static void editor_button(editor* ed, gui_widget* button)
{
    editor_pointer_button(ed, button->x + 5, button->y + 6, 0x110, 1);
    editor_pointer_button(ed, button->x + 5, button->y + 6, 0x110, 0);
}

static void test_editor_encodings(gui_fontset* fonts)
{
    static const struct
    {
        const char *name, *bytes, *suffix;
        size_t length, added;
    } cases[] = {
        {"UTF-16LE", "\xff\xfe-N=\xd8\0\xde\xac \r\0\n\0", "a\0", 14, 2},
        {"UTF-16BE", "\xfe\xffN-\xd8=\xde\0 \xac\0\r\0\n", "\0a", 14, 2},
        {"GB18030", "\xd6\xd0\x94\x39\xfc\x36\xa2\xe3\r\n", "a", 10, 1},
        {"UTF-8 BOM", "\xef\xbb\xbf中😀€\r\n", "a", 15, 1}
    };

    static editor ed;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i)
    {
        struct fake_fs fs = {.path = "code.py", .exists = 1, .length = cases[i].length};
        memcpy(fs.data, cases[i].bytes, fs.length);
        editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
        CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
        editor_open(&ed, fs.path);
        CHECK(document_is(&ed, "中😀€\r\n") && ed.crlf && strstr(ed.status->text, cases[i].name));
        ctrl(&ed, 20);
        CHECK(!ed.length && ed.encoding == GUI_UTF8);
        editor_press(&ed, 15, GUI_MOD_CTRL);
        CHECK(strstr(ed.status->text, cases[i].name));
        ctrl(&ed, 107);
        type(&ed, "a");
        editor_save(&ed);
        CHECK(!ed.dirty && fs.length == cases[i].length + cases[i].added);
        CHECK(
            !memcmp(fs.data, cases[i].bytes, cases[i].length)
            && !memcmp(fs.data + cases[i].length, cases[i].suffix, cases[i].added)
        );
        editor_press(&ed, 31, GUI_MOD_CTRL | GUI_MOD_SHIFT);
        gui_set_text(ed.path_entry, "copy.lua");
        editor_press(&ed, 28, 0);
        CHECK(!strcmp(fs.path, "copy.lua") && ed.code.language == LUA && strstr(ed.status->text, cases[i].name));
        CHECK(fs.length == cases[i].length + cases[i].added && !memcmp(fs.data, cases[i].bytes, cases[i].length));
        editor_open(&ed, fs.path);
        CHECK(document_is(&ed, "中😀€\r\na"));
        memcpy(fs.data, "\xff\xfe\x00\xd8", 4);
        fs.length = 4;
        editor_disk_changed(&ed);
        CHECK(document_is(&ed, "中😀€\r\na") && strstr(ed.status->text, cases[i].name));
        ctrl(&ed, 49);
        CHECK(!ed.length && ed.encoding == GUI_UTF8);
        editor_free(&ed);
    }
    char* bytes = NULL;
    size_t length;
    CHECK(gui_encode_document("abc", 3, 6, GUI_UTF16_BE, &bytes, &length) == EFBIG && !bytes);
    const char* lowest = "\x81\x30\x81\x30";
    char* raw = strdup(lowest);
    enum gui_encoding kind = GUI_UTF8;
    length = 4;
    CHECK(
        !gui_decode_document(&raw, &length, 4, &kind, 0) && kind == GUI_GB18030 && length == 2
        && !memcmp(raw, "\xc2\x80", 2)
    );
    CHECK(!gui_encode_document(raw, length, 4, kind, &bytes, &length) && length == 4 && !memcmp(bytes, lowest, 4));
    free(raw);
    free(bytes);
}

static void test_editor_blocks(gui_fontset* fonts)
{
    static editor ed;
    struct fake_fs fs = {.path = "code.py", .exists = 1, .data = "if x:\r\n\tpass\r\nnext"};
    fs.length = strlen(fs.data);
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, fs.path);
    ed.mark = 14;
    ed.caret = 2;
    ed.marked = 1;
    editor_press(&ed, 15, 0);
    CHECK(document_is(&ed, "    if x:\r\n\t\tpass\r\nnext") && ed.marked && !ed.caret && ed.change_at == 1);
    editor_undo(&ed);
    CHECK(document_is(&ed, fs.data) && ed.mark == 14 && ed.caret == 2 && !ed.dirty);
    editor_redo(&ed);
    editor_press(&ed, 15, GUI_MOD_SHIFT);
    CHECK(document_is(&ed, fs.data) && ed.marked && !ed.caret && ed.change_at == 2);
    ctrl(&ed, 107);
    type(&ed, "abc");
    editor_press(&ed, 14, 0);
    editor_press(&ed, 14, 0);
    editor_undo(&ed);
    CHECK(document_is(&ed, "if x:\r\n\tpass\r\nnextabc"));
    editor_undo(&ed);
    CHECK(document_is(&ed, fs.data));
    ctrl(&ed, 30);
    type(&ed, "rename");
    editor_undo(&ed);
    CHECK(document_is(&ed, fs.data) && ed.marked);
    editor_free(&ed);
}

static void test_editor_words(gui_fontset* fonts)
{
    static editor ed;
    struct fake_fs fs = {.path = "note", .exists = 1, .data = "Cat cat cat_ cat9 bobcat (cat)\n"};
    fs.length = strlen(fs.data);
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, fs.path);
    ctrl(&ed, 35);
    type(&ed, "cat");
    CHECK(ed.find.count == 6 && ed.words->visible);
    editor_press(&ed, 17, GUI_MOD_ALT);
    CHECK(ed.find.count == 3 && !strcmp(ed.find.count_label->text, "1 / 3"));
    editor_press(&ed, 46, GUI_MOD_ALT);
    CHECK(ed.find.count == 2 && ed.mark == 4);
    editor_press(&ed, 15, 0);
    type(&ed, "dog");
    editor_press(&ed, 28, GUI_MOD_CTRL);
    CHECK(document_is(&ed, "Cat dog cat_ cat9 bobcat (dog)\n") && !ed.find.count && ed.change_count == 1);
    editor_undo(&ed);
    CHECK(document_is(&ed, fs.data) && ed.find.count == 2);
    editor_button(&ed, ed.words);
    CHECK(ed.find.count == 5);
    ctrl(&ed, 34);
    CHECK(!ed.words->visible);
    editor_free(&ed);
}

static void test_editor_wrap(gui_fontset* fonts)
{
    static editor ed;
    struct fake_fs fs = {.path = "note.cpp", .exists = 1};
    for (int i = 0; i < 20; ++i)
    {
        strcat(fs.data, "int 中e\xcc\x81 ");
    }
    strcat(fs.data, "\r\nend");
    fs.length = strlen(fs.data);
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    CHECK(!editor_init(&ed, fonts, NULL, &io, 400, 432));
    editor_open(&ed, fs.path);
    int height = ed.text->content_height;
    editor_press(&ed, 44, GUI_MOD_ALT);
    CHECK(
        ed.wrapped && ed.wrap.count > 1 && ed.text->content_height > height && !ed.dirty && document_is(&ed, fs.data)
    );
    if (ed.wrap.count)
    {
        size_t start = ed.wrap.breaks[0].at;
        CHECK(ed.data[start - 1] == ' ');
        editor_press(&ed, 108, 0);
        CHECK(ed.caret == start && ed.view_start == start);
        gui_text_state state;
        CHECK(editor_text_state(&ed, &state) && ed.caret_line == 1);
        int left = ed.text->x + ed.gutter + 8;
        int top = ed.text->y + 10;
        editor_pointer_button(&ed, left, top, 0x110, 1);
        editor_pointer_button(&ed, left, top, 0x110, 0);
        CHECK(!ed.caret);
        editor_press(&ed, 108, 0);
        editor_press(&ed, 103, 0);
        CHECK(!ed.caret);
        int x = ed.text->x + ed.gutter + 8, y = ed.text->y + 10 + gui_fontset_line_height(fonts) + 2;
        editor_pointer_button(&ed, x, y, 0x110, 1);
        editor_pointer_button(&ed, x, y, 0x110, 0);
        CHECK(ed.caret == start);
        size_t count = ed.wrap.count;
        type(&ed, "\n");
        CHECK(ed.data[start] == '\r' && ed.data[start + 1] == '\n');
        editor_undo(&ed);
        CHECK(document_is(&ed, fs.data) && ed.wrap.count == count && ed.wrap.breaks[0].at == start);
    }
    ctrl(&ed, 34);
    type(&ed, "2\n");
    CHECK(ed.caret == ed.length - 3);
    editor_press(&ed, 44, GUI_MOD_ALT);
    CHECK(!ed.wrapped && ed.text->content_height == height && ed.caret == ed.length - 3);
    editor_free(&ed);
}

static void test_editor_find(gui_fontset* fonts)
{
    struct fake_fs fs = {.path = "note", .data = "Cat cat\r\n猫cat\r\n", .exists = 1};
    fs.length = strlen(fs.data);
    editor_io io = {.load = fake_load, .save = fake_save, .context = &fs};
    static editor ed;
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "note");
    CHECK(ed.crlf && strstr(ed.status->text, "CRLF"));
    editor_press(&ed, 107, 0);
    CHECK(ed.caret == 7);
    editor_press(&ed, 106, 0);
    CHECK(ed.caret == 9);
    editor_press(&ed, 14, 0);
    CHECK(document_is(&ed, "Cat cat猫cat\r\n"));
    editor_undo(&ed);
    CHECK(ed.caret == 9);
    editor_press(&ed, 105, 0);
    CHECK(ed.caret == 7);
    editor_press(&ed, 111, 0);
    CHECK(document_is(&ed, "Cat cat猫cat\r\n"));
    editor_undo(&ed);
    ctrl(&ed, 102);
    ctrl(&ed, 33);
    gui_find* bar = &ed.find;
    type(&ed, "cat");
    CHECK(bar->count == 3 && ed.mark == 0 && ed.caret == 3 && !ed.dirty);
    editor_press(&ed, 28, GUI_MOD_SHIFT);
    CHECK(ed.mark == 12 && ed.caret == 15);
    editor_button(&ed, bar->next);
    CHECK(!ed.mark && ed.caret == 3);
    editor_press(&ed, 1, 0);
    gui_damage damage = {0};
    gui_key next;
    gui_key_translate(61, 0, 1, &next);
    editor_key_damage(&ed, &next, &damage);
    CHECK(bar->mode == GUI_FIND && ed.mark == 4 && damage.count == 1 && damage.rects[0].height == ed.height);
    editor_button(&ed, bar->match_case);
    CHECK(bar->count == 2 && ed.mark == 4);
    /* A word ends before CR LF. Next and Previous start from the caret. */
    int x, y;
    point_of(&ed, 0, 0, 7, &x, &y);
    editor_pointer_button(&ed, x + 40, y, 0x110, 2);
    editor_pointer_button(&ed, x + 40, y, 0x110, 0);
    CHECK(ed.mark == 4 && ed.caret == 7);
    point_of(&ed, 1, 9, 12, &x, &y);
    editor_pointer_button(&ed, x, y, 0x110, 1);
    editor_pointer_button(&ed, x, y, 0x110, 0);
    CHECK(ed.caret == 12);
    editor_button(&ed, bar->next);
    CHECK(ed.mark == 12 && ed.caret == 15);
    editor_pointer_button(&ed, x, y, 0x110, 1);
    editor_pointer_button(&ed, x, y, 0x110, 0);
    editor_button(&ed, bar->previous);
    CHECK(ed.mark == 4 && ed.caret == 7);
    ctrl(&ed, 35);
    CHECK(bar->mode == GUI_REPLACE);
    /* Replace first shows a match that is not selected. */
    point_of(&ed, 1, 9, 12, &x, &y); /* one more row of fields moved the text */
    editor_pointer_button(&ed, x, y, 0x110, 1);
    editor_pointer_button(&ed, x, y, 0x110, 0);
    editor_button(&ed, bar->one);
    CHECK(!ed.dirty && ed.mark == 12 && ed.caret == 15);
    editor_button(&ed, bar->previous);
    CHECK(ed.mark == 4);
    gui_focus(&ed.ui, bar->query);
    editor_press(&ed, 15, 0);
    CHECK(gui_focused(&ed.ui) == bar->extra);
    gui_text_edit ime = {.commit = "猫", .commit_length = 3, .preedit = ""};
    CHECK(gui_ui_text_reserve(&ed.ui, &ime));
    ime.prepared = 1;
    editor_text_edit(&ed, &ime);
    editor_press(&ed, 28, 0);
    CHECK(document_is(&ed, "Cat 猫\r\n猫cat\r\n") && ed.change_at == 1 && bar->count == 1);
    ctrl(&ed, 44);
    CHECK(document_is(&ed, fs.data) && !ed.dirty && bar->count == 2);
    editor_button(&ed, bar->all);
    CHECK(document_is(&ed, "Cat 猫\r\n猫猫\r\n") && ed.change_at == 1 && !bar->count);
    editor_undo(&ed);
    CHECK(document_is(&ed, fs.data) && !ed.dirty);
    editor_redo(&ed);
    ctrl(&ed, 33);
    gui_text_edit composing = {.preedit = "mao", .preedit_length = 3, .commit = ""};
    editor_text_edit(&ed, &composing);
    CHECK(!strcmp(bar->query->text, "cat") && ed.ui.preedit.length == 3);
    ime.prepared = 0;
    editor_text_edit(&ed, &ime);
    CHECK(bar->count == 3 && !ed.ui.preedit.length);
    ctrl(&ed, 34);
    type(&ed, "99\n");
    CHECK(bar->mode == GUI_LINE && strstr(ed.status->text, "1 to 3"));
    ctrl(&ed, 30);
    type(&ed, "2\n");
    CHECK(!bar->mode && ed.caret == 9 && gui_focused(&ed.ui) == ed.text);
    type(&ed, "\n");
    ed.ui.paste_target = (int)(ed.text - ed.ui.widgets);
    editor_paste(&ed, "x\ny\r\n", 5);
    editor_save(&ed);
    CHECK(
        fs.length == ed.length && document_is(&ed, "Cat 猫\r\n\r\nx\r\ny\r\n猫猫\r\n")
        && !memcmp(ed.data, fs.data, fs.length)
    );
    ctrl(&ed, 35);
    editor_press(&ed, 15, 0);
    ctrl(&ed, 30);
    editor_press(&ed, 14, 0);
    editor_button(&ed, bar->all);
    CHECK(document_is(&ed, "Cat \r\n\r\nx\r\ny\r\n\r\n"));
    editor_undo(&ed);
    CHECK(!ed.dirty && ed.length == fs.length && !memcmp(ed.data, fs.data, ed.length));
    editor_press(&ed, 1, 0);
    strcpy(fs.data, "a\r\nb\nc");
    fs.length = strlen(fs.data);
    editor_open(&ed, "note");
    CHECK(ed.mixed && strstr(ed.status->text, "Mixed"));
    ctrl(&ed, 34);
    type(&ed, "2");
    editor_button(&ed, bar->go);
    CHECK(ed.caret == 3);
    editor_text_edit(&ed, &(gui_text_edit){.before = 1, .commit = "!", .commit_length = 1, .preedit = ""});
    CHECK(document_is(&ed, "a!b\nc"));
    editor_undo(&ed);
    CHECK(document_is(&ed, "a\r\nb\nc"));
    editor_free(&ed);
}

static void test_full_find(gui_fontset* fonts)
{
    static editor ed;
    editor_io io = {.load = full_load, .save = full_save};
    CHECK(!editor_init(&ed, fonts, NULL, &io, 560, 432));
    editor_open(&ed, "full");
    ctrl(&ed, 35);
    type(&ed, "a");
    CHECK(ed.find.count == EDITOR_MAX_DOCUMENT);
    editor_press(&ed, 28, GUI_MOD_SHIFT);
    CHECK(ed.caret == ed.length && ed.view_start > ed.length - 32);
    uint32_t* pixels = calloc(560 * 432, 4);
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 560, 432, 560);
    editor_draw(&ed, &canvas);
    free(pixels);
    editor_press(&ed, 15, 0);
    type(&ed, "bb");
    editor_press(&ed, 28, GUI_MOD_CTRL);
    CHECK(!ed.dirty && !ed.change_at && strstr(ed.status->text, "too large"));
    editor_press(&ed, 14, 0);
    editor_press(&ed, 28, GUI_MOD_CTRL);
    CHECK(ed.length == EDITOR_MAX_DOCUMENT && !memchr(ed.data, 'a', ed.length) && ed.change_at == 1);
    editor_undo(&ed);
    CHECK(!ed.dirty && !memchr(ed.data, 'b', ed.length));
    char pattern[GUI_ENTRY_LIMIT + 1];
    memset(pattern, 'a', GUI_ENTRY_LIMIT);
    pattern[GUI_ENTRY_LIMIT - 1] = 'b';
    pattern[GUI_ENTRY_LIMIT] = 0;
    ctrl(&ed, 33);
    editor_text_edit(&ed, &(gui_text_edit){.commit = pattern, .commit_length = GUI_ENTRY_LIMIT, .preedit = ""});
    CHECK(!ed.find.count && ed.find.pattern.length == GUI_ENTRY_LIMIT);
    if (ed.refused[0])
    {
        editor_press(&ed, 1, 0);
    }
    editor_press(&ed, 1, 0);
    ctrl(&ed, 30);
    char* lines = malloc(EDITOR_MAX_DOCUMENT);
    memset(lines, '\n', EDITOR_MAX_DOCUMENT);
    ed.ui.paste_target = (int)(ed.text - ed.ui.widgets);
    editor_paste(&ed, lines, EDITOR_MAX_DOCUMENT);
    CHECK(ed.length == EDITOR_MAX_DOCUMENT && !memcmp(ed.data, lines, ed.length));
    free(lines);
    ctrl(&ed, 34);
    type(&ed, "10485761\n");
    CHECK(ed.caret == EDITOR_MAX_DOCUMENT && ed.text->offset > 0 && !ed.find.mode);
    editor_free(&ed);
}

static void test_log_find(gui_fontset* fonts)
{
    static logs_app app;
    struct fake_logs fake = {.path = "/var/log/system.log", .data = "Error 你好\ninfo\nerror 中中\n"};
    logs_io io = {.size = fake_size, .read = fake_read, .context = &fake};
    CHECK(!logs_init(&app, fonts, NULL, &io, 600, 420));
    logs_select(&app, 1);
    gui_key key;
    gui_key_translate(38, GUI_MOD_CTRL, 1, &key);
    logs_key(&app, &key);
    logs_text_edit(&app, &(gui_text_edit){.commit = "error", .commit_length = 5, .preedit = ""});
    CHECK(app.follow && app.shown == 2 && app.visible[1] == 2);
    gui_key_translate(33, GUI_MOD_CTRL, 1, &key);
    logs_key(&app, &key);
    app.ui.paste_target = app.ui.focus;
    logs_paste(&app, "中", 3);
    CHECK(app.find.count == 2 && app.shown == 2 && app.follow);
    gui_key_translate(28, 0, 1, &key);
    logs_key(&app, &key);
    CHECK(app.find.current == 1);
    strcat(fake.data, "error 中\n");
    logs_tick(&app);
    CHECK(app.find.count == 3 && app.shown == 3 && app.line_count == 4 && app.find.current == 2);
    /* Following stops at a match the user stepped back to, also when the
     * lines before it go. */
    logs_key(&app, &key);
    gui_key previous;
    gui_key_translate(28, GUI_MOD_SHIFT, 1, &previous);
    logs_key(&app, &previous);
    logs_key(&app, &previous);
    CHECK(app.find.current == 1);
    strcat(fake.data, "error 中!\n");
    logs_tick(&app);
    CHECK(app.find.count == 4 && app.find.current == 1);
    strcpy(fake.data, "error 中中\nerror 中\nerror 中!\nerror 中?\n");
    logs_tick(&app);
    CHECK(app.find.count == 5 && app.find.current == 1);
    strcpy(fake.data, "Error 你好\ninfo\nerror 中中\nerror 中\n");
    logs_select(&app, 1);
    gui_widget* button = app.find.match_case;
    logs_pointer_button(&app, button->x + 3, button->y + 4, 0x110, 1);
    logs_pointer_button(&app, button->x + 3, button->y + 4, 0x110, 0);
    CHECK(app.shown == 2 && app.visible[0] == 2 && app.find.count == 3);
    gui_key_translate(1, 0, 1, &key);
    logs_key(&app, &key);
    CHECK(!app.find.mode && app.shown == 4 && app.follow);
    gui_key_translate(38, GUI_MOD_CTRL, 1, &key);
    logs_key(&app, &key);
    logs_text_edit(&app, &(gui_text_edit){.commit = "absent", .commit_length = 6, .preedit = ""});
    CHECK(!app.shown && app.text->empty_text && strstr(app.text->empty_text, "Esc"));
    gui_key_translate(1, 0, 1, &key);
    logs_key(&app, &key);
    CHECK(app.shown == 4 && !app.text->empty_text);
    fake.data[0] = 0;
    logs_select(&app, 1);
    CHECK(!app.shown && app.text->empty_text && strstr(app.text->empty_text, "Ctrl+R"));
    logs_free(&app);
}

static void test_term_find(gui_fontset* mono)
{
    vt term;
    CHECK(!vt_init(&term, 5, 3));
    term_view view;
    term_view_init(&view, NULL, mono, 5, 3);
    term_select selection = {0};
    int back = 0;
    term_search search;
    CHECK(!term_search_init(&search, &view, &term, &selection, &back));
    feed(
        &term,
        "abcD界\xcc\x81"
        "e\r\nd\r\n界\xcc\x81"
        "e\r\nend"
    );
    gui_find_show(&search.bar, GUI_FIND);
    gui_set_text(
        search.bar.query,
        "d界\xcc\x81"
        "e"
    );
    gui_find_sync(&search.bar);
    CHECK(
        search.bar.count == 1 && back && selection.from.line == 0 && selection.from.col == 3 && selection.to.line == 1
        && selection.to.col == 3
    );
    size_t length;
    char* text = term_select_text(&selection, &term, &length);
    CHECK(
        text
        && !strcmp(
            text,
            "D界\xcc\x81"
            "e"
        )
    );
    free(text);
    back = 0; /* Scrolled away: output brings the match up again, not the view. */
    term_search_refresh(&search);
    CHECK(search.bar.count == 1 && !term_select_empty(&selection) && !back);
    for (int i = 0; i < VT_SCROLLBACK; ++i)
    {
        feed(&term, "\r\nnew");
    }
    term_search_refresh(&search);
    CHECK(!search.bar.count && term_select_empty(&selection));
    term_search_free(&search);
    vt_free(&term);
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        fprintf(stderr, "usage: unit_tests FONT_DIR NAMES_TSV|--text\n");
        return 2;
    }
    gui_fontset *ui = gui_open_ui_fonts(argv[1], 15), *mono = gui_open_mono_fonts(argv[1], 14);
    if (!ui || !mono)
    {
        fprintf(stderr, "unit_tests: fonts: %s\n", strerror(errno));
        return 2;
    }
    setenv("OKGUI_TRACE", "0", 1);
    int evaluated = 0;
    gui_report("unexpected report %d", ++evaluated);
    CHECK(!evaluated && !gui_reporting());
    CHECK(gui_frame_digest(NULL, 0) == 0);
    if (!strcmp(argv[2], "--text"))
    {
        test_graphemes();
        test_grapheme_grid();
        test_grapheme_draw(ui, mono);
        test_edit_helpers();
        test_entry_selection(ui);
        test_text(ui, mono);
        test_vt_wide();
        test_terminal_select();
        test_editor_selection(ui);
        test_text_input(ui);
        test_find();
        test_term_find(mono);
        test_files(ui);
        gui_fontset_close(ui);
        gui_fontset_close(mono);
        printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    test_lazy_faces(ui);
    test_utf8();
    test_vt_basic();
    test_vt_scroll();
    test_vt_wide();
    test_keys();
    test_widgets(ui);
    test_edit_helpers();
    test_graphemes();
    test_grapheme_grid();
    test_grapheme_draw(ui, mono);
    test_find();
    test_editor_encodings(ui);
    test_editor_blocks(ui);
    test_editor_words(ui);
    test_editor_wrap(ui);
    test_editor_find(ui);
    test_full_find(ui);
    test_log_find(ui);
    test_term_find(mono);
    test_entry_selection(ui);
    test_long_line(argv[1]);
    test_text(ui, mono);
    test_terminal_view(ui, mono);
    test_terminal_select();
    test_damage(ui, mono, argv[1]);
    test_failed_open(ui);
    test_save_status(ui);
    test_editor(ui);
    test_editor_selection(ui);
    test_editor_drag(ui);
    test_text_input(ui);
    test_files(ui);
    test_logs(ui);
    test_pending_files(ui);
    test_close_during_write(ui);
    test_save_model(ui);
    test_loading_model(ui);
    test_kept_text(ui);
    test_queued_save(ui);
    test_operation_order(ui);
    test_input_during_open(ui);
    test_foreground(ui);
    test_missing_log(ui);
    test_tasks_text();
    test_tasks(ui);
    test_samples(ui, argv[1]);
    test_names(argv[2]);
    test_theme(ui, argv[1]);
    test_languages(ui, argv[1]);
    test_prefs(ui);
    test_prefs_title(ui, argv[1]);
    gui_fontset_close(ui);
    gui_fontset_close(mono);
    printf("desktop unit tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
