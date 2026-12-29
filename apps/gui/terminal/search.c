/* Search the same logical lines as Copy, keeping their physical row numbers. */
#include "search.h"

#include <stdlib.h>

static term_edge edge_at(const term_search* s, size_t offset, int end)
{
    int row = 0;
    int rows = s->term->rows + s->term->history_count;
    while (row + 1 < rows && s->starts[row + 1] <= offset)
    {
        ++row;
    }
    term_edge edge = {s->first + row, 0};
    const vt_cell* cells = vt_line(s->term, edge.line);
    size_t at = s->starts[row];
    for (int col = 0; col < s->term->cols; ++col)
    {
        if (!cells[col].width || (cells[col].attrs & VT_WRAP_PAD))
        {
            continue;
        }
        char bytes[VT_CELL_BYTES];
        at += vt_cell_text(&cells[col], bytes);
        if (at > offset)
        {
            edge.col = col + (end ? cells[col].width : 0);
            break;
        }
    }
    return edge;
}

void term_search_select(term_search* s)
{
    gui_find* bar = &s->bar;
    term_select_clear(s->selection);
    if (bar->count)
    {
        size_t at = bar->offsets[bar->current];
        s->selection->from = edge_at(s, at, 0);
        s->selection->to = edge_at(s, at + bar->pattern.length - 1, 1);
        term_select_release(s->selection, s->term);
    }
    gui_find_count(bar);
    s->ui.dirty = 1;
}

/* For the user's own steps only: new output leaves the view where it is. */
static void show_match(term_search* s)
{
    if (s->bar.count)
    {
        int back = (int)((long long)s->term->history_total - s->selection->from.line) + s->term->rows / 2;
        *s->back = back < 0 ? 0 : back > s->term->history_count ? s->term->history_count : back;
    }
}

void term_search_refresh(term_search* s)
{
    gui_find* bar = &s->bar;
    gui_find_clear(bar);
    if (bar->pattern.length)
    {
        const vt* term = s->term;
        s->first = (long long)term->history_total - term->history_count;
        term_select range = {
            .from = {s->first, 0},
            .to = {(long long)term->history_total + term->rows - 1, term->cols}
        };
        size_t length;
        char* text = term_select_rows(&range, term, &length, s->starts);
        if (text)
        {
            gui_find_scan(bar, text, length, 0);
            free(text);
        }
        else
        {
            bar->failed = 1;
        }
    }
    if (bar->count)
    {
        bar->current = bar->count - 1;
        if (!term_select_empty(s->selection))
        {
            term_edge old = s->selection->from;
            size_t low = 0, high = bar->count;
            while (low < high)
            {
                size_t mid = low + (high - low) / 2;
                term_edge e = edge_at(s, bar->offsets[mid], 0);
                if (e.line < old.line || (e.line == old.line && e.col < old.col))
                {
                    low = mid + 1;
                }
                else
                {
                    high = mid;
                }
            }
            if (low < bar->count)
            {
                bar->current = low;
            }
        }
    }
    term_search_select(s);
}

static void search_action(void* user, enum gui_find_action action)
{
    term_search* s = user;
    if (action == GUI_FIND_CLOSE)
    {
        gui_find_show(&s->bar, GUI_FIND_CLOSED);
        gui_focus(&s->ui, NULL);
    }
    else if (action == GUI_FIND_UPDATE)
    {
        term_select_clear(s->selection);
        term_search_refresh(s);
        show_match(s);
    }
    else
    {
        gui_find_step(&s->bar, action == GUI_FIND_PREVIOUS ? -1 : 1);
        term_search_select(s);
        show_match(s);
    }
}

int term_search_init(term_search* s, const term_view* view, const vt* term, term_select* selection, int* back)
{
    *s = (term_search){.term = term, .selection = selection, .back = back};
    gui_ui_init(&s->ui, view->mono);
    s->top = TERM_HEADER;
    int pad = GUI_CONTENT_X + 8;
    return gui_find_init(&s->bar, &s->ui, pad, s->top + 4, view->width - 2 * pad, GUI_FIND, search_action, s);
}

void term_search_draw(term_search* s, const term_view* view, gui_canvas* canvas)
{
    if (!s->bar.mode)
    {
        return;
    }
    int row = (int)(s->selection->from.line - (long long)s->term->history_total) + *s->back;
    int top = s->bar.count && row < view->rows / 2 ? view->height - GUI_CONTENT_X - s->bar.height : TERM_HEADER;
    for (int i = 0; i < s->ui.count; ++i)
    {
        s->ui.widgets[i].y += top - s->top;
    }
    s->top = top;
    gui_fill(canvas, GUI_CONTENT_X, top, view->width - 2 * GUI_CONTENT_X, s->bar.height, GUI_CANVAS_BG);
    gui_ui_draw(&s->ui, canvas);
}

void term_search_free(term_search* s)
{
    gui_find_free(&s->bar);
    gui_ui_free(&s->ui);
}
