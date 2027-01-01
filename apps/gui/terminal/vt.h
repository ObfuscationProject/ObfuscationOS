/*
 * The terminal's screen model: a VT100/xterm subset parser over a cell grid
 * with UTF-8 and East Asian double-width cells (docs/DESKTOP_APPS.md lists
 * the coverage). Pure C, no I/O: the terminal feeds PTY output with
 * vt_write and writes vt_take_response's replies (DSR, DA) back to the PTY;
 * the hosted tests and the reference renderer drive the same code.
 */
#ifndef OK_TERMINAL_VT_H
#define OK_TERMINAL_VT_H

#include "gui.h"

#include <stddef.h>
#include <stdint.h>

#define VT_MAX_COLS 256
#define VT_MAX_ROWS 128
#define VT_SCROLLBACK 256
/* Bounded grid storage includes ten-scalar family and couple sequences. */
#define VT_MARKS 9
#define VT_CELL_BYTES (4 * (1 + VT_MARKS))
#define VT_ROW_BYTES (VT_MAX_COLS * VT_CELL_BYTES + 1)
#define VT_DEFAULT 256u
#define VT_DIRECT (1u << 24)
#define VT_LINKS 32
#define VT_CLIPBOARD 3072
#define VT_PARAMS 32
#define VT_REPEAT_LIMIT 1024
#define VT_REPLIES 4096

enum
{
    VT_BOLD = 1,
    VT_UNDERLINE = 2,
    VT_REVERSE = 4,
    /* Not drawn; they keep the text of a wrapped line together. On a row's
     * last cell: the next row continues it. On a blank last cell: it only
     * makes room, a double-width character did not fit. */
    VT_WRAPPED = 8,
    VT_WRAP_PAD = 16,
    VT_ITALIC = 32,
    VT_STRIKE = 64,
};

/* width: 1 or 2 for a cell that starts a character, 0 for the right half
 * of a double-width character. */
typedef struct vt_cell
{
    uint32_t codepoint, marks[VT_MARKS];
    uint32_t fg, bg, link;
    uint16_t grapheme;
    uint8_t width, attrs, underline, reserved;
} vt_cell;

typedef struct vt_cursor
{
    int x, y, pending, origin, autowrap, charset, graphics[4];
    uint32_t fg, bg;
    uint8_t attrs, underline;
} vt_cursor;

typedef struct vt
{
    int cols, rows;
    vt_cell *screen, *primary, *alternate, *storage;
    int alternate_active;
    int x, y, wrap_pending, carriage_return;
    int origin, newline, printed_edge;
    vt_cursor saved[2], suspended;
    uint32_t fg, bg;
    uint8_t attrs, underline;
    int cursor_shape, cursor_blink, mouse, sgr_mouse, focus_events, synchronized;
    unsigned mouse_epoch;
    int charset, graphics[4], designate, single_shift;
    uint32_t link, last_link;
    char links[VT_LINKS][512];
    char clipboard[VT_CLIPBOARD + 1];
    size_t clipboard_length;
    unsigned clipboard_pending, clipboard_serial;
    int top, bottom; /* scroll region, inclusive rows */
    int autowrap, cursor_visible, app_cursor, insert_mode, bracketed_paste;
    uint8_t tabs[VT_MAX_COLS];
    /* parser */
    int state;
    int params[VT_PARAMS], param_count;
    uint8_t colon[VT_PARAMS];
    char private_marker, intermediate;
    char osc[4096 + 16];
    int osc_overflow, dcs;
    size_t osc_length;
    gui_utf8 utf8;
    uint32_t last_printed, last_marks[VT_MARKS];
    char title[128], directory[512];
    char titles[8][128];
    unsigned title_depth;
    /* replies for the PTY */
    char response[VT_REPLIES];
    size_t response_length;
    /* scrollback: lines scrolled off the top of the primary screen */
    vt_cell* history;
    int history_count, history_head, hidden_history;
    unsigned long long history_total; /* lines ever scrolled off: numbers lines (vt_line) */
    unsigned long long bytes;         /* bytes consumed */
} vt;

int vt_init(vt* term, int cols, int rows);
void vt_free(vt* term);
int vt_width(uint32_t codepoint);
int vt_cluster_width(const char* text, size_t length);
int vt_resize(vt* term, int cols, int rows);
const char* vt_link(const vt* term, const vt_cell* cell);
size_t vt_mouse(const vt* term, int col, int row, int button, int motion, int release, unsigned mods, char out[40]);
void vt_write(vt* term, const uint8_t* data, size_t length);
size_t vt_take_response(vt* term, char* out, size_t capacity);
/* Cell at (row, col) of the view `view` lines back into the scrollback
 * (0: the live screen). */
const vt_cell* vt_view_cell(const vt* term, int view, int row, int col);
/* The cells of line `line`, NULL when it is gone. Lines are numbered from the
 * first one that scrolled off the primary screen; row 0 of the screen is line
 * history_total, so a line keeps its number while it scrolls. */
const vt_cell* vt_line(const vt* term, long long line);
/* One leading cell with its grapheme suffix, without a terminator. */
size_t vt_cell_text(const vt_cell* cell, char out[VT_CELL_BYTES]);
/* One row as UTF-8 (continuation cells skipped, trailing blanks trimmed);
 * returns its length. `wide` receives the columns of double-width cells
 * (up to `wide_capacity`), *wide_count their number. */
size_t vt_row_text(
    const vt* term,
    int view,
    int row,
    char* out,
    size_t capacity,
    int* wide,
    int wide_capacity,
    int* wide_count
);
/* Bytes a key sends to the PTY (xterm conventions); returns the length. */
size_t vt_key_bytes(const gui_key* key, int app_cursor, char out[16]);

#endif
