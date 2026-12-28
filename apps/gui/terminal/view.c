/* The terminal window's drawing (view.h). */
#include "view.h"

#include <string.h>

/* The ANSI colours on night ink: red is cinnabar, yellow gamboge, white
 * the terminal's paper-toned text; the rest are muted to sit with them. */
static const uint32_t palette[17] = {
    0x161a24,
    0xc8402a,
    0x6f9a5b,
    0xe3a93b,
    0x5b7fb0,
    0x9d6b9e,
    0x5f9ea0,
    0xc9c3b6,
    0x8a8f9c,
    0xe0614a,
    0x8fbf77,
    0xf2c46a,
    0x7fa2d4,
    0xbf8fbf,
    0x84c2c4,
    0xfffcf5,
    0x000000, /* VT_DEFAULT: replaced below */
};

#define DEFAULT_FG OK_THEME_TERM_FG
#define DEFAULT_BG OK_THEME_TERM_BG

void term_view_init(term_view* view, gui_chrome* chrome, gui_fontset* mono, int cols, int rows)
{
    memset(view, 0, sizeof(*view));
    view->chrome = chrome;
    view->mono = mono;
    view->cols = cols;
    view->rows = rows;
    /* One cell is the advance of the font's Latin glyphs; the monospaced
     * CJK font draws ideographs at exactly twice that. */
    view->cell_width = gui_fontset_advance(mono, 'M');
    view->cell_height = gui_fontset_line_height(mono);
    view->ascent = gui_fontset_ascent(mono);
    view->width = cols * view->cell_width + 2 * TERM_PAD + 2 * GUI_CONTENT_X;
    view->height = TERM_HEADER + rows * view->cell_height + 2 * TERM_PAD + GUI_CONTENT_X;
}

static uint32_t colour(uint8_t index, int foreground, int bold)
{
    if (index == VT_DEFAULT)
    {
        return foreground ? DEFAULT_FG : DEFAULT_BG;
    }
    if (foreground && bold && index < 8)
    {
        index = (uint8_t)(index + 8);
    }
    return palette[index & 15];
}

void term_view_cell(const term_view* view, int x, int y, int* row, int* cell, int* edge)
{
    x -= GUI_CONTENT_X + TERM_PAD;
    y -= TERM_HEADER + TERM_PAD;
    *row = y < 0 ? -1 : y / view->cell_height;
    *cell = x < 0 ? 0 : x / view->cell_width;
    *edge = x < 0 ? 0 : (x + view->cell_width / 2) / view->cell_width;
    if (*cell >= view->cols)
    {
        *cell = view->cols - 1;
    }
    if (*edge > view->cols)
    {
        *edge = view->cols;
    }
}

/* What the input method composes, over the cells from the cursor on; moved
 * left when the row ends first, and cut at its front when it is longer. */
static void draw_preedit(const term_view* view, const vt* term, gui_canvas* canvas, int origin_x, int origin_y)
{
    const gui_preedit* preedit = view->preedit;
    int total = 0;
    uint32_t codepoint;
    for (size_t at = 0; at < preedit->length;)
    {
        at += gui_utf8_next(preedit->text + at, preedit->length - at, &codepoint);
        int width = gui_wcwidth(codepoint);
        total += width > 0 ? width : 0;
    }
    int col = term->x + total < view->cols ? term->x : view->cols - 1 - total;
    int y = origin_y + term->y * view->cell_height;
    for (size_t at = 0; at <= preedit->length;)
    {
        if (preedit->begin >= 0 && (size_t)preedit->begin == at && col >= 0)
        {
            gui_fill(canvas, origin_x + col * view->cell_width, y, 2, view->cell_height, OK_THEME_GAMBOGE);
        }
        if (at == preedit->length)
        {
            break;
        }
        at += gui_utf8_next(preedit->text + at, preedit->length - at, &codepoint);
        int width = gui_wcwidth(codepoint);
        if (width <= 0)
        {
            continue;
        }
        if (col >= 0)
        {
            int x = origin_x + col * view->cell_width, wide = width * view->cell_width;
            /* The caret before it keeps its two pixels. */
            int caret = preedit->begin >= 0 && x > origin_x ? 2 : 0;
            gui_fill(canvas, x + caret, y, wide - caret, view->cell_height, DEFAULT_BG);
            gui_draw_codepoint(canvas, view->mono, x, y + view->ascent, wide, codepoint, DEFAULT_FG);
            gui_fill(canvas, x, y + view->cell_height - 1, wide, 1, DEFAULT_FG);
        }
        col += width;
    }
}

