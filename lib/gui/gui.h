/*
 * okgui: the WT3.3 desktop toolkit (docs/DESKTOP_APPS.md).
 *
 * A small C11 library for the desktop applications:
 *
 *   canvas.c   XRGB8888 canvases, fills, frames and the frame digest
 *   utf8.c     UTF-8, grapheme boundaries and terminal cell widths
 *   text.c     fonts (FreeType), shaping with fallback (HarfBuzz), glyph cache
 *   edit.c     word boundaries, editing shortcuts, pasted text
 *   keymap.c   evdev key codes to key symbols and UTF-8 (US and UK ASCII layouts)
 *   widget.c   label, button, text entry, list, scroll view, menu, segmented
 *              toggle; focus and pointer routing
 *   chrome.c   the window's title bar, border and status bar (theme.h)
 *   shape.c    anti-aliased strokes, discs and ridges in integer arithmetic
 *   icons.c    the desktop's icons (written by tools/desktop/icons.py)
 *   wallpaper.c  the wallpapers and the seal
 *   secret.c   the text of a password field; repeat.c  key repeat
 *   window.c   the Wayland client: wl_shm buffers, xdg_toplevel, wl_seat,
 *              frame callbacks and a poll loop with application descriptors
 *   preedit.c  what an input method is composing, shown in the field
 *   textinput.c  the window's text input: zwp_text_input_v3
 *   clipboard.c  the window's clipboard: wl_data_device and its transfers
 *   shell.c    the shell's Wayland client: several ok_shell_v1 layer
 *              surfaces on one connection and the task list (shell.h)
 *
 * native/ replaces the Wayland client at build time for /dev/windows.
 * The hosted tests render the same widgets and grids headless.
 * Pixels are native-endian uint32 0x00RRGGBB values, the convention of wl_shm XRGB8888 in the compositor
 * (apps/compositor) and its clients.
 */
#ifndef OK_GUI_H
#define OK_GUI_H

#include "theme.h"

#include <errno.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* ---- canvas ------------------------------------------------------------ */

    typedef struct gui_rect
    {
        int x, y, width, height;
    } gui_rect;

    typedef struct gui_damage
    {
        int count;
        gui_rect rects[16];
    } gui_damage;

    void gui_damage_add(gui_damage* damage, int width, int height, gui_rect rect);

    typedef struct gui_canvas
    {
        uint32_t* pixels;
        int width, height;
        int stride;      /* in pixels */
        gui_rect bounds; /* painting limit, also after a widget resets its clip */
        /* Clip rectangle; every drawing call stays inside it. */
        int clip_x0, clip_y0, clip_x1, clip_y1;
        int contrast, reduced_motion;
    } gui_canvas;

    void gui_canvas_init(gui_canvas* canvas, uint32_t* pixels, int width, int height, int stride);

    /* Each backing buffer keeps the changes since it was last painted. */
    typedef struct gui_buffer_age
    {
        int valid;
        gui_damage missed;
    } gui_buffer_age;

    /* Repair one buffer after recording changes for all its peers. */
    void gui_paint_buffer(gui_canvas* canvas, gui_buffer_age* buffer, void (*draw)(void*, gui_canvas*), void* user);

    void gui_paint(
        gui_canvas* canvas,
        gui_buffer_age age[2],
        int slot,
        const gui_damage* changed,
        void (*draw)(void*, gui_canvas*),
        void* user
    );

    void gui_canvas_clip(gui_canvas* canvas, int x, int y, int width, int height);
    void gui_canvas_unclip(gui_canvas* canvas);
    void gui_fill(gui_canvas* canvas, int x, int y, int width, int height, uint32_t rgb);
    void gui_frame(gui_canvas* canvas, int x, int y, int width, int height, int thickness, uint32_t rgb);
    /* Blend `rgb` over the canvas with an 8-bit coverage mask at (x, y). */
    void gui_blend_mask(
        gui_canvas* canvas,
        int x,
        int y,
        const uint8_t* mask,
        int width,
        int height,
        int pitch,
        uint32_t rgb
    );
    /* 32-bit FNV-1a over every pixel masked to 0x00ffffff as four little-endian
     * bytes: apps/compositor/frame_digest.h, so the compositor's digest of the
     * window and the client's digest of its buffer are the same number. */
    uint32_t gui_canvas_digest(const gui_canvas* canvas);

    /* Rounded rectangles (flat, no coverage blending), a box (fill inside a
     * border of `thickness`), its hard offset shadow and a square-pen line. */
    void gui_fill_round(gui_canvas* canvas, int x, int y, int width, int height, int radius, uint32_t rgb);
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
    );
    void gui_box_shadow(gui_canvas* canvas, int x, int y, int width, int height, int radius, int offset, uint32_t rgb);
    void gui_line(gui_canvas* canvas, int x0, int y0, int x1, int y1, int thickness, uint32_t rgb);

/* ---- shapes (shape.c) -----------------------------------------------------
 * Coordinates and radii in 1/GUI_UNIT pixel, in canvas space. */
#define GUI_UNIT 64
#define GUI_MASK_MAX 512

    typedef struct gui_mask
    {
        int x, y, width, height; /* pixels */
        uint16_t* samples;       /* sixteen samples per pixel */
    } gui_mask;

    int gui_mask_init(gui_mask* mask, int x, int y, int width, int height);
    void gui_mask_free(gui_mask* mask);
    /* A stroke with round ends, or a disc; `set` 0 takes the disc out. */
    void gui_mask_segment(gui_mask* mask, int x0, int y0, int x1, int y1, int radius);
    void gui_mask_disc(gui_mask* mask, int x, int y, int radius, int set);
    void gui_mask_paint(gui_canvas* canvas, const gui_mask* mask, uint32_t rgb);
    void gui_disc(gui_canvas* canvas, int x, int y, int radius, uint32_t rgb);
    /* Everything below the polyline `points` (x increasing), given in a design
     * space of unit_width x unit_height stretched to the canvas. */
    void gui_ridge(
        gui_canvas* canvas,
        const int (*points)[2],
        int count,
        int unit_width,
        int unit_height,
        uint32_t rgb
    );

    /* An icon by name ("terminal", "shutdown", ...), -1: none (drawn as "app"). */
    int gui_icon_find(const char* name);
    /* The bare strokes in a square of `size` pixels, or on a paper tile. */
    void gui_icon_draw(gui_canvas* canvas, int icon, int x, int y, int size, uint32_t ink, uint32_t mark);
    void gui_icon_tile(gui_canvas* canvas, int icon, int x, int y, int size);

    /* Visual tokens: 朱印夜墨 (theme.h, docs/design/ART_DIRECTION.md). The roles
     * the widgets use, mapped onto the shared tokens. */
    enum
    {
        GUI_CANVAS_BG = OK_THEME_PAPER,  /* window body */
        GUI_SURFACE = OK_THEME_PAPER_HI, /* text areas, inputs, lists */
        GUI_TEXT = OK_THEME_TEXT,
        GUI_TEXT_SECONDARY = OK_THEME_MUTED,
        GUI_ACCENT = OK_THEME_CINNABAR,  /* focus, caret, primary */
        GUI_SELECTED_BG = OK_THEME_AGED, /* selection without focus */
        GUI_BORDER = OK_THEME_INK,       /* control borders */
        GUI_SEPARATOR = OK_THEME_AGED_LINE,
    };

    /* ---- UTF-8 and cell widths ---------------------------------------------- */

