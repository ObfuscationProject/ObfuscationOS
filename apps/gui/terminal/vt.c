/* The terminal's VT100/xterm subset (vt.h, docs/DESKTOP_APPS.md). */
#include "vt.h"

#include "widths.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    GROUND,
    ESCAPE,
    ESCAPE_SKIP,
    CSI,
    CSI_IGNORE,
    OSC,
    OSC_ESCAPE,
    STRING,
    STRING_ESCAPE
};

static vt_cell blank(const vt* term)
{
    vt_cell cell = {.codepoint = ' ', .width = 1, .fg = VT_DEFAULT, .bg = term->bg, .attrs = 0};
    return cell;
}

static vt_cell* row_of(vt* term, int row)
{
    return term->screen + (size_t)row * (size_t)term->cols;
}

static void clear_cells(vt* term, int row, int from, int to)
{
    vt_cell* line = row_of(term, row);
    vt_cell value = blank(term);
    if (from < 0)
    {
        from = 0;
    }
    if (to > term->cols)
    {
        to = term->cols;
    }
    /* Erasing half of a double-width character erases all of it. */
    if (from > 0 && from < term->cols && line[from].width == 0)
    {
        line[from - 1] = value;
    }
    if (to < term->cols && to > 0 && line[to].width == 0)
    {
        line[to] = value;
    }
    for (int col = from; col < to; ++col)
    {
        line[col] = value;
    }
}

static void reset_tabs(vt* term)
{
    for (int col = 0; col < VT_MAX_COLS; ++col)
    {
        term->tabs[col] = col % 8 == 0 && col;
    }
}

static void reset_state(vt* term)
{
    term->x = term->y = term->printed_edge = term->wrap_pending = 0;
    term->origin = term->newline = term->carriage_return = 0;
    term->saved[0] = term->saved[1] = (vt_cursor){.fg = VT_DEFAULT, .bg = VT_DEFAULT, .autowrap = 1};
    term->fg = term->bg = VT_DEFAULT;
    term->attrs = term->underline = 0;
    ++term->mouse_epoch;
    term->cursor_blink = 0;
    term->cursor_shape = term->mouse = term->sgr_mouse = term->focus_events = term->synchronized = 0;
    memset(term->graphics, 0, sizeof(term->graphics));
    term->single_shift = term->charset = 0;
    term->link = term->clipboard_pending = 0;
    term->last_printed = 0;
    term->top = 0;
    term->bottom = term->rows - 1;
    term->autowrap = 1;
    term->cursor_visible = 1;
    term->app_cursor = 0;
    term->insert_mode = 0;
    term->bracketed_paste = 0;
    term->state = GROUND;
    gui_utf8_reset(&term->utf8);
    reset_tabs(term);
}

int vt_init(vt* term, int cols, int rows)
{
    memset(term, 0, sizeof(*term));
    if (cols < 2 || rows < 2 || cols > VT_MAX_COLS || rows > VT_MAX_ROWS)
    {
        return -1;
    }
    term->cols = cols;
    term->rows = rows;
    size_t cells = (size_t)cols * (size_t)rows;
    term->storage = term->primary = calloc(2 * cells, sizeof(vt_cell));
    term->alternate = calloc(cells, sizeof(vt_cell));
    term->history = calloc((size_t)VT_SCROLLBACK * (size_t)cols, sizeof(vt_cell));
    if (!term->primary || !term->alternate || !term->history)
    {
        vt_free(term);
        return -1;
    }
    term->screen = term->primary;
    reset_state(term);
    for (int row = 0; row < rows; ++row)
    {
        term->screen = term->alternate;
        clear_cells(term, row, 0, cols);
        term->screen = term->primary;
        clear_cells(term, row, 0, cols);
    }
    return 0;
}

void vt_free(vt* term)
{
    free(term->storage);
    term->storage = NULL;
    free(term->alternate);
    free(term->history);
    term->primary = term->alternate = term->history = term->screen = NULL;
}

static void respond(vt* term, const char* text)
{
    size_t length = strlen(text);
    if (term->response_length + length <= sizeof(term->response))
    {
        memcpy(term->response + term->response_length, text, length);
        term->response_length += length;
    }
}

size_t vt_take_response(vt* term, char* out, size_t capacity)
{
    size_t length = term->response_length < capacity ? term->response_length : capacity;
    memcpy(out, term->response, length);
    memmove(term->response, term->response + length, term->response_length - length);
    term->response_length -= length;
    return length;
}

static void push_history(vt* term, int row)
{
    int slot = (term->history_head + term->history_count) % VT_SCROLLBACK;
    if (term->history_count == VT_SCROLLBACK)
    {
        slot = term->history_head;
        term->history_head = (term->history_head + 1) % VT_SCROLLBACK;
    }
    else
    {
        ++term->history_count;
    }
    ++term->history_total;
    memcpy(term->history + (size_t)slot * (size_t)term->cols, row_of(term, row), (size_t)term->cols * sizeof(vt_cell));
}

/* Move the retained rectangle once, even for a saturated CSI count. */
static void scroll_up(vt* term, int top, int bottom, int count, int history)
{
    int height = bottom - top + 1;
    if (count > height)
    {
        count = height;
    }
    size_t retained = (size_t)(height - count) * term->cols;
    if (history && !term->alternate_active && height == term->rows)
    {
        for (int row = 0; row < count; ++row)
        {
            push_history(term, row);
        }
        /* Slide through spare rows, compacting only once per screenful. */
        term->primary += count * term->cols;
        if (term->primary >= term->storage + height * term->cols)
        {
            memmove(term->storage, term->primary, retained * sizeof(vt_cell));
            term->primary = term->storage;
        }
        term->screen = term->primary;
    }
    else
    {
        memmove(row_of(term, top), row_of(term, top + count), retained * sizeof(vt_cell));
    }
    for (int row = bottom - count + 1; row <= bottom; ++row)
    {
        clear_cells(term, row, 0, term->cols);
    }
}

static void scroll_down(vt* term, int top, int bottom, int count)
{
    int height = bottom - top + 1;
    if (count > height)
    {
        count = height;
    }
    memmove(row_of(term, top + count), row_of(term, top), (size_t)(height - count) * term->cols * sizeof(vt_cell));
    for (int row = top; row < top + count; ++row)
    {
        clear_cells(term, row, 0, term->cols);
    }
}

static void linefeed(vt* term)
{
    term->printed_edge = term->wrap_pending = 0;
    if (term->y == term->bottom)
    {
        scroll_up(term, term->top, term->bottom, 1, 1);
    }
    else if (term->y < term->rows - 1)
    {
        ++term->y;
    }
}

static int used_columns(const vt_cell* line, int cols)
{
    if (line[cols - 1].attrs & VT_WRAPPED)
    {
        return cols - !!(line[cols - 1].attrs & VT_WRAP_PAD);
    }
    while (cols && line[cols - 1].codepoint == ' ' && !line[cols - 1].marks[0] && !line[cols - 1].attrs
           && line[cols - 1].bg == VT_DEFAULT && !line[cols - 1].link)
    {
        --cols;
    }
    return cols;
}

static vt_cursor cursor_of(const vt* term)
{
    vt_cursor cursor = {
        .x = term->x,
        .y = term->y,
        .pending = term->wrap_pending,
        .origin = term->origin,
        .autowrap = term->autowrap,
        .charset = term->charset,
        .fg = term->fg,
        .bg = term->bg,
        .attrs = term->attrs,
        .underline = term->underline
    };
    memcpy(cursor.graphics, term->graphics, sizeof(cursor.graphics));
    return cursor;
}