void term_view_damage(
    const term_view* view,
    const vt* term,
    int back,
    const term_select* select,
    term_picture* before,
    gui_damage* damage
)
{
    const int w = view->width, h = view->height, height = view->cell_height;
    const int cursor = !back && term->cursor_visible;
    const long long first = (long long)term->history_total - back;
    const gui_preedit empty = {0};
    const gui_preedit* preedit = !back && view->preedit ? view->preedit : &empty;
    int moved = before->x != term->x || before->y != term->y;
    int cursor_changed = cursor != before->cursor || (cursor && moved);
    int composing =
        (preedit->length || before->preedit.length) && (moved || memcmp(preedit, &before->preedit, sizeof(*preedit)));
    if (!before->valid || !before->cells)
    {
        gui_damage_add(damage, w, h, (gui_rect){0, 0, w, h});
        if (!before->cells)
        {
            return;
        }
    }
    if (strcmp(before->title, term->title))
    {
        gui_damage_add(damage, w, h, (gui_rect){0, 0, w, TERM_HEADER});
        strcpy(before->title, term->title);
    }
    size_t bytes = (size_t)term->cols * sizeof(vt_cell);
    for (int row = 0; row < term->rows; ++row)
    {
        const vt_cell* cells = vt_view_cell(term, back, row, 0);
        vt_cell* old = before->cells + (size_t)row * (size_t)term->cols;
        int changed = !before->valid || memcmp(old, cells, bytes);
        if (changed)
        {
            memcpy(old, cells, bytes);
        }
        if ((cursor_changed || composing) && (row == before->y || row == term->y))
        {
            changed = 1;
        }
        if (!changed && (!term_select_empty(select) || !term_select_empty(&before->selection)))
        {
            for (int col = 0; col < term->cols; ++col)
            {
                if (term_selected(select, first + row, col)
                    != term_selected(&before->selection, before->first + row, col))
                {
                    changed = 1;
                    break;
                }
            }
        }
        if (changed)
        {
            int y = TERM_HEADER + TERM_PAD + row * height;
            gui_damage_add(damage, w, h, (gui_rect){0, y - 2, w, height + 4});
        }
    }
    before->valid = 1;
    before->first = first;
    before->selection = *select;
    before->cursor = cursor;
    before->x = term->x;
    before->y = term->y;
    before->preedit = *preedit;
}

void term_view_draw(
    const term_view* view,
    const vt* term,
    int scrollback,
    const term_select* select,
    gui_canvas* canvas,
    const char* title
)
{
    int origin_x = GUI_CONTENT_X + TERM_PAD, origin_y = TERM_HEADER + TERM_PAD;
    gui_fill(canvas, 0, TERM_HEADER, view->width, view->height - TERM_HEADER, DEFAULT_BG);
    int back = scrollback > term->history_count ? term->history_count : scrollback > 0 ? scrollback : 0;
    long long first_line = (long long)term->history_total - back;
    int show_cursor = term->cursor_visible && scrollback == 0;
    for (int row = 0; row < view->rows && row < term->rows; ++row)
    {
        int y = origin_y + row * view->cell_height;
        if (y + view->cell_height + 2 <= canvas->clip_y0 || y >= canvas->clip_y1 + 2)
        {
            continue;
        }
        for (int col = 0; col < view->cols && col < term->cols; ++col)
        {
            const vt_cell* cell = vt_view_cell(term, scrollback, row, col);
            if (cell->width == 0)
            {
                continue;
            }
            int x = origin_x + col * view->cell_width;
            int width = cell->width * view->cell_width;
            uint32_t fg = colour(cell->fg, 1, cell->attrs & VT_BOLD);
            uint32_t bg = colour(cell->bg, 0, 0);
            if (cell->attrs & VT_REVERSE)
            {
                uint32_t swap = fg;
                fg = bg;
                bg = swap;
            }
            if (select && term_selected(select, first_line + row, col))
            {
                bg = DEFAULT_FG;
                fg = DEFAULT_BG;
            }
            if (show_cursor && row == term->y && col == term->x)
            {
                bg = OK_THEME_GAMBOGE; /* the block cursor */
                fg = OK_THEME_TERM_BG;
            }
            if (bg != DEFAULT_BG)
            {
                gui_fill(canvas, x, y, width, view->cell_height, bg);
            }
            if (cell->marks[0])
            {
                char cluster[VT_CELL_BYTES];
                size_t length = vt_cell_text(cell, cluster);
                gui_draw_text(canvas, view->mono, x, y + view->ascent, cluster, length, fg);
            }
            else if (cell->codepoint > ' ')
            {
                gui_draw_codepoint(canvas, view->mono, x, y + view->ascent, width, cell->codepoint, fg);
            }
            if (cell->attrs & VT_UNDERLINE)
            {
                gui_fill(canvas, x, y + view->ascent + 2, width, 1, fg);
            }
        }
    }
    /* A cursor on the right half of a wide character marks its left half. */
    if (show_cursor && term->x < term->cols && vt_view_cell(term, 0, term->y, term->x)->width == 0)
    {
        int x = origin_x + (term->x - 1) * view->cell_width, y = origin_y + term->y * view->cell_height;
        gui_frame(canvas, x, y, 2 * view->cell_width, view->cell_height, 1, OK_THEME_GAMBOGE);
    }
    if (scrollback == 0 && view->preedit && view->preedit->length)
    {
        draw_preedit(view, term, canvas, origin_x, origin_y);
    }
    if (view->chrome)
    {
        gui_chrome_draw(view->chrome, canvas, view->width, view->height, title);
    }
    else
    {
        gui_frame(canvas, 0, 0, view->width, view->height, OK_THEME_BORDER_WINDOW, OK_THEME_INK);
    }
}