#define GUI_REPLACEMENT 0xfffdu

    /* Incremental decoder: feed bytes; returns 1 with *codepoint set when a
     * scalar value completes, 0 while incomplete. Malformed input yields
     * U+FFFD per maximal subpart (Unicode 15, 3.9) and resynchronises. */
    typedef struct gui_utf8
    {
        uint32_t value;
        uint8_t need, seen, lower, upper;
    } gui_utf8;

    void gui_utf8_reset(gui_utf8* state);
    /* Returns the number of code points produced into out[0..1] (0, 1 or 2: a
     * malformed sequence interrupted by a new lead byte yields U+FFFD and the
     * byte is reconsidered). */
    int gui_utf8_feed(gui_utf8* state, uint8_t byte, uint32_t out[2]);
    /* Decode one scalar from s[0..length); returns bytes consumed (>= 1). */
    size_t gui_utf8_next(const char* s, size_t length, uint32_t* codepoint);
    /* Encode; returns 1..4 bytes written (out must hold 4). */
    int gui_utf8_encode(uint32_t codepoint, char out[4]);
    /* Terminal cells from libc wcwidth, including -1 for nonprintable characters. */
    int gui_wcwidth(uint32_t codepoint);

    /* Clusters: what a user sees as one character (a letter with its marks, a
     * joined emoji, a flag). The caret, selections and deletion move by them.
     * floor and ceil include the offset itself when it is a boundary. */
    /* Start at zero. Each scalar updates the state and returns 1 for a new cluster. */
    int gui_grapheme_feed(uint16_t* state, uint32_t codepoint);
    int gui_pictographic(uint32_t codepoint);
    size_t gui_cluster_ceil(const char* text, size_t length, size_t offset);
    size_t gui_cluster_next(const char* text, size_t length, size_t offset);
    size_t gui_cluster_floor(const char* text, size_t length, size_t offset);
    size_t gui_cluster_previous(const char* text, size_t length, size_t offset);
    /* The word a double click at `offset` selects: a run of one class (letters
     * and digits, ideographs, kana, punctuation, blanks) within its line. */
    void gui_word_at(const char* text, size_t length, size_t offset, size_t* from, size_t* to);
    int gui_same_word(uint32_t first, uint32_t second);
    /* Text from outside made fit for a document, malloc'd and NUL-terminated:
     * valid UTF-8 (U+FFFD for the rest), LF line ends, no controls but tab;
     * with `single_line` line ends and tabs become blanks. */
    char* gui_clean_text(const char* text, size_t length, int single_line, size_t* out_length);

    /* ---- fonts and text ----------------------------------------------------- */

    typedef struct gui_fontset gui_fontset;

    /* Load OpenType files in fallback order. Faces open on demand.
     * `pixel_size` is the em size in pixels. Returns NULL and sets errno. */
    gui_fontset* gui_fontset_open(const char* const* paths, int count, int pixel_size);
    /* The same from memory blobs the caller keeps alive (hosted tests). */
    gui_fontset* gui_fontset_open_memory(
        const unsigned char* const* data,
        const size_t* sizes,
        int count,
        int pixel_size
    );
    void gui_fontset_close(gui_fontset* fonts);
    int gui_fontset_ascent(const gui_fontset* fonts);  /* pixels above the baseline */
    int gui_fontset_descent(const gui_fontset* fonts); /* pixels below the baseline */
    int gui_fontset_line_height(const gui_fontset* fonts);
    /* Advance of a code point at its nominal glyph, in pixels (rounded). */
    int gui_fontset_advance(gui_fontset* fonts, uint32_t codepoint);
    /* Which font of the set covers the code point (-1: none, drawn as a box). */
    int gui_fontset_cover(gui_fontset* fonts, uint32_t codepoint);
    /* Faces initialized so far for coverage and rasterization. */
    void gui_fontset_faces(const gui_fontset* fonts, unsigned* shaping, unsigned* raster);
    /* Glyph cache statistics. */
    void gui_fontset_stats(const gui_fontset* fonts, unsigned* glyphs, unsigned* misses);

/* The distribution's font set (tools/build_desktop.py stages the subsets):
 * the UI face, then the monospaced CJK face as its fallback; the terminal
 * uses the reverse order. Names stay within the kernel's 31-byte
 * path component limit. */
