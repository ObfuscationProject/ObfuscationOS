#ifndef OK_TERM_SEARCH_H
#define OK_TERM_SEARCH_H

#include "find.h"
#include "view.h"

typedef struct term_search
{
    gui_ui ui;
    gui_find bar;
    const vt* term;
    term_select* selection;
    int* back;
    long long first;
    size_t starts[VT_SCROLLBACK + VT_MAX_ROWS];
    int top;
} term_search;

int term_search_init(term_search* search, const term_view* view, const vt* term, term_select* selection, int* back);
void term_search_select(term_search* search);
void term_search_refresh(term_search* search);
void term_search_draw(term_search* search, const term_view* view, gui_canvas* canvas);
void term_search_free(term_search* search);

#endif