static void crop_cursor(vt_cursor* cursor, int cols, int rows)
{
    int insertion = cursor->x + cursor->pending;
    cursor->pending = cursor->y < rows && insertion == cols && cursor->autowrap;
    cursor->x = insertion >= cols ? cols - 1 : insertion;
    if (cursor->y >= rows)
    {
        cursor->y = rows - 1;
    }
}

/* Rebuild logical lines in a second bounded grid. The alternate grid is
 * addressed by coordinates, so only crop or extend it. */
int vt_resize(vt* term, int cols, int rows)
{
    if (cols == term->cols && rows == term->rows)
    {
        return 0;
    }
    vt* next = malloc(sizeof(*next));
    if (!next || vt_init(next, cols, rows))
    {
        free(next);
        return -1;
    }
    vt_cursor active = cursor_of(term);
    vt_cursor* primary = term->alternate_active ? &term->suspended : &active;
    vt_cursor* saved = &term->saved[0];
    int cy = primary->y;
    int* history = term->alternate_active ? &term->hidden_history : &term->history_count;
    /* A resize can split CR LF across PTY reads. Anchor the returned cursor
     * to the end of its row during reflow, then restore column zero. */
    int returned = !term->alternate_active && term->carriage_return;
    int last = term->rows - 1;
    while (last > cy && !used_columns(term->primary + last * term->cols, term->cols))
    {
        --last;
    }
    int cursor = -1, column = 0, saved_row = -1, saved_col = 0;
    for (int row = -*history; row <= last; ++row)
    {
        const vt_cell* line = row < 0
                                  ? term->history + (term->history_head + *history + row) % VT_SCROLLBACK * term->cols
                                  : term->primary + row * term->cols;
        int used = used_columns(line, term->cols);
        int anchor = row == cy ? (returned ? used : primary->x + primary->pending) : -1;
        int save_at = row == saved->y ? saved->x + saved->pending : -1;
        if (anchor > used)
        {
            used = anchor;
        }
        for (int x = 0; x <= used; ++x)
        {
            int width = x < used ? line[x].width : 0;
            if (width && next->x + width > cols)
            {
                if (cursor >= 0 && next->y == rows - 1 && (int)next->history_total == cursor)
                {
                    goto cropped;
                }
                row_of(next, next->y)[cols - 1].attrs |= VT_WRAPPED | (next->x < cols ? VT_WRAP_PAD : 0);
                linefeed(next);
                next->x = 0;
            }
            if (x == anchor)
            {
                cursor = (int)next->history_total + next->y;
                column = next->x - (x < used && !width && x > 0);
            }
            if (x == save_at)
            {
                saved_row = (int)next->history_total + next->y;
                saved_col = next->x - (x < used && !width && x > 0);
            }
            if (width)
            {
                for (int i = 0; i < width; ++i)
                {
                    vt_cell cell = line[x + i];
                    cell.attrs &= ~(VT_WRAPPED | VT_WRAP_PAD);
                    row_of(next, next->y)[next->x++] = cell;
                }
            }
        }
        if (row != last && !(line[term->cols - 1].attrs & VT_WRAPPED))
        {
            if (cursor >= 0 && next->y == rows - 1 && (int)next->history_total == cursor)
            {
                break;
            }
            linefeed(next);
            next->x = 0;
        }
    }
cropped:
    for (int y = 0; y < rows && y < term->rows; ++y)
    {
        vt_cell* dest = next->alternate + y * cols;
        int count = cols < term->cols ? cols : term->cols;
        memcpy(dest, term->alternate + y * term->cols, (size_t)count * sizeof(*dest));
        if (cols != term->cols)
        {
            dest[count - 1].attrs &= ~(VT_WRAPPED | VT_WRAP_PAD);
        }
        if (dest[count - 1].width == 2)
        {
            dest[count - 1] = blank(next);
        }
    }
    vt_free(term);
    term->storage = next->storage;
    term->primary = next->primary;
    term->alternate = next->alternate;
    term->screen = term->alternate_active ? term->alternate : term->primary;
    term->history = next->history;
    term->history_total = term->history_total - *history + next->history_total;
    *history = next->history_count;
    term->history_head = next->history_head;
    term->cols = cols;
    term->rows = rows;
    term->top = 0;
    term->bottom = rows - 1;
    if (returned)
    {
        column = 0;
    }
    primary->x = column;
    primary->y = cursor < (int)next->history_total ? 0 : cursor - (int)next->history_total;
    primary->pending = 0;
    if (saved_row >= 0)
    {
        saved->x = saved_col;
        saved->y = saved_row < (int)next->history_total ? 0 : saved_row - (int)next->history_total;
        saved->pending = 0;
    }
    crop_cursor(saved, cols, rows);
    crop_cursor(&term->saved[1], cols, rows);
    crop_cursor(primary, cols, rows);
    if (term->alternate_active)
    {
        crop_cursor(&active, cols, rows);
    }
    term->x = active.x;
    term->y = active.y;
    term->wrap_pending = active.pending;
    term->printed_edge = 0;
    free(next);
    return 0;
}