#define GUI_FONT_DIR "/usr/share/fonts/okgui"
#define GUI_FONT_UI "NotoSans-Regular-subset.ttf"
#define GUI_FONT_MONO "NotoSansMonoCJKsc-subset.otf"
    gui_fontset* gui_open_ui_fonts(const char* directory, int pixel_size);
    gui_fontset* gui_open_mono_fonts(const char* directory, int pixel_size);
    /* The UI faces emboldened (titles, primary buttons): FreeType outline
     * emboldening, since no bold or serif face ships. */
    gui_fontset* gui_open_bold_fonts(const char* directory, int pixel_size);
    /* The same faces read once for several sizes; the sets borrow the data, so
     * free it after closing them. */
    typedef struct gui_font_data gui_font_data;

    enum gui_face
    {
        GUI_FACE_UI,
        GUI_FACE_BOLD,
        GUI_FACE_MONO
    };

    gui_font_data* gui_font_data_load(const char* directory);
    void gui_font_data_free(gui_font_data* data);
    gui_fontset* gui_font_data_open(const gui_font_data* data, enum gui_face face, int pixel_size);
    int gui_fontset_size(const gui_fontset* fonts); /* the em size in pixels */
    /* Emboldening strength in 26.6 pixels (0: none); flushes the glyph cache. */
    void gui_fontset_set_embolden(gui_fontset* fonts, int strength);

    /* Shaped text: a UTF-8 string split into runs by font coverage, each run
     * shaped by HarfBuzz. Positions are in 26.6 fixed point from the origin. */
    typedef struct gui_glyph
    {
        uint16_t font;
        uint16_t rtl;
        uint32_t id;
        int64_t x;        /* pen position + horizontal offset, 26.6 */
        int64_t pen;      /* pen position before the glyph, 26.6 */
        int32_t y;        /* vertical offset, 26.6 */
        uint32_t cluster; /* byte offset of the cluster in the string */
    } gui_glyph;

    typedef struct gui_shaped
    {
        gui_glyph* glyphs;
        size_t count, capacity;
        int64_t width; /* total advance, 26.6 */
    } gui_shaped;

    int gui_shape(gui_fontset* fonts, const char* utf8, size_t length, gui_shaped* out);
    void gui_shaped_free(gui_shaped* shaped);
    /* Pixel width of a shaped string (rounded up). */
    int gui_text_width(gui_fontset* fonts, const char* utf8, size_t length);
    /* Draw shaped text with its baseline at y; returns the pen advance in
     * pixels. */
    int gui_draw_text(
        gui_canvas* canvas,
        gui_fontset* fonts,
        int x,
        int baseline,
        const char* utf8,
        size_t length,
        uint32_t rgb
    );
    /* X position (pixels from the string start) of the caret before byte
     * offset `offset`, using cluster boundaries. */
    int gui_text_caret_x(gui_fontset* fonts, const char* utf8, size_t length, size_t offset);
    /* Byte offset of the cluster boundary nearest to pixel x. */
    size_t gui_text_offset_at(gui_fontset* fonts, const char* utf8, size_t length, int x);
    /* Nearest visual stop in direction -1 or +1. Pass a distinct anchor
     * to collapse a selection to the edge on that side. */
    size_t gui_text_step(gui_fontset* fonts, const char* text, size_t length, size_t caret, size_t anchor, int step);
    /* One ink per UTF-8 byte. Clusters take the ink of their first byte. */
    void gui_draw_colored_text(
        gui_canvas* canvas,
        gui_fontset* fonts,
        int x,
        int baseline,
        int top,
        int height,
        const char* utf8,
        size_t length,
        size_t from,
        size_t to,
        int focused,
        int newline,
        const uint32_t* inks
    );
    void gui_draw_selected_text(
        gui_canvas* canvas,
        gui_fontset* fonts,
        int x,
        int baseline,
        int top,
        int height,
        const char* utf8,
        size_t length,
        size_t from,
        size_t to,
        int focused,
        int newline
    );
    /* Draw one code point's nominal glyph (HarfBuzz cmap lookup, no shaping)
     * centred in a box of `box_width` pixels; for terminal cells. */
    void gui_draw_codepoint(
        gui_canvas* canvas,
        gui_fontset* fonts,
        int x,
        int baseline,
        int box_width,
        uint32_t codepoint,
        uint32_t rgb
    );

    /* ---- keys ---------------------------------------------------------------- */

    enum gui_keysym
    {
        GUI_KEY_NONE = 0,
        GUI_KEY_CHAR, /* utf8 holds the text */
        GUI_KEY_ENTER,
        GUI_KEY_BACKSPACE,
        GUI_KEY_TAB,
        GUI_KEY_ESCAPE,
        GUI_KEY_LEFT,
        GUI_KEY_RIGHT,
        GUI_KEY_UP,
        GUI_KEY_DOWN,
        GUI_KEY_HOME,
        GUI_KEY_END,
        GUI_KEY_PAGE_UP,
        GUI_KEY_PAGE_DOWN,
        GUI_KEY_INSERT,
        GUI_KEY_DELETE,
        GUI_KEY_F1,
        GUI_KEY_F2,
        GUI_KEY_F3,
        GUI_KEY_F4,
        GUI_KEY_F5,
        GUI_KEY_F6,
        GUI_KEY_F7,
        GUI_KEY_F8,
        GUI_KEY_F9,
        GUI_KEY_F10,
        GUI_KEY_F11,
        GUI_KEY_F12,
        GUI_KEY_MODIFIER, /* shift, control, alt, caps lock themselves */
    };

    enum
    {
        GUI_MOD_SHIFT = 1u,
        GUI_MOD_CAPS = 2u,
        GUI_MOD_CTRL = 4u,
        GUI_MOD_ALT = 8u,
        GUI_MOD_SUPER = 16u,
    };

    typedef struct gui_key
    {
        uint32_t code; /* evdev key code */
        uint32_t mods; /* GUI_MOD_* at the time of the press */
        int sym;       /* enum gui_keysym */
        char utf8[8];  /* NUL-terminated text for GUI_KEY_CHAR */
        int pressed;   /* 0 released, 1 pressed, 2 repeated (as evdev) */
    } gui_key;

    /* Translate an evdev key code with the built-in US layout. `mods` is the
     * XKB default modifier mask the compositor sends (shift 1, lock 2, control
     * 4, mod1 8). */
    void gui_key_translate(uint32_t code, uint32_t mods, int pressed, gui_key* out);
    /* Track modifiers from key events when the compositor sends no modifier
     * event for them; returns the updated mask. */
    uint32_t gui_key_track_mods(uint32_t mods, uint32_t code, int pressed);

    /* Prefix navigation is event based so replay needs no clock. */
    typedef struct gui_prefix
    {
        char text[64];
    } gui_prefix;

    typedef const char* (*gui_row_name)(void* context, int row);
    int gui_prefix_key(
        gui_prefix* prefix,
        const gui_key* key,
        int selected,
        int count,
        gui_row_name name,
        void* context
    );

    typedef struct gui_ui gui_ui;

    /* Key repeat (repeat.c): times are monotonic milliseconds. */
    typedef struct gui_repeat
    {
        int qwertz, wheel;
        int rate, delay; /* per second, ms: wl_keyboard.repeat_info */
        int held;
        uint32_t code;
        uint64_t due;
        unsigned field;
        int menu;
    } gui_repeat;

    void gui_repeat_configure(gui_repeat* repeat, int rate, int delay);
    void gui_repeat_key(gui_repeat* repeat, const gui_key* key, uint64_t now);
    void gui_repeat_input(gui_repeat* repeat, const gui_ui* ui, const gui_key* key, uint64_t now);
    void gui_repeat_sync(gui_repeat* repeat, const gui_ui* ui);
    void gui_repeat_stop(gui_repeat* repeat);
    /* The wait for the next repetition, -1: none. */
    int gui_repeat_timeout(const gui_repeat* repeat, uint64_t now);
    /* 1 and the repeated press in *key when it is due. */
    int gui_repeat_fire(gui_repeat* repeat, uint32_t mods, uint64_t now, gui_key* key);

