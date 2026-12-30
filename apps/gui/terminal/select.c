/* The terminal's text selection (select.h). */
#include "select.h"

#include <stdlib.h>
#include <string.h>

static int before(term_edge a, term_edge b)
{
    return a.line < b.line || (a.line == b.line && a.col < b.col);
}

int term_select_empty(const term_select* select)
{
    return !before(select->from, select->to);
}

int term_selected(const term_select* select, long long line, int col)
{
    term_edge cell = {line, col};
    return !before(cell, select->from) && before(cell, select->to);
}

void term_select_clear(term_select* select)
{
    memset(select, 0, sizeof(*select));
}

/* Words here also hold what paths, addresses and options are made of. */
static int word_mark(uint32_t c)
{
    return c && c < 0x80 && strchr("-._/~:@%+=", (int)c) != NULL;
}

static int same_word(uint32_t a, uint32_t b)
{
    return gui_same_word(word_mark(a) ? 'a' : a, word_mark(b) ? 'a' : b);
}

static long long line_of(const vt* term, int view, int row)
{
    if (row < 0)
    {
        row = 0;
    }
    if (row >= term->rows)
    {
        row = term->rows - 1;
    }
    if (view > term->history_count)
    {
        view = term->history_count;
    }
    return (long long)term->history_total - (view > 0 ? view : 0) + row;
}

/* An edge inside a double-width character moves off it. */
static int snap(const vt* term, const vt_cell* cells, int col, int up)
{
    if (col > 0 && col < term->cols && cells[col].width == 0)
    {
        return up ? col + 1 : col - 1;
    }
    return col;
}

static void unit_at(
    const term_select* select,
    const vt* term,
    long long line,
    int cell,
    int edge,
    term_edge* from,
    term_edge* to
)
{
    const vt_cell* cells = vt_line(term, line);
    from->line = to->line = line;
    from->col = to->col = 0;
    if (!cells)
    {
        return;
    }
    if (select->clicks >= 3)
    {
        to->col = term->cols;
        return;
    }
    if (select->clicks == 1)
    {
        edge = edge < 0 ? 0 : edge > term->cols ? term->cols : edge;
        from->col = to->col = snap(term, cells, edge, cell >= edge);
        return;
    }
    cell = cell < 0 ? 0 : cell >= term->cols ? term->cols - 1 : cell;
    int start = snap(term, cells, cell, 0), end = start + (cells[start].width ? cells[start].width : 1);
    while (start > 0)
    {
        int previous = snap(term, cells, start - 1, 0);
        if (!same_word(cells[start].codepoint, cells[previous].codepoint))
        {
            break;
        }
        start = previous;
    }
    while (end < term->cols && same_word(cells[start].codepoint, cells[end].codepoint))
    {
        end += cells[end].width ? cells[end].width : 1;
    }
    from->col = start;
    to->col = end;
}

void term_select_press(term_select* select, const vt* term, int view, int row, int cell, int edge, int clicks)
{
    term_select_clear(select);
    select->dragging = 1;
    select->clicks = clicks < 1 ? 1 : clicks;
    unit_at(select, term, line_of(term, view, row), cell, edge, &select->press_from, &select->press_to);
    select->from = select->press_from;
    select->to = select->press_to;
}

void term_select_drag(term_select* select, const vt* term, int view, int row, int cell, int edge)
{
    if (!select->dragging)
    {
        return;
    }
    term_edge from, to;
    unit_at(select, term, line_of(term, view, row), cell, edge, &from, &to);
    select->from = before(from, select->press_from) ? from : select->press_from;
    select->to = before(select->press_to, to) ? to : select->press_to;
}

static uint32_t text_digest(const term_select* select, const vt* term, int* gone)
{
    size_t length;
    char* text = term_select_text(select, term, &length);
    *gone = !text;
    uint32_t digest = text ? gui_fnv1a(text, length) : 0;
    free(text);
    return digest;
}

void term_select_release(term_select* select, const vt* term)
{
    int gone;
    select->dragging = 0;
    if (!term_select_empty(select))
    {
        select->digest = text_digest(select, term, &gone);
    }
}

int term_select_check(term_select* select, const vt* term)
{
    if (term_select_empty(select))
    {
        return 0;
    }
    if (select->dragging)
    { /* the user is still choosing; only lines that are gone matter */
        if (vt_line(term, select->from.line))
        {
            return 0;
        }
        term_select_clear(select);
        return 1;
    }
    int gone;
    uint32_t digest = text_digest(select, term, &gone);
    if (!gone && digest == select->digest)
    {
        return 0;
    }
    term_select_clear(select);
    return 1;
}

char* term_select_text(const term_select* select, const vt* term, size_t* length)
{
    return term_select_rows(select, term, length, NULL);
}

char* term_select_rows(const term_select* select, const vt* term, size_t* length, size_t* starts)
{
    *length = 0;
    if (term_select_empty(select))
    {
        return NULL;
    }
    long long lines = select->to.line - select->from.line + 1;
    if (lines > VT_SCROLLBACK + VT_MAX_ROWS)
    {
        return NULL;
    }
    char* text = malloc((size_t)lines * ((size_t)term->cols * VT_CELL_BYTES + 1) + 1);
    if (!text)
    {
        return NULL;
    }
    size_t used = 0;
    for (long long line = select->from.line; line <= select->to.line; ++line)
    {
        const vt_cell* cells = vt_line(term, line);
        if (!cells)
        {
            free(text);
            return NULL;
        }
        if (starts)
        {
            starts[line - select->from.line] = used;
        }
        int from = line == select->from.line ? select->from.col : 0;
        int to = line == select->to.line ? select->to.col : term->cols;
        size_t content = used; /* the text up to its last character that is no blank */
        for (int col = from; col < to; ++col)
        {
            if (cells[col].width == 0 || (cells[col].attrs & VT_WRAP_PAD))
            {
                continue;
            }
            used += vt_cell_text(&cells[col], text + used);
            if (cells[col].codepoint != ' ' || cells[col].marks[0])
            {
                content = used;
            }
        }
        int wrapped = (cells[term->cols - 1].attrs & VT_WRAPPED) != 0, blank_after = 1;
        for (int col = to; col < term->cols; ++col)
        {
            blank_after &= cells[col].codepoint <= ' ' && !cells[col].marks[0] && cells[col].width != 0;
        }
        if (blank_after && !wrapped)
        {
            used = content;
        }
        if (line < select->to.line && !wrapped)
        {
            text[used++] = '\n';
        }
    }
    text[used] = 0;
    *length = used;
    return text;
}

char* term_paste_bytes(const char* text, size_t length, int bracketed, size_t* out_length)
{
    static const char open[] = "\x1b[200~", close[] = "\x1b[201~";
    size_t used;
    /* Cleaned of ESC and every other control, the text can neither end the
     * bracket early nor act on the terminal. */
    char* clean = gui_clean_text(text, length, 0, &used);
    *out_length = 0;
    if (!used)
    {
        return clean;
    }
    char* out = malloc(used + sizeof(open) + sizeof(close));
    if (!out)
    {
        free(clean);
        return NULL;
    }
    size_t at = 0;
    if (bracketed)
    {
        memcpy(out, open, sizeof(open) - 1);
        at = sizeof(open) - 1;
    }
    for (size_t index = 0; index < used; ++index)
    {
        out[at++] = clean[index] == '\n' ? '\r' : clean[index];
    }
    if (bracketed)
    {
        memcpy(out + at, close, sizeof(close) - 1);
        at += sizeof(close) - 1;
    }
    free(clean);
    *out_length = at;
    return out;
}
