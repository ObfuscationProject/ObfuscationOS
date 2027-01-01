/*
 * The terminal window's drawing: the window chrome (title bar with the
 * display name and the program's title, border) and the cell grid in the
 * monospaced CJK font on the night-ink terminal body (theme.h). Pure (canvas in, pixels out), so
 * the guest terminal and the hosted reference renderer produce the same
 * frame for the same screen state.
 */
#ifndef OK_TERMINAL_VIEW_H
#define OK_TERMINAL_VIEW_H

#include "gui.h"
#include "select.h"
#include "vt.h"

#define TERM_HEADER GUI_CONTENT_Y
#define TERM_PAD 6

/* Before a running program is hung up. Ctrl+Q alone is the program's: it lets
 * a terminal go on that Ctrl+S stopped. */
#define TERM_CLOSE_WARNING_EN "A program is running: Ctrl+Shift+Q again to close"
#define TERM_CLOSE_WARNING_ZH "有程序正在运行：再按 Ctrl+Shift+Q 关闭"

/* One raster per window, shared by its rotating presentation buffers. */
typedef struct term_cache
{
    gui_canvas raster;
    vt_cell* cells;
    int cols, rows;
} term_cache;

void term_cache_free(term_cache* cache);

typedef struct term_view
{
    gui_chrome* chrome; /* NULL: no title bar text (hosted unit tests) */
    gui_fontset* mono;
    int cols, rows;
    int cell_width, cell_height, ascent;
    int width, height, tab_height;
    int blink_off;
    term_cache* cache;
    unsigned* painted;          /* Optional hosted work counter. */
    const gui_preedit* preedit; /* shown at the cursor, or NULL */
} term_view;

/* The visible rows at the last invalidation, independent of buffer ownership. */
typedef struct term_picture
{
    vt_cell* cells;
    int valid, x, y, cursor, shape, back, blink_off;
    unsigned long long bytes;
    long long first;
    term_select selection;
    gui_preedit preedit;
    char title[128];
} term_picture;

void term_view_damage(
    const term_view* view,
    const vt* term,
    int back,
    const term_select* select,
    term_picture* before,
    gui_damage* damage
);

void term_view_init(term_view* view, gui_chrome* chrome, gui_fontset* mono, int cols, int rows);
/* `title` is the program's (OSC) title or NULL: the title bar shows
 * "<display name> — <title>". Selected cells are inverted (`select` may be
 * NULL). */
void term_view_draw(
    const term_view* view,
    const vt* term,
    int scrollback,
    const term_select* select,
    gui_canvas* canvas,
    const char* title
);
/* The cell of a window point: its row (below 0 or from `rows` on: outside),
 * the column under it and the nearest cell edge. */
void term_view_cell(const term_view* view, int x, int y, int* row, int* cell, int* edge);

#endif