/* Secrets (secret.c). */
#define GUI_SECRET_MAX 128u

    typedef struct gui_secret
    {
        char bytes[GUI_SECRET_MAX];
        size_t length, overflow;
    } gui_secret;

    void gui_wipe(void* data, size_t length); /* clear; never optimised away */
    void gui_secret_clear(gui_secret* secret);
    int gui_secret_equal(const gui_secret* a, const gui_secret* b);
    int gui_secret_key(gui_secret* secret, const gui_key* key);

    /* The editing shortcuts every text field shares: Ctrl+A/C/X/V/Z/Y,
     * Ctrl+Shift+Z, Ctrl+Insert, Shift+Insert, Shift+Delete. */
    enum gui_edit
    {
        GUI_EDIT_NONE,
        GUI_EDIT_ALL,
        GUI_EDIT_COPY,
        GUI_EDIT_CUT,
        GUI_EDIT_PASTE,
        GUI_EDIT_UNDO,
        GUI_EDIT_REDO
    };

    int gui_edit_command(const gui_key* key);

    /* ---- input methods (preedit.c, textinput.c) ------------------------------ */

    /* What an input method does to the focused field, in this order: the old
     * preedit goes, `before` and `after` bytes around the caret are deleted,
     * `commit` is inserted, `preedit` is shown at the caret with its own caret
     * at `begin` (-1: hidden). */
    typedef struct gui_text_edit
    {
        const char *commit, *preedit; /* "" for none */
        size_t commit_length, preedit_length;
        int begin, end;
        unsigned before, after;
        int refused; /* text was lost for want of memory: nothing else is in this edit */
        int* applied;
        int prepared; /* validated and reserved by gui_ui_text_reserve */
    } gui_text_edit;

    /* What it may know of the field: the text (NULL: not told) with the caret
     * and the selection's other end, and the caret's place in the window. The
     * place is the preedit's start, so that a candidate window stays put. */
    typedef struct gui_text_state
    {
        const char* text;
        size_t length, caret, mark;
        int x, y, width, height;
        int terminal;   /* a terminal: no prose */
        unsigned field; /* a new number: another field, or this one started over */
    } gui_text_state;

    typedef struct gui_preedit
    {
        char text[512];
        size_t length;
        int begin, end;
        int dark;
    } gui_preedit;

    void gui_preedit_set(gui_preedit* preedit, const gui_text_edit* edit);
    /* The line shown: `text` with the preedit at `caret`; malloc'd. */
    char* gui_preedit_splice(const gui_preedit* preedit, const char* text, size_t length, size_t caret);
    /* Underlines the preedit in that line, drawn at `x`; returns the x of the
     * caret in the line, -1: hidden. */
    int gui_preedit_draw(
        const gui_preedit* preedit,
        gui_canvas* canvas,
        gui_fontset* fonts,
        int x,
        int top,
        int height,
        const char* joined,
        size_t length,
        size_t caret
    );

    /* ---- widgets ------------------------------------------------------------ */

    enum gui_widget_kind
    {
        GUI_LABEL,
        GUI_BUTTON,
        GUI_ENTRY,
        GUI_LIST,
        GUI_SCROLL,
        GUI_MENU,
        GUI_SEGMENTED, /* a segmented toggle: items, one selected */
        GUI_SECRET,    /* a password field: dots, no selection, no input method */
    };

    typedef struct gui_widget gui_widget;

    typedef void (*gui_action)(gui_widget* widget, int index, void* user);

    /* The clipboard as the widgets use it (gui_window_clipboard connects a
     * window's; NULL functions: none). copy returns 0 on success, -1 on failure.
     * paste() only asks: the text arrives later
     * through gui_ui_paste, in the widget that asked. */
    typedef struct gui_clipboard
    {
        int (*copy)(void* context, const char* text, size_t length);
        void (*paste)(void* context);
        void* context;
    } gui_clipboard;

/* The longest text a GUI_ENTRY takes, in bytes. */
#define GUI_ENTRY_LIMIT 4096

    struct gui_widget
    {
        enum gui_widget_kind kind;
        int x, y, width, height;
        int focusable, visible;
        gui_ui* ui;
        gui_action action; /* button press, entry Enter, list activate, menu item */
        void* user;
        char* text; /* label/button caption; entry contents (UTF-8) */
        size_t length, capacity;
        size_t caret; /* entry: byte offset */
        size_t mark;  /* entry: the selection's other end, when `marked` */
        int marked;
        int scroll_x; /* entry: horizontal scroll in pixels */
        /* list and menu */
        const char* empty_text; /* borrowed, never a selectable row */
        char** items;
        int item_count, item_capacity, selected, top;
        int pressed;
        int primary;          /* button: the primary action (cinnabar) */
        int dark;             /* button: on ink (dai, paper text) */
        int ink;              /* scroll view: the content is drawn on ink */
        int icon;             /* button: an icon before the caption (its index + 1), 0: none */
        int disabled;         /* drawn muted, takes no input */
        gui_secret* password; /* password field: the caller's storage */
        /* scroll view: content height and offset; the child draws through
         * `draw_content` in content coordinates. */
        int content_height, offset;
        void (*draw_content)(gui_widget* scroll, gui_canvas* canvas, int origin_x, int origin_y, void* user);
        /* scroll view: keys for the content (same result as gui_ui_key) and a
         * click at content coordinates. */
        int (*content_key)(gui_widget* scroll, const gui_key* key, void* user);
        void (*content_click)(gui_widget* scroll, int x, int y, void* user);
        /* scroll view: the pointer moved with the button held since a click
         * (`clicks` counts the press: 2 for a double click), also outside it. */
        void (*content_drag)(gui_widget* scroll, int x, int y, void* user);
        int clicks;
        /* scroll view: pasted text, as it came (gui_clean_text it). */
        void (*content_paste)(gui_widget* scroll, const char* text, size_t length, void* user);
        /* scroll view: its text for an input method, the caret in content
         * coordinates, and an edit (the ui keeps the preedit). */
        void (*content_text_state)(gui_widget* scroll, gui_text_state* out, void* user);
        int (*content_text_edit)(gui_widget* scroll, const gui_text_edit* edit, void* user, int reserve_only);
        /* menu: the button that opens it */
        gui_widget* anchor;
        int hidden_rows;
        gui_row_name row_name; /* optional visible-to-source mapping */
        void (*draw_row)(gui_widget*, gui_canvas*, int item, int y, int baseline, uint32_t colour);
        void (*paint)(gui_widget*, gui_canvas*, int focused);
    };

