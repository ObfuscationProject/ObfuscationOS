/* The terminal's VT100/xterm subset (vt.h, docs/DESKTOP_APPS.md). */
#include "vt.h"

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
    term->attrs = 0;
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
    term->primary = calloc(cells, sizeof(vt_cell));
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
    free(term->primary);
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

static void print(vt* term, uint32_t codepoint)
{
    int width = gui_wcwidth(codepoint);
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
    vt_cell cell =
        {.codepoint = codepoint, .width = (uint8_t)width, .fg = term->fg, .bg = term->bg, .attrs = term->attrs};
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
}

static void restore_cursor(vt* term)
{
    move_to(term, term->saved_x, term->saved_y);
    term->fg = term->saved_fg;
    term->bg = term->saved_bg;
    term->attrs = term->saved_attrs;
}

static void use_alternate(vt* term, int on, int save)
{
    if (on == term->alternate_active)
    {
        return;
    }
    if (on)
    {
        if (save)
        {
            save_cursor(term);
        }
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
            restore_cursor(term);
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
        term->attrs = 0;
        return;
    }
    for (int index = 0; index < term->param_count; ++index)
    {
        int value = term->params[index];
        if (value == 0)
        {
            term->fg = term->bg = VT_DEFAULT;
            term->attrs = 0;
        }
        else if (value == 1)
        {
            term->attrs |= VT_BOLD;
        }
        else if (value == 4)
        {
            term->attrs |= VT_UNDERLINE;
        }
        else if (value == 7)
        {
            term->attrs |= VT_REVERSE;
        }
        else if (value == 22)
        {
            term->attrs &= (uint8_t)~VT_BOLD;
        }
        else if (value == 24)
        {
            term->attrs &= (uint8_t)~VT_UNDERLINE;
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
        else if (value == 38 || value == 48)
        {
            /* 38;5;N and 38;2;R;G;B: indexed colours below 16 are kept;
             * other colours map to the default (no 256-colour palette). */
            uint8_t colour = VT_DEFAULT;
            if (index + 2 < term->param_count && term->params[index + 1] == 5)
            {
                if (term->params[index + 2] < 16)
                {
                    colour = (uint8_t)term->params[index + 2];
                }
                index += 2;
            }
            else if (index + 4 < term->param_count && term->params[index + 1] == 2)
            {
                index += 4;
            }
            else
            {
                index = term->param_count;
            }
            if (value == 38)
            {
                term->fg = colour;
            }
            else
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
        return; /* e.g. DECSCUSR (CSI Ps SP q): accepted, ignored */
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
            for (int step = 0; step < n; ++step)
            {
                int col = term->x + 1;
                while (col < term->cols - 1 && !term->tabs[col])
                {
                    ++col;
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
            for (int step = 0; step < n && term->last_printed; ++step)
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

static void osc_dispatch(vt* term)
{
    term->osc[term->osc_length] = 0;
    if ((term->osc[0] == '0' || term->osc[0] == '2') && term->osc[1] == ';')
    {
        size_t length = 0;
        for (const char* p = term->osc + 2; *p && length + 1 < sizeof(term->title); ++p)
        {
            if ((unsigned char)*p >= 0x20)
            {
                term->title[length++] = *p;
            }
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
            break;
        case ']':
            term->state = OSC;
            term->osc_length = 0;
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
            if (term->param_count < 16)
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
        if (!term->param_started && term->param_count < 16)
        {
            ++term->param_count; /* an empty parameter */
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
                else if (term->osc_length + 1 < sizeof(term->osc))
                {
                    term->osc[term->osc_length++] = (char)byte;
                }
                break;
            case OSC_ESCAPE:
                osc_dispatch(term);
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