static void reverse_index(vt* term)
{
    term->printed_edge = term->wrap_pending = 0;
    if (term->y == term->top)
    {
        scroll_down(term, term->top, term->bottom, 1);
    }
    else if (term->y > 0)
    {
        --term->y;
    }
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static void move_to(vt* term, int x, int y)
{
    term->x = clamp(x, 0, term->cols - 1);
    term->y = term->origin ? clamp(y, term->top, term->bottom) : clamp(y, 0, term->rows - 1);
    term->printed_edge = term->wrap_pending = 0;
}

/* Clear the partner half of a double-width character at col before it is
 * overwritten. */
static void break_wide(vt* term, vt_cell* line, int col)
{
    if (col < 0 || col >= term->cols)
    {
        return;
    }
    if (line[col].width == 0 && col > 0)
    {
        line[col - 1] = blank(term);
    }
    if (line[col].width == 2 && col + 1 < term->cols)
    {
        line[col + 1] = blank(term);
    }
}

static void insert_blanks(vt* term, int count)
{
    vt_cell* line = row_of(term, term->y);
    count = clamp(count, 1, term->cols - term->x);
    /* Inserting before a lead shifts both halves. Only a split pair breaks. */
    if (line[term->x].width == 0)
    {
        line[term->x - 1] = line[term->x] = blank(term);
    }
    memmove(line + term->x + count, line + term->x, (size_t)(term->cols - term->x - count) * sizeof(vt_cell));
    for (int col = term->x; col < term->x + count; ++col)
    {
        line[col] = blank(term);
    }
    if (line[term->cols - 1].width == 2)
    {
        line[term->cols - 1] = blank(term);
    }
}

static void delete_chars(vt* term, int count)
{
    vt_cell* line = row_of(term, term->y);
    count = clamp(count, 1, term->cols - term->x);
    if (term->x && !line[term->x].width)
    {
        --term->x;
        ++count;
    }
    if (term->x + count < term->cols && !line[term->x + count].width)
    {
        ++count;
    }
    line[term->cols - 1].attrs &= (uint8_t)~(VT_WRAPPED | VT_WRAP_PAD);
    memmove(line + term->x, line + term->x + count, (size_t)(term->cols - term->x - count) * sizeof(vt_cell));
    for (int col = term->cols - count; col < term->cols; ++col)
    {
        line[col] = blank(term);
    }
}

int vt_width(uint32_t c)
{
    if (c >= 0x1f1e6 && c <= 0x1f1ff)
    {
        return 2;
    }
    if (c >= 32 && c < 127)
    {
        return 1;
    }
    size_t low = 0, high = sizeof(widths) / sizeof(widths[0]);
    while (low < high)
    {
        size_t mid = (low + high) / 2;
        if (c < widths[mid].first)
        {
            high = mid;
        }
        else if (c > widths[mid].last)
        {
            low = mid + 1;
        }
        else
        {
            return widths[mid].width;
        }
    }
    return 1;
}

static int widens(uint32_t base, uint32_t suffix)
{
    return (suffix == 0xfe0f && gui_pictographic(base))
           || (suffix == 0x20e3 && (base == '#' || base == '*' || (base >= '0' && base <= '9')))
           || vt_width(suffix) == 2;
}

int vt_cluster_width(const char* text, size_t length)
{
    uint32_t base;
    size_t at = gui_utf8_next(text, length, &base);
    int width = vt_width(base);
    while (at < length)
    {
        uint32_t cp;
        at += gui_utf8_next(text + at, length - at, &cp);
        if (widens(base, cp))
        {
            return 2;
        }
    }
    return width;
}

static void advance(vt* term, int width)
{
    term->x += width;
    if (term->x >= term->cols)
    {
        term->x = term->cols - 1;
        term->printed_edge = 1;
        term->wrap_pending = term->autowrap;
    }
}

/* A selector can arrive after a narrow base in the last column. Move
 * the entire cell, including its original attributes, before reflow. */
static void widen(vt* term, vt_cell* cell)
{
    vt_cell value = *cell;
    if (term->wrap_pending)
    {
        *cell = blank(term);
        cell->attrs = VT_WRAPPED | VT_WRAP_PAD;
        term->x = 0;
        linefeed(term);
        cell = row_of(term, term->y);
        break_wide(term, cell, 0);
        ++term->x;
    }
    if (term->insert_mode)
    {
        insert_blanks(term, 1);
    }
    break_wide(term, row_of(term, term->y), term->x);
    value.width = 2;
    *cell = value;
    cell[1] = (vt_cell){
        .fg = value.fg,
        .bg = value.bg,
        .link = value.link,
        .attrs = value.attrs,
        .underline = value.underline
    };
    advance(term, 1);
}

static int append_suffix(vt* term, uint32_t cp)
{
    /* A pending wrap still belongs to the last glyph on this row. */
    const int edge = term->wrap_pending || term->printed_edge;
    int col = edge ? term->x : term->x - 1;
    if (col < 0)
    {
        return 0;
    }
    vt_cell* cell = row_of(term, term->y) + col;
    if (!cell->width && col)
    {
        --cell;
    }
    uint16_t state = cell->grapheme;
    if (gui_grapheme_feed(&state, cp))
    {
        return 0;
    }
    cell->grapheme = state;
    for (int i = 0; i < VT_MARKS; ++i)
    {
        if (!cell->marks[i])
        {
            cell->marks[i] = cp;
            break;
        }
    }
    if (cell->codepoint == term->last_printed)
    {
        memcpy(term->last_marks, cell->marks, sizeof(cell->marks));
    }
    /* Without autowrap the last column has no room for the second half. */
    if (cell->width == 1 && term->cols > 1 && (!edge || term->wrap_pending) && widens(cell->codepoint, cp))
    {
        widen(term, cell);
    }
    return 1;
}

static void print(vt* term, uint32_t codepoint, int repeat)
{
    int set = repeat ? 0 : term->graphics[term->single_shift ? term->single_shift : term->charset];
    term->single_shift = 0;
    if (set == 'A' && codepoint == '#')
    {
        codepoint = U'£';
    }
    if (set == '0' && codepoint == '_')
    {
        codepoint = ' ';
    }
    if (set == '0' && codepoint >= 96 && codepoint <= 126)
    {
        static const uint32_t graphics[] = {U'◆', U'▒', U'␉', U'␌', U'␍', U'␊', U'°', U'±', U'␤', U'␋', U'┘',
                                            U'┐', U'┌', U'└', U'┼', U'⎺', U'⎻', U'─', U'⎼', U'⎽', U'├', U'┤',
                                            U'┴', U'┬', U'│', U'≤', U'≥', U'π', U'≠', U'£', U'·'};
        codepoint = graphics[codepoint - 96];
    }
    if (append_suffix(term, codepoint))
    {
        return;
    }
    int width = vt_width(codepoint);
    if (width <= 0)
    {
        return;
    }
    if (term->wrap_pending && term->autowrap)
    {
        row_of(term, term->y)[term->cols - 1].attrs |= VT_WRAPPED;
        term->x = 0;
        linefeed(term);
    }
    term->printed_edge = term->wrap_pending = 0;
    if (width == 2 && term->x == term->cols - 1)
    {
        if (!term->autowrap)
        {
            return;
        }
        clear_cells(term, term->y, term->x, term->cols);
        row_of(term, term->y)[term->cols - 1].attrs = VT_WRAPPED | VT_WRAP_PAD;
        term->x = 0;
        linefeed(term);
    }
    if (term->insert_mode)
    {
        insert_blanks(term, width);
    }
    vt_cell* line = row_of(term, term->y);
    break_wide(term, line, term->x);
    if (width == 2)
    {
        break_wide(term, line, term->x + 1);
    }
    vt_cell cell = {
        .codepoint = codepoint,
        .width = (uint8_t)width,
        .fg = term->fg,
        .bg = term->bg,
        .attrs = term->attrs,
        .underline = term->underline,
        .link = term->link
    };
    if (!repeat)
    {
        memset(term->last_marks, 0, sizeof(term->last_marks));
    }
    gui_grapheme_feed(&cell.grapheme, codepoint);
    line[term->x] = cell;
    if (width == 2)
    {
        cell.grapheme = 0;
        cell.codepoint = 0;
        cell.width = 0;
        line[term->x + 1] = cell;
    }
    term->last_printed = codepoint;
    advance(term, width);
}

static void save_cursor(vt* term)
{
    term->saved[term->alternate_active] = cursor_of(term);
}

static void restore(vt* term, const vt_cursor* cursor)
{
    term->origin = cursor->origin;
    term->autowrap = cursor->autowrap;
    move_to(term, cursor->x, cursor->y);
    term->wrap_pending = cursor->pending && term->x == term->cols - 1;
    term->fg = cursor->fg;
    term->bg = cursor->bg;
    term->attrs = cursor->attrs;
    term->underline = cursor->underline;
    term->charset = cursor->charset;
    memcpy(term->graphics, cursor->graphics, sizeof(term->graphics));
}

static void restore_cursor(vt* term)
{
    restore(term, &term->saved[term->alternate_active]);
}

static void clear_screen(vt* term)
{
    for (int row = 0; row < term->rows; ++row)
    {
        clear_cells(term, row, 0, term->cols);
    }
}

static void use_alternate(vt* term, int on, int mode)
{
    if (on == term->alternate_active)
    {
        return;
    }
    if (on)
    {
        term->suspended = cursor_of(term);
        term->hidden_history = term->history_count;
        term->history_count = 0;
        term->printed_edge = term->wrap_pending = 0;
        term->screen = term->alternate;
        term->alternate_active = 1;
        if (mode == 1049)
        {
            clear_screen(term);
        }
    }
    else
    {
        if (mode == 1047)
        {
            clear_screen(term);
        }
        term->screen = term->primary;
        term->alternate_active = 0;
        term->history_count = term->hidden_history;
        if (mode == 1049)
        {
            restore(term, &term->suspended);
        }
    }
}

static void full_reset(vt* term)
{
    use_alternate(term, 0, 0);
    reset_state(term);
    term->screen = term->alternate;
    clear_screen(term);
    term->screen = term->primary;
    clear_screen(term);
    term->history_count = term->history_head = term->hidden_history = 0;
    term->title[0] = term->directory[0] = 0;
    term->title_depth = 0;
}

static int param(const vt* term, int index, int fallback)
{
    return index < term->param_count && term->params[index] > 0 ? term->params[index] : fallback;
}

static void sgr(vt* term)
{
    if (term->param_count == 0)
    {
        term->fg = term->bg = VT_DEFAULT;
        term->attrs = term->underline = 0;
        return;
    }
    for (int index = 0; index < term->param_count; ++index)
    {
        if (term->colon[index])
        {
            continue;
        }
        int value = term->params[index];
        if (value == 0)
        {
            term->fg = term->bg = VT_DEFAULT;
            term->attrs = term->underline = 0;
        }
        else if (value == 1)
        {
            term->attrs |= VT_BOLD;
        }
        else if (value == 3 || value == 23)
        {
            term->attrs = value == 3 ? term->attrs | VT_ITALIC : term->attrs & ~VT_ITALIC;
        }
        else if (value == 9 || value == 29)
        {
            term->attrs = value == 9 ? term->attrs | VT_STRIKE : term->attrs & ~VT_STRIKE;
        }
        else if (value == 4 || value == 21 || value == 24)
        {
            int style = value == 24 ? 0 : value == 21 ? 2 : 1;
            if (value == 4 && index + 1 < term->param_count && term->colon[index + 1])
            {
                style = term->params[++index];
            }
            term->underline = style <= 5 ? style : 1;
            term->attrs = style ? term->attrs | VT_UNDERLINE : term->attrs & ~VT_UNDERLINE;
        }
        else if (value == 7)
        {
            term->attrs |= VT_REVERSE;
        }
        else if (value == 22)
        {
            term->attrs &= (uint8_t)~VT_BOLD;
        }
        else if (value == 27)
        {
            term->attrs &= (uint8_t)~VT_REVERSE;
        }
        else if (value >= 30 && value <= 37)
        {
            term->fg = (uint8_t)(value - 30);
        }
        else if (value == 39)
        {
            term->fg = VT_DEFAULT;
        }
        else if (value >= 40 && value <= 47)
        {
            term->bg = (uint8_t)(value - 40);
        }
        else if (value == 49)
        {
            term->bg = VT_DEFAULT;
        }
        else if (value >= 90 && value <= 97)
        {
            term->fg = (uint8_t)(value - 90 + 8);
        }
        else if (value >= 100 && value <= 107)
        {
            term->bg = (uint8_t)(value - 100 + 8);
        }
        else if (value == 38 || value == 48 || value == 58)
        {
            uint32_t colour;
            if (index + 2 < term->param_count && term->params[index + 1] == 5)
            {
                index += 2;
                if (term->params[index] > 255)
                {
                    continue;
                }
                colour = (uint32_t)term->params[index];
            }
            else if (index + 4 < term->param_count && term->params[index + 1] == 2)
            {
                /* ISO form has a colour-space field, usually empty. */
                if (index + 5 < term->param_count && term->colon[index + 1] && term->colon[index + 5])
                {
                    ++index;
                }
                index += 4;
                unsigned r = term->params[index - 2], g = term->params[index - 1], b = term->params[index];
                if ((r | g | b) > 255)
                {
                    continue;
                }
                colour = VT_DIRECT | (r << 16) | (g << 8) | b;
            }
            else
            {
                break;
            }
            if (value == 38)
            {
                term->fg = colour;
            }
            else if (value == 48)
            {
                term->bg = colour;
            }
        }
    }
}

static void set_mode(vt* term, int on)
{
    for (int index = 0; index < term->param_count; ++index)
    {
        int value = term->params[index];
        if (term->private_marker == '?')
        {
            switch (value)
            {
                case 1:
                    term->app_cursor = on;
                    break;
                case 6:
                    term->origin = on;
                    move_to(term, 0, 0);
                    break;
                case 7:
                    term->autowrap = on;
                    if (!on)
                    {
                        term->printed_edge = term->wrap_pending = 0;
                    }
                    break;
                case 12:
                    term->cursor_blink = on;
                    break;
                case 25:
                    term->cursor_visible = on;
                    break;
                case 47:
                case 1047:
                case 1049:
                    use_alternate(term, on, value);
                    break;
                case 9:
                case 1000:
                case 1002:
                case 1003:
                    if (!on && term->mouse != value)
                    {
                        break;
                    }
                    if (!!term->mouse != !!on)
                    {
                        ++term->mouse_epoch;
                    }
                    term->mouse = on ? value : 0;
                    break;
                case 1004:
                    term->focus_events = on;
                    break;
                case 1006:
                    if (term->sgr_mouse != on)
                    {
                        ++term->mouse_epoch;
                    }
                    term->sgr_mouse = on;
                    break;
                case 2026:
                    term->synchronized = on;
                    break;
                case 1048:
                    if (on)
                    {
                        save_cursor(term);
                    }
                    else
                    {
                        restore_cursor(term);
                    }
                    break;
                case 2004:
                    term->bracketed_paste = on;
                    break;
                default:
                    break;
            }
        }
        else if (!term->private_marker && value == 4)
        {
            term->insert_mode = on;
        }
        else if (!term->private_marker && value == 20)
        {
            term->newline = on;
        }
    }
}

static void erase_display(vt* term, int mode)
{
    if (mode == 0)
    {
        clear_cells(term, term->y, term->x, term->cols);
        for (int row = term->y + 1; row < term->rows; ++row)
        {
            clear_cells(term, row, 0, term->cols);
        }
    }
    else if (mode == 1)
    {
        for (int row = 0; row < term->y; ++row)
        {
            clear_cells(term, row, 0, term->cols);
        }
        clear_cells(term, term->y, 0, term->x + 1);
    }
    else if (mode == 2)
    {
        clear_screen(term);
    }
    else if (mode == 3)
    {
        term->history_count = 0;
        term->history_head = 0;
    }
}

/* DECRQM reports 0 for an unknown mode, 1 for set and 2 for reset. */
static int mode_status(const vt* term, int mode)
{
    if (!term->private_marker)
    {
        switch (mode)
        {
            case 4:
                return 2 - term->insert_mode;
            case 20:
                return 2 - term->newline;
            default:
                return 0;
        }
    }
    switch (mode)
    {
        case 1:
            return 2 - term->app_cursor;
        case 6:
            return 2 - term->origin;
        case 7:
            return 2 - term->autowrap;
        case 12:
            return 2 - term->cursor_blink;
        case 25:
            return 2 - term->cursor_visible;
        case 47:
        case 1047:
        case 1049:
            return 2 - term->alternate_active;
        case 9:
        case 1000:
        case 1002:
        case 1003:
            return 2 - (term->mouse == mode);
        case 1004:
            return 2 - term->focus_events;
        case 1006:
            return 2 - term->sgr_mouse;
        case 2004:
            return 2 - term->bracketed_paste;
        case 2026:
            return 2 - term->synchronized;
        default:
            return 0;
    }
}

/* A relative move stops at the margin in its direction of travel unless
 * the starting position is already beyond that margin. */
static void vertical(vt* term, int x, int delta)
{
    int low = term->y >= term->top ? term->top : 0;
    int high = term->y <= term->bottom ? term->bottom : term->rows - 1;
    move_to(term, x, clamp(term->y + delta, low, high));
}

static void csi_dispatch(vt* term, char final)
{
    char reply[48];
    int n = param(term, 0, 1);
    int value = param(term, 0, 0);
    if (term->intermediate)
    {
        if (!term->private_marker && term->intermediate == '!' && final == 'p')
        {
            /* DECSTR leaves both screens and the current position intact. */
            term->insert_mode = term->origin = term->app_cursor = term->newline = 0;
            term->cursor_visible = term->autowrap = 1;
            term->fg = term->bg = VT_DEFAULT;
            term->attrs = term->underline = term->printed_edge = term->wrap_pending = 0;
            term->top = 0;
            term->bottom = term->rows - 1;
            term->single_shift = term->charset = 0;
            memset(term->graphics, 0, sizeof(term->graphics));
            term->saved[term->alternate_active] = (vt_cursor){.fg = VT_DEFAULT, .bg = VT_DEFAULT, .autowrap = 1};
        }
        if (!term->private_marker && term->intermediate == ' ' && final == 'q' && n <= 6)
        {
            term->cursor_shape = value;
            term->cursor_blink = value & 1;
        }
        if ((!term->private_marker || term->private_marker == '?') && term->intermediate == '$' && final == 'p')
        {
            snprintf(
                reply,
                sizeof(reply),
                "\033[%s%d;%d$y",
                term->private_marker ? "?" : "",
                value,
                mode_status(term, value)
            );
            respond(term, reply);
        }
        return;
    }
    if (term->private_marker && final != 'h' && final != 'l' && final != 'c' && final != 'n')
    {
        return;
    }
    switch (final)
    {
        case '@':
            insert_blanks(term, n);
            term->printed_edge = term->wrap_pending = 0;
            break;
        case 'A':
            vertical(term, term->x, -n);
            break;
        case 'B':
        case 'e':
            vertical(term, term->x, n);
            break;
        case 'C':
        case 'a':
            move_to(term, term->x + n, term->y);
            if (!row_of(term, term->y)[term->x].width && term->x + 1 < term->cols)
            {
                ++term->x;
            }
            break;
        case 'D':
            move_to(term, term->x - n, term->y);
            if (term->x && !row_of(term, term->y)[term->x].width)
            {
                --term->x;
            }
            break;
        case 'E':
            vertical(term, 0, n);
            break;
        case 'F':
            vertical(term, 0, -n);
            break;
        case 'G':
        case '`':
            move_to(term, n - 1, term->y);
            break;
        case 'H':
        case 'f':
            move_to(term, param(term, 1, 1) - 1, n - 1 + (term->origin ? term->top : 0));
            break;
        case 'I':
            term->printed_edge = term->wrap_pending = 0;
            for (int step = 0; step < n && term->x < term->cols - 1; ++step)
            {
                int col = term->x + 1;
                while (col < term->cols - 1 && !term->tabs[col])
                {
                    ++col;
                }
                move_to(term, col, term->y);
            }
            break;
        case 'Z':
            while (n-- && term->x)
            {
                int col = term->x - 1;
                while (col && !term->tabs[col])
                {
                    --col;
                }
                move_to(term, col, term->y);
            }
            break;
        case 'J':
            erase_display(term, value);
            term->printed_edge = term->wrap_pending = 0;
            break;
        case 'K':
        {
            int mode = value;
            if (mode == 0)
            {
                clear_cells(term, term->y, term->x, term->cols);
            }
            else if (mode == 1)
            {
                clear_cells(term, term->y, 0, term->x + 1);
            }
            else if (mode == 2)
            {
                clear_cells(term, term->y, 0, term->cols);
            }
            term->printed_edge = term->wrap_pending = 0;
            break;
        }
        case 'L':
        case 'M':
            if (term->y >= term->top && term->y <= term->bottom)
            {
                if (final == 'L')
                {
                    scroll_down(term, term->y, term->bottom, n);
                }
                else
                {
                    scroll_up(term, term->y, term->bottom, n, 0);
                }
                move_to(term, 0, term->y);
            }
            break;
        case 'P':
            delete_chars(term, n);
            term->printed_edge = term->wrap_pending = 0;
            break;
        case 'S':
            scroll_up(term, term->top, term->bottom, n, 1);
            break;
        case 'T':
            scroll_down(term, term->top, term->bottom, n);
            break;
        case 'X':
            clear_cells(term, term->y, term->x, term->x + n);
            term->printed_edge = term->wrap_pending = 0;
            break;
        case 'b':
        {
            uint32_t marks[VT_MARKS];
            memcpy(marks, term->last_marks, sizeof(marks));
            for (int step = 0; step < n && step < VT_REPEAT_LIMIT && term->last_printed; ++step)
            {
                print(term, term->last_printed, 1);
                for (int i = 0; i < VT_MARKS && marks[i]; ++i)
                {
                    append_suffix(term, marks[i]);
                }
            }
            break;
        }
        case 'd':
            move_to(term, term->x, n - 1 + (term->origin ? term->top : 0));
            break;
        case 'g':
            if (!term->param_count || term->params[0] == 0)
            {
                term->tabs[term->x] = 0;
            }
            else if (term->params[0] == 3)
            {
                memset(term->tabs, 0, sizeof(term->tabs));
            }
            break;
        case 'h':
            set_mode(term, 1);
            break;
        case 'l':
            set_mode(term, 0);
            break;
        case 'm':
            sgr(term);
            break;
        case 'n':
            if (!term->private_marker && value == 5)
            {
                respond(term, "\033[0n");
            }
            else if ((!term->private_marker || term->private_marker == '?') && value == 6)
            {
                int row = term->y + 1 - (term->origin ? term->top : 0);
                snprintf(reply, sizeof(reply), "\033[%s%d;%dR", term->private_marker ? "?" : "", row, term->x + 1);
                respond(term, reply);
            }
            break;
        case 't':
            if ((value == 22 || value == 23) && (param(term, 1, 0) == 0 || param(term, 1, 0) == 2))
            {
                if (value == 22 && term->title_depth < sizeof(term->titles) / sizeof(term->titles[0]))
                {
                    strcpy(term->titles[term->title_depth++], term->title);
                }
                else if (value == 23 && term->title_depth)
                {
                    strcpy(term->title, term->titles[--term->title_depth]);
                }
            }
            if (value == 18)
            {
                snprintf(reply, sizeof(reply), "\033[8;%d;%dt", term->rows, term->cols);
                respond(term, reply);
            }
            break;
        case 'c':
            if (!term->private_marker && param(term, 0, 0) == 0)
            {
                respond(term, "\x1b[?1;2c");
            }
            else if (term->private_marker == '>' && !value)
            {
                respond(term, "\x1b[>0;10;0c");
            }
            break;
        case 'r':
        {
            int top = param(term, 0, 1) - 1, bottom = param(term, 1, term->rows) - 1;
            if (top < bottom && bottom < term->rows)
            {
                term->top = top;
                term->bottom = bottom;
                move_to(term, 0, 0);
            }
            break;
        }
        case 's':
            save_cursor(term);
            break;
        case 'u':
            restore_cursor(term);
            break;
        default:
            break;
    }
}

const char* vt_link(const vt* term, const vt_cell* cell)
{
    if (!cell->link || term->last_link - cell->link >= VT_LINKS)
    {
        return NULL;
    }
    return term->links[cell->link % VT_LINKS];
}

static int printable(const char* p, size_t n, uint32_t c);

/* Only stage clipboard writes. A second request cannot replace the one shown. */
static void clipboard_request(vt* term, const char* text)
{
    if (term->clipboard_pending)
    {
        return;
    }
    const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t size = 0;
    unsigned bits = 0, count = 0;
    for (; *text && *text != '='; ++text)
    {
        const char* p = strchr(alphabet, *text);
        if (!p)
        {
            return;
        }
        bits = (bits << 6) | (unsigned)(p - alphabet);
        count += 6;
        if (count >= 8)
        {
            count -= 8;
            unsigned char c = (unsigned char)(bits >> count);
            if (!c || size >= VT_CLIPBOARD)
            {
                return;
            }
            term->clipboard[size++] = (char)c;
        }
    }
    if ((count == 0 && *text) || (count == 2 && strcmp(text, "=")) || (count == 4 && strcmp(text, "==")) || count == 6
        || (bits & ((1u << count) - 1)))
    {
        return;
    }
    for (size_t offset = 0; offset < size;)
    {
        uint32_t c;
        const char* p = term->clipboard + offset;
        size_t n = gui_utf8_next(p, size - offset, &c);
        if (c != '\n' && c != '\r' && c != '\t' && !printable(p, n, c))
        {
            return;
        }
        offset += n;
    }
    term->clipboard[size] = 0;
    term->clipboard_length = size;
    if (!++term->clipboard_serial)
    {
        ++term->clipboard_serial;
    }
    term->clipboard_pending = term->clipboard_serial;
}

size_t vt_mouse(const vt* term, int col, int row, int button, int motion, int release, unsigned mods, char out[40])
{
    if (!term->mouse || (mods & GUI_MOD_SHIFT) || row < 0 || row >= term->rows || col < 0 || col >= term->cols
        || (term->mouse == 9 && (motion || release || button >= 3))
        || (motion && (term->mouse == 1000 || (term->mouse == 1002 && button == 3))))
    {
        return 0;
    }
    int flags =
        term->mouse == 9 ? 0 : (motion ? 32 : 0) | (mods & GUI_MOD_CTRL ? 16 : 0) | (mods & GUI_MOD_ALT ? 8 : 0);
    int code = button | flags;
    if (!term->sgr_mouse)
    {
        /* Classic mouse reports have a single byte per coordinate. */
        memcpy(out, "\033[M", 3);
        out[3] = (char)(32 + (release ? 3 | flags : code));
        out[4] = (char)(33 + clamp(col, 0, 222));
        out[5] = (char)(33 + clamp(row, 0, 222));
        return 6;
    }
    return (size_t)snprintf(out, 40, "\033[<%d;%d;%d%c", code, col + 1, row + 1, release ? 'm' : 'M');
}

/* Check decoded characters. A continuation byte can look like a control. */
static int printable(const char* p, size_t n, uint32_t c)
{
    return c >= 32 && (c < 127 || c > 159) && (c != GUI_REPLACEMENT || (n == 3 && !memcmp(p, "\357\277\275", 3)))
           && c != 0x061c && c != 0x200e && c != 0x200f && (c < 0x2028 || c > 0x202e) && (c < 0x2066 || c > 0x2069);
}

static int safe_target(const char* text)
{
    size_t left = strlen(text);
    while (left)
    {
        uint32_t c;
        size_t n = gui_utf8_next(text, left, &c);
        if (!printable(text, n, c))
        {
            return 0;
        }
        text += n;
        left -= n;
    }
    return 1;
}

static void osc_dispatch(vt* term)
{
    term->osc[term->osc_length] = 0;
    if (!term->osc_overflow && (!strcmp(term->osc, "10;?") || !strcmp(term->osc, "11;?")))
    {
        unsigned rgb = term->osc[1] == '0' ? OK_THEME_TERM_FG : OK_THEME_TERM_BG;
        char reply[40];
        snprintf(
            reply,
            sizeof(reply),
            "\033]1%c;rgb:%04x/%04x/%04x\033\\",
            term->osc[1],
            (rgb >> 16) * 257,
            ((rgb >> 8) & 255) * 257,
            (rgb & 255) * 257
        );
        respond(term, reply);
        return;
    }
    if (!term->osc_overflow && !strncmp(term->osc, "7;file:///", 10) && strlen(term->osc + 9) < sizeof(term->directory)
        && safe_target(term->osc + 9))
    {
        strcpy(term->directory, term->osc + 9);
    }
    if (!strncmp(term->osc, "8;", 2))
    {
        term->link = 0;
        const char* uri = strchr(term->osc + 2, ';');
        if (!term->osc_overflow && uri && *++uri && strlen(uri) < sizeof(term->links[0]) && safe_target(uri))
        {
            if (!++term->last_link)
            {
                ++term->last_link;
            }
            term->link = term->last_link;
            strcpy(term->links[term->link % VT_LINKS], uri);
        }
        return;
    }
    if (!term->osc_overflow && !strncmp(term->osc, "52;", 3))
    {
        const char* p = term->osc + 3;
        if (*p == 'c')
        {
            ++p;
        }
        if (*p == ';')
        {
            clipboard_request(term, p + 1);
        }
        return;
    }
    if (!term->osc_overflow && (term->osc[0] == '0' || term->osc[0] == '2') && term->osc[1] == ';')
    {
        size_t length = 0;
        const char* p = term->osc + 2;
        size_t left = strlen(p);
        while (left)
        {
            uint32_t c;
            size_t n = gui_utf8_next(p, left, &c);
            if (printable(p, n, c))
            {
                if (length + n >= sizeof(term->title))
                {
                    break;
                }
                memcpy(term->title + length, p, n);
                length += n;
            }
            p += n;
            left -= n;
        }
        term->title[length] = 0;
    }
}

static void control(vt* term, uint32_t c)
{
    switch (c)
    {
        case 0x07:
            break; /* BEL */
        case 0x08:
            if (term->x > 0)
            {
                --term->x;
                if (term->x && !row_of(term, term->y)[term->x].width)
                {
                    --term->x;
                }
            }
            term->printed_edge = term->wrap_pending = 0;
            break;
        case 0x09:
        {
            int col = term->x + 1;
            while (col < term->cols - 1 && !term->tabs[col])
            {
                ++col;
            }
            move_to(term, col, term->y);
            break;
        }
        case 0x0a:
        case 0x0b:
        case 0x0c:
            if (term->newline)
            {
                term->x = 0;
            }
            linefeed(term);
            break;
        case 0x0e:
        case 0x0f:
            term->charset = c == 0x0e;
            break;
        case 0x0d:
            term->x = 0;
            term->printed_edge = term->wrap_pending = 0;
            break;
        case 0x1b:
            term->state = ESCAPE;
            break;
        default:
            break;
    }
}

static void escape(vt* term, uint8_t byte)
{
    term->state = GROUND;
    switch (byte)
    {
        case '[':
            term->state = CSI;
            term->param_count = 0;
            term->private_marker = 0;
            term->intermediate = 0;
            memset(term->params, 0, sizeof(term->params));
            memset(term->colon, 0, sizeof(term->colon));
            break;
        case ']':
            term->state = OSC;
            term->osc_length = term->osc_overflow = 0;
            break;
        case 'P':
        case 'X':
        case '^':
        case '_':
            term->dcs = byte == 'P';
            term->osc_length = term->osc_overflow = 0;
            term->state = STRING;
            break;
        case 'N':
        case 'O':
            term->single_shift = byte == 'N' ? 2 : 3;
            break;
        case 'n':
        case 'o':
            term->charset = byte == 'n' ? 2 : 3;
            break;
        case 'Z':
            respond(term, "\033[?1;2c");
            break;
        case '7':
            save_cursor(term);
            break;
        case '8':
            restore_cursor(term);
            break;
        case 'D':
            linefeed(term);
            break;
        case 'E':
            term->x = 0;
            linefeed(term);
            break;
        case 'M':
            reverse_index(term);
            break;
        case 'H':
            term->tabs[term->x] = 1;
            break;
        case 'c':
            full_reset(term);
            break;
        case 0x1b:
            term->state = ESCAPE;
            break;
        default:
            if (byte >= 0x20 && byte <= 0x2f)
            {
                term->designate = byte >= '(' && byte <= '+' ? byte - '(' : -1;
                term->state = ESCAPE_SKIP;
            }
            break; /* '=', '>', '\\' and the rest */
    }
}

static void csi_byte(vt* term, uint8_t byte)
{
    if (byte >= 0x40 && byte <= 0x7e)
    {
        term->state = GROUND;
        if (byte == 'm' || !memchr(term->colon, 1, term->param_count))
        {
            csi_dispatch(term, (char)byte);
        }
    }
    else if (term->intermediate)
    {
        term->state = CSI_IGNORE;
    }
    else if (byte >= 0x20 && byte <= 0x2f)
    {
        term->intermediate = (char)byte;
    }
    else if (byte >= '0' && byte <= '9')
    {
        if (!term->param_count)
        {
            term->param_count = 1;
        }
        int* value = &term->params[term->param_count - 1];
        *value = clamp(*value * 10 + byte - '0', 0, 65535);
    }
    else if (byte == ';' || byte == ':')
    {
        /* Each separator starts a field, even immediately before the final. */
        if (!term->param_count)
        {
            term->param_count = 1;
        }
        if (term->param_count == VT_PARAMS)
        {
            term->state = CSI_IGNORE;
            return;
        }
        term->colon[term->param_count++] = byte == ':';
    }
    else if (byte >= '<' && byte <= '?' && !term->private_marker && !term->param_count)
    {
        term->private_marker = (char)byte;
    }
    else
    {
        term->state = CSI_IGNORE;
    }
}

static void colour_status(char out[24], unsigned field, unsigned colour)
{
    if (colour == VT_DEFAULT)
    {
        out[0] = 0;
    }
    else if (colour & VT_DIRECT)
    {
        snprintf(out, 24, ";%u;2;%u;%u;%u", field, (colour >> 16) & 255, (colour >> 8) & 255, colour & 255);
    }
    else
    {
        snprintf(out, 24, ";%u;5;%u", field, colour);
    }
}

static void status_string(vt* term)
{
    if (!term->dcs || term->osc_overflow || term->osc_length < 2 || memcmp(term->osc, "$q", 2))
    {
        return;
    }
    char reply[96];
    term->osc[term->osc_length] = 0;
    if (!strcmp(term->osc + 2, "m"))
    {
        char fg[24], bg[24];
        colour_status(fg, 38, term->fg);
        colour_status(bg, 48, term->bg);
        static const char* underline[] = {"", ";4", ";4:2", ";4:3", ";4:4", ";4:5"};
        snprintf(
            reply,
            sizeof(reply),
            "\033P1$r0%s%s%s%s%s%s%sm\033\\",
            term->attrs & VT_BOLD ? ";1" : "",
            term->attrs & VT_ITALIC ? ";3" : "",
            underline[term->underline],
            term->attrs & VT_REVERSE ? ";7" : "",
            term->attrs & VT_STRIKE ? ";9" : "",
            fg,
            bg
        );
    }
    else if (!strcmp(term->osc + 2, " q"))
    {
        snprintf(reply, sizeof(reply), "\033P1$r%d q\033\\", term->cursor_shape);
    }
    else if (!strcmp(term->osc + 2, "r"))
    {
        snprintf(reply, sizeof(reply), "\033P1$r%d;%dr\033\\", term->top + 1, term->bottom + 1);
    }
    else
    {
        strcpy(reply, "\033P0$r\033\\");
    }
    respond(term, reply);
}

void vt_write(vt* term, const uint8_t* data, size_t length)
{
    for (size_t index = 0; index < length; ++index)
    {
        uint8_t byte = data[index];
        ++term->bytes;
        term->carriage_return = term->state == GROUND && byte == '\r';
        if (term->state != GROUND && (byte == 0x18 || byte == 0x1a))
        {
            term->state = GROUND;
            continue;
        }
        if (term->state == ESCAPE || term->state == ESCAPE_SKIP || term->state == CSI || term->state == CSI_IGNORE)
        {
            if (byte < 0x20 || byte == 0x7f)
            {
                control(term, byte);
                continue;
            }
        }
        switch (term->state)
        {
            case GROUND:
            {
                /* A plain run cannot split a wide cell or cross a pending
                 * wrap, and a prefix before it would take its first letter.
                 * Leave these boundaries to the general printer. */
                const int set = term->graphics[term->charset];
                if (byte >= 32 && byte < 127 && !term->utf8.need && !term->insert_mode && !term->wrap_pending
                    && !term->single_shift && (!set || set == 'B') && term->x < term->cols - 1
                    && (!term->x || row_of(term, term->y)[term->x - 1].codepoint < 0x300))
                {
                    vt_cell* line = row_of(term, term->y);
                    vt_cell cell = {
                        .width = 1,
                        .fg = term->fg,
                        .bg = term->bg,
                        .attrs = term->attrs,
                        .underline = term->underline,
                        .link = term->link
                    };
                    gui_grapheme_feed(&cell.grapheme, byte);
                    int x = term->x;
                    size_t next = index;
                    while (x < term->cols - 1 && line[x].width == 1 && next < length && data[next] >= 32
                           && data[next] < 127)
                    {
                        cell.codepoint = data[next++];
                        line[x++] = cell;
                    }
                    if (next != index)
                    {
                        term->x = x;
                        term->last_printed = cell.codepoint;
                        memset(term->last_marks, 0, sizeof(term->last_marks));
                        term->bytes += next - index - 1;
                        index = next - 1;
                        break;
                    }
                }
                uint32_t out[2];
                int produced = gui_utf8_feed(&term->utf8, byte, out);
                for (int item = 0; item < produced; ++item)
                {
                    if (out[item] < 0x20 || (out[item] >= 0x7f && out[item] <= 0x9f))
                    {
                        control(term, out[item]);
                        if (term->state != GROUND)
                        {
                            gui_utf8_reset(&term->utf8);
                            break;
                        }
                    }
                    else
                    {
                        print(term, out[item], 0);
                    }
                }
                break;
            }
            case ESCAPE:
                escape(term, byte);
                break;
            case ESCAPE_SKIP:
                if (byte >= 0x20 && byte <= 0x2f)
                {
                    term->designate = -1;
                    break;
                }
                if (term->designate >= 0 && (byte == '0' || byte == 'B' || byte == 'A'))
                {
                    term->graphics[term->designate] = byte;
                }
                term->state = GROUND;
                break;
            case CSI_IGNORE:
                if (byte >= 0x40 && byte <= 0x7e)
                {
                    term->state = GROUND;
                }
                break;
            case CSI:
                csi_byte(term, byte);
                break;
            case OSC:
                if (byte == 0x07)
                {
                    osc_dispatch(term);
                    term->state = GROUND;
                }
                else if (byte == 0x1b)
                {
                    term->state = OSC_ESCAPE;
                }
                else if (byte && term->osc_length + 1 < sizeof(term->osc))
                {
                    term->osc[term->osc_length++] = (char)byte;
                }
                else
                {
                    term->osc_overflow = 1;
                }
                break;
            case OSC_ESCAPE:
                if (byte == '\\')
                {
                    osc_dispatch(term);
                }
                else if (term->osc_length >= 2 && !memcmp(term->osc, "8;", 2))
                {
                    term->link = 0;
                }
                term->state = GROUND;
                if (byte != '\\')
                {
                    escape(term, byte);
                }
                break;
            case STRING:
                if (byte == 0x1b)
                {
                    term->state = STRING_ESCAPE;
                }
                else if (!term->dcs && byte == 0x07)
                {
                    term->state = GROUND;
                }
                else if (term->dcs && byte && term->osc_length + 1 < sizeof(term->osc))
                {
                    term->osc[term->osc_length++] = (char)byte;
                }
                else
                {
                    term->osc_overflow = 1;
                }
                break;
            case STRING_ESCAPE:
                /* reset must also recover a terminal left inside a control string. */
                if (byte == 'c')
                {
                    full_reset(term);
                }
                else if (byte == '\\')
                {
                    status_string(term);
                    term->state = GROUND;
                }
                else
                {
                    term->osc_overflow = 1;
                    term->state = byte == 0x1b ? STRING_ESCAPE : STRING;
                }
                break;
        }
    }
}

const vt_cell* vt_view_cell(const vt* term, int view, int row, int col)
{
    if (view > term->history_count)
    {
        view = term->history_count;
    }
    if (view <= 0)
    {
        return term->screen + (size_t)row * (size_t)term->cols + col;
    }
    int line = term->history_count - view + row;
    if (line < term->history_count)
    {
        int slot = (term->history_head + line) % VT_SCROLLBACK;
        return term->history + (size_t)slot * (size_t)term->cols + col;
    }
    return term->screen + (size_t)(line - term->history_count) * (size_t)term->cols + col;
}

const vt_cell* vt_line(const vt* term, long long line)
{
    long long screen = (long long)term->history_total, first = screen - term->history_count;
    if (line < first || line >= screen + term->rows)
    {
        return NULL;
    }
    if (line < screen)
    {
        int slot = (int)((term->history_head + (line - first)) % VT_SCROLLBACK);
        return term->history + (size_t)slot * (size_t)term->cols;
    }
    return term->screen + (size_t)(line - screen) * (size_t)term->cols;
}

size_t vt_cell_text(const vt_cell* cell, char out[VT_CELL_BYTES])
{
    size_t used = (size_t)gui_utf8_encode(cell->codepoint ? cell->codepoint : ' ', out);
    for (int i = 0; i < VT_MARKS && cell->marks[i]; ++i)
    {
        used += (size_t)gui_utf8_encode(cell->marks[i], out + used);
    }
    return used;
}

size_t vt_row_text(
    const vt* term,
    int view,
    int row,
    char* out,
    size_t capacity,
    int* wide,
    int wide_capacity,
    int* wide_count
)
{
    size_t length = 0, trimmed = 0;
    *wide_count = 0;
    for (int col = 0; col < term->cols; ++col)
    {
        const vt_cell* cell = vt_view_cell(term, view, row, col);
        if (cell->width == 0)
        {
            continue;
        }
        if (cell->width == 2 && *wide_count < wide_capacity)
        {
            wide[(*wide_count)++] = col;
        }
        char bytes[VT_CELL_BYTES];
        size_t used = vt_cell_text(cell, bytes);
        if (length + used >= capacity)
        {
            break;
        }
        memcpy(out + length, bytes, used);
        length += used;
        if (cell->codepoint != ' ' || cell->marks[0])
        {
            trimmed = length;
        }
    }
    if (capacity)
    {
        out[trimmed] = 0;
    }
    return trimmed;
}

size_t vt_key_bytes(const gui_key* key, int app_cursor, char out[16])
{
    const char* text = NULL;
    switch (key->sym)
    {
        case GUI_KEY_CHAR:
        {
            size_t length = 0;
            char c = key->utf8[0];
            if (key->mods & GUI_MOD_ALT)
            {
                out[length++] = 0x1b;
            }
            if ((key->mods & GUI_MOD_CTRL) && key->utf8[1] == 0)
            {
                if (c >= 'a' && c <= 'z')
                {
                    c = (char)(c - 'a' + 1);
                }
                else if (c >= '@' && c <= '_')
                {
                    c = (char)(c - '@');
                }
                else if (c == ' ')
                {
                    c = 0;
                }
                else if (c == '?')
                {
                    c = 0x7f;
                }
                out[length++] = c;
                return length;
            }
            size_t add = strlen(key->utf8);
            memcpy(out + length, key->utf8, add);
            return length + add;
        }
        case GUI_KEY_ENTER:
            text = "\r";
            break;
        case GUI_KEY_BACKSPACE:
            text = key->mods & GUI_MOD_ALT ? "\x1b\x7f" : "\x7f";
            break;
        case GUI_KEY_TAB:
            text = (key->mods & GUI_MOD_SHIFT) ? "\x1b[Z" : "\t";
            break;
        case GUI_KEY_ESCAPE:
            text = "\x1b";
            break;
        case GUI_KEY_UP:
            text = app_cursor ? "\x1bOA" : "\x1b[A";
            break;
        case GUI_KEY_DOWN:
            text = app_cursor ? "\x1bOB" : "\x1b[B";
            break;
        case GUI_KEY_RIGHT:
            text = app_cursor ? "\x1bOC" : "\x1b[C";
            break;
        case GUI_KEY_LEFT:
            text = app_cursor ? "\x1bOD" : "\x1b[D";
            break;
        case GUI_KEY_HOME:
            text = app_cursor ? "\x1bOH" : "\x1b[H";
            break;
        case GUI_KEY_END:
            text = app_cursor ? "\x1bOF" : "\x1b[F";
            break;
        case GUI_KEY_INSERT:
            text = "\x1b[2~";
            break;
        case GUI_KEY_DELETE:
            text = "\x1b[3~";
            break;
        case GUI_KEY_PAGE_UP:
            text = "\x1b[5~";
            break;
        case GUI_KEY_PAGE_DOWN:
            text = "\x1b[6~";
            break;
        case GUI_KEY_F1:
            text = "\x1bOP";
            break;
        case GUI_KEY_F2:
            text = "\x1bOQ";
            break;
        case GUI_KEY_F3:
            text = "\x1bOR";
            break;
        case GUI_KEY_F4:
            text = "\x1bOS";
            break;
        case GUI_KEY_F5:
            text = "\x1b[15~";
            break;
        case GUI_KEY_F6:
            text = "\x1b[17~";
            break;
        case GUI_KEY_F7:
            text = "\x1b[18~";
            break;
        case GUI_KEY_F8:
            text = "\x1b[19~";
            break;
        case GUI_KEY_F9:
            text = "\x1b[20~";
            break;
        case GUI_KEY_F10:
            text = "\x1b[21~";
            break;
        case GUI_KEY_F11:
            text = "\x1b[23~";
            break;
        case GUI_KEY_F12:
            text = "\x1b[24~";
            break;
        default:
            return 0;
    }
    size_t length = strlen(text);
    memcpy(out, text, length);
    return length;
}