#define GUI_MAX_WIDGETS 48

    struct gui_ui
    {
        gui_fontset* fonts;
        gui_fontset* bold; /* optional: primary buttons, the selected segment */
        gui_widget widgets[GUI_MAX_WIDGETS];
        int count;
        int focus; /* index or -1 */
        gui_prefix prefix;
        int menu_open;                  /* index of the open menu or -1 */
        int menu_managed, menu_pending; /* wait for the window to accept the opening picture */
        int menu_popup;                 /* drawn in a separate native window */
        int dirty;
        int pointer_x, pointer_y;
        gui_clipboard clipboard;
        int drag;            /* index of the widget a held button selects in, or -1 */
        int paste_target;    /* index of the widget that asked for the clipboard, or -1 */
        gui_preedit preedit; /* of the focused field */
        unsigned text_field; /* gui_text_state.field */
        gui_widget* reserved;
        size_t reserved_from, reserved_to, reserved_length;
        unsigned revision, reserved_revision;
        int dark, reduced_motion, rtl;
    };

    void gui_ui_init(gui_ui* ui, gui_fontset* fonts);
    void gui_ui_free(gui_ui* ui);
    gui_widget* gui_label(gui_ui* ui, int x, int y, int width, int height, const char* text);
    gui_widget* gui_button(
        gui_ui* ui,
        int x,
        int y,
        int width,
        int height,
        const char* text,
        gui_action action,
        void* user
    );
    gui_widget* gui_entry(
        gui_ui* ui,
        int x,
        int y,
        int width,
        int height,
        const char* text,
        gui_action action,
        void* user
    );
    /* A password field over the caller's `secret`; Enter calls the action. */
    gui_widget* gui_secret_field(
        gui_ui* ui,
        int x,
        int y,
        int width,
        int height,
        gui_secret* secret,
        gui_action action,
        void* user
    );
    gui_widget* gui_list(gui_ui* ui, int x, int y, int width, int height, gui_action action, void* user);
    gui_widget* gui_scroll(
        gui_ui* ui,
        int x,
        int y,
        int width,
        int height,
        void (*draw_content)(gui_widget*, gui_canvas*, int, int, void*),
        void* user
    );
    /* A segmented toggle (add items with gui_list_add; `selected` is the
     * choice): Left/Right or a click choose and call the action at once. */
    gui_widget* gui_segmented(gui_ui* ui, int x, int y, int width, int height, gui_action action, void* user);
    /* A menu drawn inside the window below its anchor button (the compositor
     * refuses xdg_popup); the anchor opens and closes it. */
    gui_widget* gui_menu(gui_ui* ui, gui_widget* anchor, gui_action action, void* user);

    int gui_set_text(gui_widget* widget, const char* text);
    int gui_list_add(gui_widget* widget, const char* text);
    int gui_row_height(gui_ui* ui); /* of a list; its box is 4 px higher than its rows */
    void gui_list_clear(gui_widget* widget);
    /* Restore the nearest row and keep it in view after replacing list contents. */
    void gui_list_restore(gui_widget* list, int row, int top);
    void gui_focus(gui_ui* ui, gui_widget* widget);
    gui_widget* gui_focused(gui_ui* ui);
    void gui_scroll_to(gui_widget* scroll, int offset);
    /* Open or close a menu as its anchor button would. */
    void gui_menu_toggle(gui_ui* ui, gui_widget* menu);

    void gui_ui_draw(gui_ui* ui, gui_canvas* canvas);
    void gui_ui_draw_menu(gui_ui* ui, gui_canvas* canvas);
    /* Cycle through answers in visual order starting with the safe answer. */
    void gui_answer_key(gui_ui* ui, const gui_key* key, gui_widget* const* answers, int count);
    /* Returns 0 for an unused key, 1 when consumed, -1 for a failed copy or cut.
     * Tab and Shift+Tab move the focus. */
    int gui_ui_key(gui_ui* ui, const gui_key* key);
    /* Pointer: motion, button (BTN_LEFT 0x110) and wheel (positive: down).
     * `pressed` is 0 for a release, else the click count (1, 2 for a double
     * click, 3 for a triple one). Motion matters only while a button that began
     * in a text selects: gui_ui_pointer_motion then returns 1. */
    int gui_ui_pointer_motion(gui_ui* ui, int x, int y);
    int gui_ui_pointer_button(gui_ui* ui, int x, int y, uint32_t button, int pressed);
    /* End a grab without a click, even over the pressed button. */
    void gui_ui_pointer_cancel(gui_ui* ui);
    int gui_ui_wheel(gui_ui* ui, int x, int y, int steps);
    /* The clipboard's text for the widget that asked for it. */
    int gui_ui_paste(gui_ui* ui, const char* text, size_t length);
    /* The focused field for an input method: 0 when none takes text (a password
     * field never does), and an edit for it. Reset drops the preedit and starts
     * the field over. */
    int gui_ui_text_state(gui_ui* ui, gui_text_state* out);
    void gui_ui_text_cancel(gui_ui* ui);
    int gui_ui_text_reserve(gui_ui* ui, const gui_text_edit* edit);
    int gui_ui_text_edit(gui_ui* ui, const gui_text_edit* edit);
    void gui_ui_text_reset(gui_ui* ui);
    /* An entry's selected bytes (from == to: none). */
    void gui_entry_selection(const gui_widget* entry, size_t* from, size_t* to);

