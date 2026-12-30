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
    term->x = term->y = term->wrap_pending = 0;
    term->saved_x = term->saved_y = 0;
    term->fg = term->bg = VT_DEFAULT;
    term->attrs = term->underline = term->saved_underline = 0;
    ++term->mouse_epoch;
    term->cursor_shape = term->mouse = term->sgr_mouse = term->focus_events = term->synchronized = 0;
    term->graphics[0] = term->graphics[1] = term->charset = 0;
    term->link = term->clipboard_pending = 0;
    term->last_printed = 0;
    term->saved_fg = term->saved_bg = VT_DEFAULT;
    term->saved_attrs = 0;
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

static void scroll_up(vt* term, int top, int bottom, int count)
{
    if (count > bottom - top + 1)
    {
        count = bottom - top + 1;
    }
    for (int step = 0; step < count; ++step)
    {
        if (top == 0 && !term->alternate_active)
        {
            push_history(term, 0);
            /* Slide through spare rows, compacting only once per screenful. */
            if (bottom == term->rows - 1)
            {
                term->primary += term->cols;
                size_t cells = (size_t)bottom * term->cols;
                if (term->primary >= term->storage + cells + term->cols)
                {
                    memmove(term->storage, term->primary, cells * sizeof(vt_cell));
                    term->primary = term->storage;
                }
                term->screen = term->primary;
                clear_cells(term, bottom, 0, term->cols);
                continue;
            }
        }
        memmove(
            row_of(term, top),
            row_of(term, top + 1),
            (size_t)(bottom - top) * (size_t)term->cols * sizeof(vt_cell)
        );
        clear_cells(term, bottom, 0, term->cols);
    }
}

static void scroll_down(vt* term, int top, int bottom, int count)
{
    if (count > bottom - top + 1)
    {
        count = bottom - top + 1;
    }
    for (int step = 0; step < count; ++step)
    {
        memmove(
            row_of(term, top + 1),
            row_of(term, top),
            (size_t)(bottom - top) * (size_t)term->cols * sizeof(vt_cell)
        );
        clear_cells(term, top, 0, term->cols);
    }
}

