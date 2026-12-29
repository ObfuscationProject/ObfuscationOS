/*
 * The terminal's text selection: cells of the scrollback and the screen,
 * addressed by lines that keep their number while output scrolls them
 * (vt_line). Pure, like vt.c and view.c: the pointer's position goes in,
 * the selected cells and their text come out.
 */
#ifndef OK_TERMINAL_SELECT_H
#define OK_TERMINAL_SELECT_H

#include "vt.h"

#include <stddef.h>
#include <stdint.h>

/* A cell edge: before column `col` (cols: the end) of line `line`. */
typedef struct term_edge
{
    long long line;
    int col;
} term_edge;

typedef struct term_select
{
    int dragging, clicks;
    term_edge press_from, press_to; /* what the press chose: an edge, a word, a line */
    term_edge from, to;             /* the selection, from <= to; empty when equal */
    uint32_t digest;                /* of its text, to notice output changing it */
} term_select;

/* A press or a drag at `row` of the view `view` lines back. `cell` is the
 * column under the pointer, `edge` the nearest cell edge. A double click
 * selects words, a triple click lines. */
void term_select_press(term_select* select, const vt* term, int view, int row, int cell, int edge, int clicks);
void term_select_drag(term_select* select, const vt* term, int view, int row, int cell, int edge);
void term_select_release(term_select* select, const vt* term);
void term_select_clear(term_select* select);
int term_select_empty(const term_select* select);
int term_selected(const term_select* select, long long line, int col);
/* After output: a selection whose cells changed or are gone ends (returns 1). */
int term_select_check(term_select* select, const vt* term);
/* The selected text, malloc'd: wrapped lines joined, blanks after a line's
 * text dropped. NULL when empty or without memory. */
char* term_select_text(const term_select* select, const vt* term, size_t* length);
/* Also records each selected row's byte offset, including soft wraps. */
char* term_select_rows(const term_select* select, const vt* term, size_t* length, size_t* starts);
/* What a paste sends to the program, malloc'd: no controls but tab, line
 * ends as Return, inside ESC[200~ and ESC[201~ in bracketed paste mode. */
char* term_paste_bytes(const char* text, size_t length, int bracketed, size_t* out_length);

#endif