/* ---- window chrome (chrome.c, theme.h) ----------------------------------- */

/* The client-drawn title bar, border and status bar. The content area of a
 * window of WxH is (GUI_CONTENT_X, GUI_CONTENT_Y) to (W - GUI_CONTENT_X,
 * H - GUI_CONTENT_X), less the status bar when there is one. */
#define GUI_CONTENT_X OK_THEME_BORDER_WINDOW
#ifdef OK_GUI_SERVER_FRAME
#define GUI_CONTENT_Y 0
#else
#define GUI_CONTENT_Y OK_THEME_TITLE_HEIGHT
#endif

    typedef struct gui_window gui_window;

    typedef struct gui_chrome
    {
        gui_font_data* data;
        gui_fontset* content;
        gui_fontset* title;  /* bold UI faces, OK_THEME_FONT_TITLE */
        gui_fontset* status; /* UI faces, OK_THEME_FONT_STATUS */
        char name[128];      /* the display name */
        gui_window* window;  /* server frame with a document title */
        int focused;         /* the keyboard focus: cinnabar line, aged bar */
    } gui_chrome;

    enum
    {
        GUI_CHROME_NONE,
        GUI_CHROME_TITLE,
        GUI_CHROME_MINIMIZE,
        GUI_CHROME_CLOSE
    };

    int gui_chrome_open(gui_chrome* chrome, const char* font_dir, const char* name);
    /* All three sets, including the returned content fonts, belong to the chrome. */
    gui_fontset* gui_chrome_open_app(
        gui_chrome* chrome,
        const char* font_dir,
        const char* name,
        enum gui_face face,
        int size
    );
    void gui_chrome_close(gui_chrome* chrome);
    /* The status bar along the bottom (OK_THEME_STATUS_HEIGHT), 12 px muted. */
    void gui_chrome_status(const gui_chrome* chrome, gui_canvas* canvas, int width, int height, const char* text);

    /* A confirmation needs the complete instruction in the painted area. */
    static inline int gui_status_complete(const gui_canvas* canvas, int text_width)
    {
        int border = OK_THEME_BORDER_WINDOW;
        int top = canvas->height - border - OK_THEME_STATUS_HEIGHT;
        return text_width > 0 && text_width + 2 * (border + 12) <= canvas->width && top >= GUI_CONTENT_Y
               && canvas->bounds.x <= border && canvas->bounds.x + canvas->bounds.width >= canvas->width - border
               && canvas->bounds.y <= top && canvas->bounds.y + canvas->bounds.height >= canvas->height - border;
    }

#ifdef OK_GUI_SERVER_FRAME
    /* The native frame and its hit targets lie outside the canvas. */
    void gui_window_set_document(gui_window* window, const char* name, const char* document);

    static inline void gui_chrome_draw(
        const gui_chrome* chrome,
        gui_canvas* canvas,
        int width,
        int height,
        const char* document
    )
    {
        (void)canvas, (void)width, (void)height;
        if (chrome && chrome->window)
        {
            gui_window_set_document(chrome->window, chrome->name, document);
        }
    }

    static inline int gui_chrome_hit(int width, int x, int y)
    {
        (void)width, (void)x, (void)y;
        return GUI_CHROME_NONE;
    }
#else
/* Title bar and border, drawn last (over the content's edges). */
void gui_chrome_draw(const gui_chrome* chrome, gui_canvas* canvas, int width, int height, const char* document);
/* What a pointer press at (x, y) of a window `width` wide hits. */
int gui_chrome_hit(int width, int x, int y);
#endif

    /* ---- reports (report.c) ------------------------------------------------ */

    /* One marker line on standard output with a single write(2), so lines of
     * the compositor and its clients on the shared serial console do not
     * interleave. Lines longer than 32768 bytes are cut. */
    void gui_message(const char* format, ...) __attribute__((format(printf, 1, 2)));
    /* From now on a message never waits for the console: file clients must keep
     * dispatching completions, and the input method keys. */
    void gui_best_effort_messages(void);
    /* Keep expensive arguments out of ordinary frames. Failures use gui_message directly. */
    int gui_reporting(void);
    void gui_operation_error(const char* marker, const char* operation, int error);
#define gui_report(...) (gui_reporting() ? gui_message(__VA_ARGS__) : (void)0)
    uint32_t gui_frame_digest(const gui_canvas* canvas, int secret);
    /* Lower-case hexadecimal of data into out (2 * length + 1 bytes). */
    void gui_hex(char* out, const void* data, size_t length);
    /* An input method's edit as event `event` of the program whose marker is
     * `marker`: ev=N text preedit=HEX|- caret=B,E commit=HEX|- delete=B,A. */
    void gui_report_text(const char* marker, unsigned event, const gui_text_edit* edit);
    /* 32-bit FNV-1a of bytes (the digest of documents in reports). */
    uint32_t gui_fnv1a(const void* data, size_t length);

    /* ---- files (fileio.c) ---------------------------------------------------- */

    /* run owns the request until done, which runs on the window thread.
     * The hosted model can run both halves immediately or replay completion. */
    typedef struct gui_io_work
    {
        void (*run)(void* data);
        void (*done)(void* data, int start_error);
        void* data;
    } gui_io_work;

    typedef struct gui_io_queue
    {
        int (*submit)(void* context, gui_io_work work);
        void* context;
        void (*report)(void* user);
        void* user;
    } gui_io_queue;

    static inline void gui_io_complete(gui_io_queue queue, gui_io_work work)
    {
        if (queue.report)
        {
            queue.report(queue.user);
        }
        work.done(work.data, 0);
    }

    static inline void gui_io_submit(gui_io_queue queue, gui_io_work work)
    {
        if (queue.submit)
        {
            int error = queue.submit(queue.context, work);
            if (!error)
            {
                return;
            }
            if (error == EBUSY)
            {
                work.done(work.data, error);
                return;
            }
        }
        work.run(work.data);
        gui_io_complete(queue, work);
    }

    /* Read a regular file (at most `limit` bytes; EFBIG beyond). Returns 0 or an
     * errno value; *data is malloc'd and NUL-terminated. */
    int gui_read_file(const char* path, size_t limit, char** data, size_t* length);
    /* The tail of a regular file, or available bytes of a kernel log stream. */
    int gui_read_tail(const char* path, size_t limit, char** data, size_t* length, int stream);
    /* A new path returns ENOENT and a target. Other errors leave *out alone. */
    typedef struct gui_document gui_document;
    int gui_document_open(gui_document** out, const char* path, size_t limit, char** data, size_t* length);
    /* Refuses a link, and is saved with mode 0600 even when the old file was shared. */
    int gui_document_open_private(gui_document** out, const char* path, size_t limit, char** data, size_t* length);
    /* Pin a Save As destination without reading its contents. ENOENT pins an absent name. */
    int gui_document_prepare(gui_document** out, const char* path);
    int gui_document_changed(const gui_document* doc, const char* path);
    int gui_document_save(gui_document* doc, const char* path, const void* data, size_t length);
    void gui_document_close(gui_document* doc);
    /* Refuse a final symbolic link. */
    int gui_read_regular(const char* path, size_t limit, char** data, size_t* length);
    /* Publish only into a vacant name. Moves are within one directory; a folder
     * needs a kernel that refuses an occupied name while it renames (EOPNOTSUPP). */
    int gui_durable_create(const char* path, const void* data, size_t length);
    /* A new 0600 file in a pinned directory. */
    int gui_private_create_at(int directory, const char* leaf, const void* data, size_t length);
    int gui_move_file(const char* from, const char* to);
    /* One name made or taken away, on the disk when they return. */
    int gui_make_directory(const char* path);
    int gui_remove(const char* path, int directory);
    /* Sync the temporary, publish and sync the parent. ESTALE signals a conflict. */
    int gui_durable_write(const char* path, const void* data, size_t length);
    /* Also reports whether publication succeeded, even on a later sync error. */
    int gui_durable_write_result(const char* path, const void* data, size_t length, int* replaced);
    /* fsync of the directory holding `path`. */
    int gui_sync_parent(const char* path);

