/*
 * The terminal window's drawing: a header with the title in the UI font and
 * the cell grid in the monospaced CJK font. Pure (canvas in, pixels out), so
 * the guest terminal and the hosted reference renderer produce the same
 * frame for the same screen state.
 */
#ifndef OK_TERMINAL_VIEW_H
#define OK_TERMINAL_VIEW_H

#include "gui.h"
#include "vt.h"

#define TERM_HEADER 28
#define TERM_PAD 6

typedef struct term_view {
    gui_fontset *ui, *mono;
    int cols, rows;
    int cell_width, cell_height, ascent;
    int width, height;
} term_view;

void term_view_init(term_view *view, gui_fontset *ui, gui_fontset *mono, int cols, int rows);
void term_view_draw(const term_view *view, const vt *term, int scrollback, gui_canvas *canvas, const char *title);

#endif