static void linefeed(vt* term)
{
    term->wrap_pending = 0;
    if (term->y == term->bottom)
    {
        scroll_up(term, term->top, term->bottom, 1);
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
    int cx = term->alternate_active ? term->primary_x : term->x;
    int cy = term->alternate_active ? term->primary_y : term->y;
    int pending = term->alternate_active ? term->primary_wrap : term->wrap_pending;
    /* A resize can split CR LF across PTY reads. Anchor the returned cursor
     * to the end of its row during reflow, then restore column zero. */
    int returned = !term->alternate_active && term->carriage_return;
    int last = term->rows - 1;
    while (last > cy && !used_columns(term->primary + last * term->cols, term->cols))
    {
        --last;
    }
    int cursor = -1, column = 0;
    for (int row = -term->history_count; row <= last; ++row)
    {
        const vt_cell* line =
            row < 0 ? vt_line(term, (long long)term->history_total + row) : term->primary + row * term->cols;
        int used = used_columns(line, term->cols);
        int anchor = row == cy ? (returned ? used : cx + pending) : -1;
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
    term->history_total = term->history_total - term->history_count + next->history_total;
    term->history_count = next->history_count;
    term->history_head = next->history_head;
    term->cols = cols;
    term->rows = rows;
    term->top = 0;
    term->bottom = rows - 1;
    if (returned)
    {
        column = 0;
    }
    term->primary_x = column == cols ? cols - 1 : column;
    term->primary_y = cursor < (int)next->history_total ? 0 : cursor - (int)next->history_total;
    term->primary_wrap = column == cols && term->autowrap;
    if (!term->alternate_active)
    {
        term->x = term->primary_x;
        term->y = term->primary_y;
        term->wrap_pending = term->primary_wrap;
    }
    else
    {
        /* Preserve the insertion point after the last retained glyph even
         * when a formerly interior column becomes the new right edge. */
        int insertion = term->x + term->wrap_pending;
        term->wrap_pending = term->y < rows && insertion == cols && term->autowrap;
        term->x = insertion;
        if (term->x >= cols)
        {
            term->x = cols - 1;
        }
        if (term->y >= rows)
        {
            term->y = rows - 1;
        }
    }
    free(next);
    return 0;
}

static void reverse_index(vt* term)
{
    term->wrap_pending = 0;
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
    term->y = clamp(y, 0, term->rows - 1);
    term->wrap_pending = 0;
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
    break_wide(term, line, term->x);
    break_wide(term, line, term->x + count - 1);
    line[term->cols - 1].attrs &= (uint8_t)~(VT_WRAPPED | VT_WRAP_PAD);
    memmove(line + term->x, line + term->x + count, (size_t)(term->cols - term->x - count) * sizeof(vt_cell));
    for (int col = term->cols - count; col < term->cols; ++col)
    {
        line[col] = blank(term);
    }
}

int vt_width(uint32_t c)
{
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

static void print(vt* term, uint32_t codepoint)
{
    if (term->graphics[term->charset] && codepoint >= 96 && codepoint <= 126)
    {
        static const uint32_t graphics[] = {U'◆', U'▒', U'␉', U'␌', U'␍', U'␊', U'°', U'±', U'␤', U'␋', U'┘',
                                            U'┐', U'┌', U'└', U'┼', U'⎺', U'⎻', U'─', U'⎼', U'⎽', U'├', U'┤',
                                            U'┴', U'┬', U'│', U'≤', U'≥', U'π', U'≠', U'£', U'·'};
        codepoint = graphics[codepoint - 96];
    }
    int width = vt_width(codepoint);
    if (width <= 0)
    {
        /* A pending wrap still belongs to the last glyph on this row. */
        int col = term->wrap_pending ? term->x : term->x - 1;
        if (width == 0 && col >= 0)
        {
            vt_cell* cell = row_of(term, term->y) + col;
            if (!cell->width && col > 0)
            {
                --cell;
            }
            for (int i = 0; i < VT_MARKS; ++i)
            {
                if (!cell->marks[i])
                {
                    cell->marks[i] = codepoint;
                    break;
                }
            }
        }
        return;
    }
    if (term->wrap_pending && term->autowrap)
    {
        row_of(term, term->y)[term->cols - 1].attrs |= VT_WRAPPED;
        term->x = 0;
        linefeed(term);
    }
    term->wrap_pending = 0;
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
    line[term->x] = cell;
    if (width == 2)
    {
        cell.codepoint = 0;
        cell.width = 0;
        line[term->x + 1] = cell;
    }
    term->last_printed = codepoint;
    term->x += width;
    if (term->x >= term->cols)
    {
        term->x = term->cols - 1;
        term->wrap_pending = term->autowrap;
    }
}

static void save_cursor(vt* term)
{
    term->saved_x = term->x;
    term->saved_y = term->y;
    term->saved_fg = term->fg;
    term->saved_bg = term->bg;
    term->saved_attrs = term->attrs;
    term->saved_underline = term->underline;
}

static void restore_cursor(vt* term)
{
    move_to(term, term->saved_x, term->saved_y);
    term->fg = term->saved_fg;
    term->bg = term->saved_bg;
    term->attrs = term->saved_attrs;
    term->underline = term->saved_underline;
}

static void use_alternate(vt* term, int on, int save)
{
    if (on == term->alternate_active)
    {
        return;
    }
    if (on)
    {
        term->primary_x = term->x;
        term->primary_y = term->y;
        term->primary_wrap = term->wrap_pending;
        term->primary_fg = term->fg;
        term->primary_bg = term->bg;
        term->primary_underline = term->underline;
        term->primary_attrs = term->attrs;
        term->wrap_pending = 0;
        term->screen = term->alternate;
        term->alternate_active = 1;
        for (int row = 0; row < term->rows; ++row)
        {
            clear_cells(term, row, 0, term->cols);
        }
    }
    else
    {
        term->screen = term->primary;
        term->alternate_active = 0;
        if (save)
        {
            move_to(term, term->primary_x, term->primary_y);
            term->wrap_pending = term->primary_wrap;
            term->fg = term->primary_fg;
            term->bg = term->primary_bg;
            term->underline = term->primary_underline;
            term->attrs = term->primary_attrs;
        }
    }
}

static void full_reset(vt* term)
{
    use_alternate(term, 0, 0);
    reset_state(term);
    for (int row = 0; row < term->rows; ++row)
    {
        clear_cells(term, row, 0, term->cols);
    }
    term->title[0] = 0;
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
                case 7:
                    term->autowrap = on;
                    if (!on)
                    {
                        term->wrap_pending = 0;
                    }
                    break;
                case 25:
                    term->cursor_visible = on;
                    break;
                case 47:
                case 1047:
                    use_alternate(term, on, 0);
                    break;
                case 1049:
                    use_alternate(term, on, 1);
                    break;
                case 1000:
                case 1002:
                case 1003:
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
        for (int row = 0; row < term->rows; ++row)
        {
            clear_cells(term, row, 0, term->cols);
        }
    }
    else if (mode == 3)
    {
        term->history_count = 0;
        term->history_head = 0;
    }
}

static void csi_dispatch(vt* term, char final)
{
    char reply[32];
    int n = param(term, 0, 1);
    if (term->intermediate)
    {
        if (term->intermediate == ' ' && final == 'q' && n <= 6)
        {
            term->cursor_shape = param(term, 0, 0);
        }
        if (term->private_marker == '?' && term->intermediate == '$' && final == 'p' && n == 2026)
        {
            respond(term, term->synchronized ? "\033[?2026;1$y" : "\033[?2026;2$y");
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
            term->wrap_pending = 0;
            break;
        case 'A':
            move_to(term, term->x, term->y - n);
            break;
        case 'B':
        case 'e':
            move_to(term, term->x, term->y + n);
            break;
        case 'C':
        case 'a':
            move_to(term, term->x + n, term->y);
            break;
        case 'D':
            move_to(term, term->x - n, term->y);
            break;
        case 'E':
            move_to(term, 0, term->y + n);
            break;
        case 'F':
            move_to(term, 0, term->y - n);
            break;
        case 'G':
        case '`':
            move_to(term, n - 1, term->y);
            break;
        case 'H':
        case 'f':
            move_to(term, param(term, 1, 1) - 1, n - 1);
            break;
        case 'I':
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
            erase_display(term, term->param_count ? term->params[0] : 0);
            term->wrap_pending = 0;
            break;
        case 'K':
        {
            int mode = term->param_count ? term->params[0] : 0;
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
            term->wrap_pending = 0;
            break;
        }
        case 'L':
            if (term->y >= term->top && term->y <= term->bottom)
            {
                scroll_down(term, term->y, term->bottom, n);
            }
            term->x = 0;
            term->wrap_pending = 0;
            break;
        case 'M':
            if (term->y >= term->top && term->y <= term->bottom)
            {
                /* Deleted lines never enter the scrollback. */
                int saved = term->alternate_active;
                term->alternate_active = 1;
                scroll_up(term, term->y, term->bottom, n);
                term->alternate_active = saved;
            }
            term->x = 0;
            term->wrap_pending = 0;
            break;
        case 'P':
            delete_chars(term, n);
            term->wrap_pending = 0;
            break;
        case 'S':
            scroll_up(term, term->top, term->bottom, n);
            break;
        case 'T':
            scroll_down(term, term->top, term->bottom, n);
            break;
        case 'X':
            clear_cells(term, term->y, term->x, term->x + n);
            term->wrap_pending = 0;
            break;
        case 'b':
            for (int step = 0; step < n && step < term->cols * term->rows && term->last_printed; ++step)
            {
                print(term, term->last_printed);
            }
            break;
        case 'd':
            move_to(term, term->x, n - 1);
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
            if (term->private_marker)
            {
                break;
            }
            if (param(term, 0, 0) == 5)
            {
                respond(term, "\x1b[0n");
            }
            else if (param(term, 0, 0) == 6)
            {
                snprintf(reply, sizeof(reply), "\x1b[%d;%dR", term->y + 1, term->x + 1);
                respond(term, reply);
            }
            break;
        case 'c':
            if (!term->private_marker && param(term, 0, 0) == 0)
            {
                respond(term, "\x1b[?1;2c");
            }
            else if (term->private_marker == '>')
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
            break; /* t, Z and the rest: accepted, ignored */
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
    if (!term->mouse || !term->sgr_mouse || (mods & GUI_MOD_SHIFT) || row < 0 || row >= term->rows || col < 0
        || col >= term->cols || (motion && (term->mouse == 1000 || (term->mouse == 1002 && button == 3))))
    {
        return 0;
    }
    int code = button | (motion ? 32 : 0) | (mods & GUI_MOD_CTRL ? 16 : 0) | (mods & GUI_MOD_ALT ? 8 : 0);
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
    if ((term->osc[0] == '0' || term->osc[0] == '2') && term->osc[1] == ';')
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
            }
            term->wrap_pending = 0;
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
            linefeed(term);
            break;
        case 0x0e:
        case 0x0f:
            term->charset = c == 0x0e;
            break;
        case 0x0d:
            term->x = 0;
            term->wrap_pending = 0;
            break;
        case 0x1b:
            term->state = ESCAPE;
            break;
        default:
            break; /* SO, SI and the rest are ignored */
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
            term->param_started = 0;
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
            term->state = STRING;
            break;
        case '(':
        case ')':
        case '*':
        case '+':
        case '#':
        case '%':
            term->designate = byte == '(' ? 0 : byte == ')' ? 1 : -1;
            term->state = ESCAPE_SKIP;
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
            break; /* '=', '>', '\\' and the rest */
    }
}

static void csi_byte(vt* term, uint8_t byte)
{
    if (byte >= '0' && byte <= '9')
    {
        if (!term->param_started)
        {
            if (term->param_count < VT_PARAMS)
            {
                ++term->param_count;
            }
            term->param_started = 1;
        }
        int* value = &term->params[term->param_count - 1];
        if (*value < 10000)
        {
            *value = *value * 10 + (byte - '0');
        }
    }
    else if (byte == ';' || byte == ':')
    {
        if (!term->param_started && term->param_count < VT_PARAMS)
        {
            ++term->param_count; /* an empty parameter */
        }
        if (term->param_count < VT_PARAMS)
        {
            term->colon[term->param_count] = byte == ':';
        }
        term->param_started = 0;
    }
    else if (byte >= '<' && byte <= '?')
    {
        term->private_marker = (char)byte;
    }
    else if (byte >= 0x20 && byte <= 0x2f)
    {
        term->intermediate = (char)byte;
    }
    else if (byte >= 0x40 && byte <= 0x7e)
    {
        term->state = GROUND;
        csi_dispatch(term, (char)byte);
    }
    else if (byte == 0x1b)
    {
        term->state = ESCAPE;
    }
    else if (byte < 0x20)
    {
        control(term, byte); /* C0 controls execute inside a CSI */
    }
}

void vt_write(vt* term, const uint8_t* data, size_t length)
{
    for (size_t index = 0; index < length; ++index)
    {
        uint8_t byte = data[index];
        ++term->bytes;
        term->carriage_return = term->state == GROUND && byte == '\r';
        switch (term->state)
        {
            case GROUND:
            {
                uint32_t out[2];
                int produced = gui_utf8_feed(&term->utf8, byte, out);
                for (int item = 0; item < produced; ++item)
                {
                    if (out[item] < 0x20 || out[item] == 0x7f)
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
                        print(term, out[item]);
                    }
                }
                break;
            }
            case ESCAPE:
                escape(term, byte);
                break;
            case ESCAPE_SKIP:
                if (term->designate >= 0)
                {
                    term->graphics[term->designate] = byte == '0';
                }
                term->state = byte == 0x1b ? ESCAPE : GROUND;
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
                else if (byte == 0x07)
                {
                    term->state = GROUND;
                }
                break;
            case STRING_ESCAPE:
                /* reset must also recover a terminal left inside a control string. */
                if (byte == 'c')
                {
                    full_reset(term);
                }
                else
                {
                    term->state = byte == '\\' ? GROUND : byte == 0x1b ? STRING_ESCAPE : STRING;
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