/* ---- display names (names.c, docs/NAMING.md) ------------------------------ */

/* User-visible names come from the registry; binaries and identifiers stay
 * technical. The settings file picks plain (default) or fun names for
 * applications and the locale; platform names are proper names, the same in
 * both styles (decision 0009). A user other than root has a settings file of
 * their own, $HOME/.config/okgui/settings.conf, over the system's.
 * $OKGUI_NAMES and $OKGUI_SETTINGS replace the paths (tests). */
#define GUI_NAMES_REGISTRY "/usr/share/okgui/names.tsv"
#define GUI_SETTINGS "/etc/okgui/settings.conf"

    typedef enum
    {
        GUI_NAMES_PLAIN,
        GUI_NAMES_FUN
    } gui_name_style; /* zero: plain */

    /* A registry entry's kind: an application (toggled), a platform proper name
     * (fixed), or a platform name reserved for a technology with no code yet. */
    typedef enum
    {
        GUI_NAME_APP,
        GUI_NAME_PLATFORM,
        GUI_NAME_RESERVED
    } gui_name_kind;

    typedef enum
    {
        GUI_LOCALE_EN,
        GUI_LOCALE_ZH
    } gui_locale;

    /* Loads the settings and registry (NULL: the default paths or environment);
     * 0 or an errno value of the registry (names fall back then). */
    int gui_names_load(const char* registry, const char* settings);
    int gui_appearance_load(char* wallpaper, size_t capacity);
    /* The display name of `id` in the configured style and locale, else
     * `fallback`. Loads on first use. */
    const char* gui_display_name(const char* id, const char* fallback);
    /* The same in `style` instead of the configured one. */
    const char* gui_display_name_as(const char* id, gui_name_style style, const char* fallback);
    /* The plain description (an app's plain name; for a platform name the
     * phrase shown next to it, for example "工具链"), else `fallback`. */
    const char* gui_display_description(const char* id, const char* fallback);
    /* The gui_name_kind of `id`, or -1 when the registry has no such entry. */
    int gui_name_kind_of(const char* id);
    /* The id of entry `index` in registry order, NULL past the end. */
    const char* gui_names_id(int index);
    gui_name_style gui_names_style(void);
    gui_locale gui_names_locale(void);
    /* For tests and tools: parse registry text, set the style and locale. */
    int gui_names_parse(const char* text);
    void gui_names_configure(gui_name_style style, gui_locale locale);
    /* Parse settings text; *locale_set tells whether it named a locale. */
    int gui_settings_parse(const char* text, gui_name_style* style, gui_locale* locale, int* locale_set);
    /* `zh` in the zh locale, else `en`: the shell's own strings. */
    const char* gui_text(const char* en, const char* zh);
    /* The settings file this user writes ($OKGUI_SETTINGS, the user's own or
     * GUI_SETTINGS), read over the system's (defaults when absent; returns its
     * errno) and replaced durably (0 or an errno value). */
    const char* gui_settings_path(void);
    int gui_settings_read(gui_name_style* style, gui_locale* locale, int* locale_set);
    int gui_settings_save(gui_name_style style, int locale_set, gui_locale locale);
    /* One value: 1 when some file sets `key`. */
    int gui_settings_get(const char* key, char* value, size_t capacity);
    /* 1 when the file this user writes sets `key`, not only the system's. */
    int gui_settings_own(const char* key);
    /* Set (or with a NULL value remove) keys, under a stable file lock, keeping every other line. */
    int gui_settings_set(const char* const* keys, const char* const* values, int count);
    /* Also reports whether rename succeeded, even on a later sync error. */
    int gui_settings_set_result(const char* const* keys, const char* const* values, int count, int* replaced);

    typedef struct gui_settings_view gui_settings_view;

    /* The callback can read other keys from the same layers as the appearance. */
    int gui_appearance_visit(
        char* wallpaper,
        size_t capacity,
        void (*visit)(void*, const gui_settings_view*),
        void* context
    );

    /* Prepare replacement values from the current file while holding its lock. */
    typedef struct gui_settings_edit
    {
        int (*prepare)(void* context, const gui_settings_view* view);
        void* context;
    } gui_settings_edit;

    int gui_settings_lookup(const gui_settings_view* view, const char* key, char* value, size_t capacity);
    int gui_settings_apply(
        const char* const* keys,
        const char* const* values,
        int count,
        int* replaced,
        const gui_settings_edit* edit
    );

    /* ---- wallpapers (wallpaper.c) ----------------------------------------------- */

    enum
    {
        GUI_WALLPAPER_MOUNTAINS,
        GUI_WALLPAPER_PAPER,
        GUI_WALLPAPER_PLAIN,
        GUI_WALLPAPERS
    };

    const char* gui_wallpaper_name(int wallpaper); /* the settings value */
    int gui_wallpaper_find(const char* name);      /* -1: unknown */
    int gui_wallpaper_light(int wallpaper);        /* text on it is dark */
    /* `fonts` NULL: without the seal's watermark (behind the greeter's buttons). */
    void gui_wallpaper_draw(gui_canvas* canvas, int wallpaper, const gui_font_data* fonts);
    /* One character, or 哄蒙 stacked, centred in a square of `size` pixels. */
    void gui_seal(gui_canvas* canvas, gui_fontset* bold, int x, int y, int size, const char* text, uint32_t rgb);

    /* ---- the window (window.c) -------------------------------------------- */

    /* A non-widget field must bind and deliver against the same kernel recipient. */
    typedef struct gui_text_recipient
    {
        uint64_t (*begin)(void* user, int windows, uint32_t window);
        int (*reserve)(void* user, const gui_text_edit* edit);
        void (*cancel)(void* user);
    } gui_text_recipient;

    /* Optional display controls. The server sends one list, then updates
     * the active index and trial state. A negative suggestion means none. */
    enum gui_display_status
    {
        GUI_DISPLAY_IDLE,
        GUI_DISPLAY_TRIAL,
        GUI_DISPLAY_BUSY,
        GUI_DISPLAY_FAILED,
        GUI_DISPLAY_SAVED,
        GUI_DISPLAY_REVERTED,
        GUI_DISPLAY_UNSAVED
    };

    typedef struct gui_display
    {
        struct
        {
            unsigned width, height;
        } modes[8];

        unsigned count, active, seconds;
        int suggested;
        enum gui_display_status status;
        void* context;
        void (*try_mode)(void*, unsigned);
        void (*finish)(void*, int keep);
    } gui_display;

    typedef struct gui_window_handlers
    {
        void (*draw)(void* user, gui_canvas* canvas);
        void (*key)(void* user, const gui_key* key);
        /* `pressed`: 0 for a release, else the click count (1 to 3). */
        void (*pointer_button)(void* user, int x, int y, uint32_t button, int pressed);
        /* The grab ended without a release. Cancel all presses and drags. */
        void (*pointer_cancel)(void* user);
        /* Until the last release after a press the coordinates may lie outside
         * the window (the compositor's implicit grab). */
        void (*pointer_motion)(void* user, int x, int y);
        void (*wheel)(void* user, int x, int y, int steps);
        /* An application descriptor added with gui_window_watch became ready. */
        void (*ready)(void* user, int fd, short revents);
        /* A frame drawn by `draw` was presented; its digest and serial. */
        void (*presented)(void* user, unsigned frame, uint32_t digest);
        void (*close)(void* user);
        /* The interval set with gui_window_set_timer elapsed. */
        void (*timer)(void* user);
        /* The keyboard focus arrived (1) or left (0). */
        void (*focus)(void* user, int focused);
        /* gui_window_paste's answer: the clipboard's text as its owner sent it
         * (error 0), or an errno value: ENOENT nothing to paste, EFBIG more than
         * GUI_PASTE_LIMIT, ETIMEDOUT the Wayland owner stopped sending,
         * EPERM the native window lost focus. */
        void (*paste)(void* user, const char* text, size_t length, int error);
        /* The field an input method writes to (0: none) and its edits; both or
         * neither. */
        int (*text_state)(void* user, gui_text_state* out);
        void (*text_edit)(void* user, const gui_text_edit* edit);
        void (*display)(void* user, const gui_display* display);
        /* Optional content hints for server frames and menus. */
        gui_ui* widgets;
        const gui_text_recipient* recipient;
        int text_cursor;
        int resizable;
        unsigned* pointer_mods;      /* Effective modifiers at a pointer event. */
        const int* capture_shortcut; /* Settings is learning a chord. */
        void (*screenshot)(void* user, int action);
        void (*key_cancel)(void* user); /* Cancel any pending chord. */
    } gui_window_handlers;

    uint64_t gui_now_ms(void); /* CLOCK_MONOTONIC */

    /* Connects, creates the toplevel and waits for its first configure. SIGPIPE
     * at its default action is ignored from here on: a program that starts others
     * resets it for them. */
    gui_window* gui_window_open(
        const char* title,
        const char* app_id,
        int width,
        int height,
        const gui_window_handlers* handlers,
        void* user
    );
    int gui_window_watch(gui_window* window, int fd, short events);
    void gui_window_unwatch(gui_window* window, int fd);
    void gui_window_redraw(gui_window* window);
#ifdef OK_GUI_NATIVE
    void gui_window_preferences(gui_window* window);
#endif
    void gui_window_damage(gui_window* window, const gui_damage* changed);
    /* Call handlers.timer every `interval_ms` (0 stops it); the loop's poll
     * timeout, so a tick may come late but never early. */
    void gui_window_set_timer(gui_window* window, int interval_ms);
    void gui_window_set_title(gui_window* window, const char* title);
    /* Ask the compositor to minimise the window (it may ignore it). */
    void gui_window_minimize(gui_window* window);
    /* Runs until gui_window_quit; returns its status, or 1 with errno on a
     * protocol error. ENXIO: the desktop ended, as at a log out. */
    int gui_window_run(gui_window* window);
    void gui_window_quit(gui_window* window, int status);

/* The clipboard (clipboard.c). Native pastes use a bounded GET in the loop.
 * Wayland transfers run on non-blocking descriptors with a deadline of
 * GUI_CLIPBOARD_TIMEOUT_MS from the paste request. */
#define GUI_PASTE_LIMIT (1u << 20)
#define GUI_CLIPBOARD_TIMEOUT_MS 5000
    /* Offer text (copied; UTF-8) as the selection. It needs the focus: 0, or -1
     * with errno (ENOTCONN no clipboard or no input yet, EFBIG, ENOMEM). */
    int gui_window_copy(gui_window* window, const char* text, size_t length);
    /* Only the latest unanswered request gets a handlers.paste callback. */
    void gui_window_paste(gui_window* window);
    /* The two as a gui_clipboard for a gui_ui's widgets. */
    gui_clipboard gui_window_clipboard(gui_window* window);
    void gui_window_close(gui_window* window);

#ifdef __cplusplus
}
#endif

#endif
