/* The terminal window's drawing (view.h). */
#include "view.h"

#include <stdlib.h>
#include <string.h>

/* The ANSI colours on night ink: red is cinnabar, yellow gamboge, white
 * the terminal's paper-toned text; the rest are muted to sit with them. */
static const uint32_t palette[] = {OK_THEME_ANSI_NORMAL, OK_THEME_ANSI_BRIGHT};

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

static uint32_t colour(uint32_t index, int foreground, int bold)
{
    if (index == VT_DEFAULT)
    {
        return foreground ? DEFAULT_FG : DEFAULT_BG;
    }
    if (index & VT_DIRECT)
    {
        return index & (VT_DIRECT - 1);
    }
    if (index >= 232)
    {
        unsigned gray = 8 + (index - 232) * 10;
        return (gray << 16) | (gray << 8) | gray;
    }
    if (index >= 16)
    {
        static const unsigned levels[] = {0, 95, 135, 175, 215, 255};
        index -= 16;
        return (levels[index / 36] << 16) | (levels[index / 6 % 6] << 8) | levels[index % 6];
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
    y -= TERM_HEADER + view->tab_height + TERM_PAD;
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
    for (size_t at = 0; at < preedit->length;)
    {
        size_t start = at;
        at = gui_cluster_next(preedit->text, preedit->length, at);
        int width = vt_cluster_width(preedit->text + start, at - start);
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
        size_t start = at;
        at = gui_cluster_next(preedit->text, preedit->length, at);
        int width = vt_cluster_width(preedit->text + start, at - start);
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
            gui_draw_text(canvas, view->mono, x, y + view->ascent, preedit->text + start, at - start, DEFAULT_FG);
            gui_fill(canvas, x, y + view->cell_height - 1, wide, 1, DEFAULT_FG);
        }
        col += width;
    }
}

static int same_row(const vt_cell* left, const vt_cell* right, size_t bytes)
{
    /* Constant lengths let the compiler inline equality. musl's memcmp
     * reads one byte at a time and pays for every byte that is equal. */
#if defined(__x86_64__) || defined(__aarch64__)
    const size_t block = 32;
#else
    const size_t block = sizeof(uint32_t);
#endif
    const unsigned char *a = (const unsigned char*)left, *b = (const unsigned char*)right;
    while (bytes >= block)
    {
        if (memcmp(a, b, block))
        {
            return 0;
        }
        a += block;
        b += block;
        bytes -= block;
    }
    return !bytes || !memcmp(a, b, bytes);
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
    const int cursor = !back && term->cursor_visible && !view->blink_off;
    const long long first = (long long)term->history_total - back;
    const gui_preedit empty = {0};
    const gui_preedit* preedit = !back && view->preedit ? view->preedit : &empty;
    int moved = before->x != term->x || before->y != term->y;
    int cursor_changed = cursor != before->cursor || (cursor && (moved || before->shape != term->cursor_shape));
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
        int all = !before->valid || (composing && (row == before->y || row == term->y));
        int caret = cursor_changed && (row == before->y || row == term->y);
        if (!all && !caret && term_select_empty(select) && term_select_empty(&before->selection)
            && same_row(old, cells, bytes))
        {
            continue;
        }
        int unit = view->cell_width ? view->cell_width : 1;
        int y = TERM_HEADER + view->tab_height + TERM_PAD + row * height;
        int left = term->cols, right = 0;
        for (int col = 0; col < term->cols; ++col)
        {
            if (!all && !memcmp(old + col, cells + col, sizeof(*old))
                && !(caret && ((before->x == col && before->y == row) || (term->x == col && term->y == row)))
                && term_selected(select, first + row, col)
                       == term_selected(&before->selection, before->first + row, col))
            {
                continue;
            }
            int start = col - ((!cells[col].width || (before->valid && !old[col].width)) && col > 0);
            int end = col + 1 + (cells[col].width == 2 || (before->valid && old[col].width == 2));
            if (start > right && right > left)
            {
                gui_damage_add(
                    damage,
                    w,
                    h,
                    (gui_rect){GUI_CONTENT_X + TERM_PAD + left * unit, y, (right - left) * unit, height}
                );
                left = term->cols;
            }
            if (start < left)
            {
                left = start;
            }
            right = end;
        }
        if (right > left)
        {
            gui_damage_add(
                damage,
                w,
                h,
                (gui_rect){GUI_CONTENT_X + TERM_PAD + left * unit, y, (right - left) * unit, height}
            );
        }
        memcpy(old, cells, bytes);
    }
    before->blink_off = view->blink_off;
    before->shape = term->cursor_shape;
    before->valid = 1;
    before->first = first;
    before->back = back;
    before->bytes = term->bytes;
    before->selection = *select;
    before->cursor = cursor;
    before->x = term->x;
    before->y = term->y;
    before->preedit = *preedit;
}

/* Noto Mono CJK lacks DEC scan lines and the six control pictures. */
static void control_picture(gui_canvas* canvas, unsigned code, int x, int y, int width, int height, uint32_t fg)
{
    /* HT, LF, VT, FF, CR and NL, two three-column letters in one cell. */
    static const uint8_t pictures[][5] = {
        {0x57, 0x52, 0x72, 0x52, 0x52},
        {0x47, 0x44, 0x46, 0x44, 0x74},
        {0x57, 0x52, 0x52, 0x52, 0x22},
        {0x77, 0x44, 0x66, 0x44, 0x44},
        {0x76, 0x45, 0x46, 0x45, 0x75},
        {0x54, 0x74, 0x74, 0x74, 0x57}
    };
    const uint8_t* rows = pictures[code == 0x2424 ? 5 : code - 0x2409];
    int scale = width >= 14 ? 2 : 1;
    x += (width - 7 * scale) / 2;
    y += (height - 5 * scale) / 2;
    for (int row = 0; row < 5; ++row)
    {
        for (int column = 0; column < 7; ++column)
        {
            if (rows[row] & (64 >> column))
            {
                gui_fill(canvas, x + column * scale, y + row * scale, scale, scale, fg);
            }
        }
    }
}

static void glyph(const term_view* view, gui_canvas* canvas, const vt_cell* cell, int x, int y, int width, uint32_t fg)
{
    unsigned code = cell->codepoint;
    if (code >= 0x23ba && code <= 0x23bd)
    {
        static const int positions[] = {1, 3, 7, 9};
        gui_fill(canvas, x, y + positions[code - 0x23ba] * view->cell_height / 10, width, 1, fg);
    }
    else if ((code >= 0x2409 && code <= 0x240d) || code == 0x2424)
    {
        control_picture(canvas, code, x, y, width, view->cell_height, fg);
    }
    else if (cell->marks[0])
    {
        char cluster[VT_CELL_BYTES];
        size_t length = vt_cell_text(cell, cluster);
        gui_draw_text(canvas, view->mono, x, y + view->ascent, cluster, length, fg);
    }
    else
    {
        gui_draw_codepoint(canvas, view->mono, x, y + view->ascent, width, cell->codepoint, fg);
    }
}

static void ink(const term_view* view, gui_canvas* canvas, const vt_cell* cell, int x, int y, int width, uint32_t fg)
{
    if (cell->codepoint > ' ' || cell->marks[0])
    {
        /* Keep synthetic weight and slant inside this cell's damage. */
        int bands = cell->attrs & VT_ITALIC ? 4 : 1;
        for (int i = 0; i < bands; ++i)
        {
            gui_canvas part = *canvas;
            int top = y + view->cell_height * i / bands;
            int bottom = y + view->cell_height * (i + 1) / bands;
            gui_canvas_clip(&part, x, top, width, bottom - top);
            int left = x + (bands == 1 ? 0 : 2 - i);
            glyph(view, &part, cell, left, y, width, fg);
            if (cell->attrs & VT_BOLD)
            {
                glyph(view, &part, cell, left + 1, y, width, fg);
            }
        }
    }
    if (cell->attrs & VT_STRIKE)
    {
        gui_fill(canvas, x, y + view->cell_height / 2, width, 1, fg);
    }
    if ((cell->attrs & VT_UNDERLINE) || cell->link)
    {
        int base = y + view->cell_height - 2;
        if (cell->underline < 3)
        {
            gui_fill(canvas, x, base, width, 1, fg);
            if (cell->underline == 2)
            {
                gui_fill(canvas, x, base - 2, width, 1, fg);
            }
        }
        else
        {
            for (int i = x; i < x + width; ++i)
            {
                if (cell->underline == 3 || (cell->underline == 4 ? !(i % 2) : i % 6 < 4))
                {
                    gui_fill(canvas, i, base - (cell->underline == 3 && i % 4 < 2), 1, 1, fg);
                }
            }
        }
    }
}

void term_cache_free(term_cache* cache)
{
    free(cache->raster.pixels);
    free(cache->cells);
    *cache = (term_cache){0};
}

/* Damage rectangles may have been merged, or belong to an older buffer. */
static term_cache* backing(const term_view* view, int width, int height)
{
    term_cache* cache = view->cache;
    if (!cache || width <= 0 || height <= 0 || width > (4 << 20) / height)
    {
        return NULL;
    }
    if (cache->cols != view->cols || cache->rows != view->rows || cache->raster.width != width
        || cache->raster.height != height)
    {
        term_cache_free(cache);
        cache->cols = view->cols;
        cache->rows = view->rows;
        cache->cells = calloc((size_t)view->cols * view->rows, sizeof(vt_cell));
        uint32_t* pixels = malloc((size_t)width * height * sizeof(*pixels));
        if (!cache->cells || !pixels)
        {
            free(cache->cells);
            cache->cells = NULL;
            free(pixels);
            pixels = NULL;
        }
        gui_canvas_init(&cache->raster, pixels, width, height, width);
    }
    return cache->cells ? cache : NULL;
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
    int origin_x = GUI_CONTENT_X + TERM_PAD, origin_y = TERM_HEADER + view->tab_height + TERM_PAD;
    int right = origin_x + view->cols * view->cell_width, bottom = origin_y + view->rows * view->cell_height;
    term_cache* cache = backing(view, right, bottom);
    gui_canvas* target = cache ? &cache->raster : canvas;
    if (!cache)
    {
        gui_fill(canvas, 0, TERM_HEADER, view->width, view->height - TERM_HEADER, DEFAULT_BG);
    }
    else
    {
        gui_fill(canvas, 0, TERM_HEADER, view->width, origin_y - TERM_HEADER, DEFAULT_BG);
        gui_fill(canvas, 0, origin_y, origin_x, bottom - origin_y, DEFAULT_BG);
        gui_fill(canvas, right, origin_y, view->width - right, bottom - origin_y, DEFAULT_BG);
        gui_fill(canvas, 0, bottom, view->width, view->height - bottom, DEFAULT_BG);
    }
    int back = scrollback > term->history_count ? term->history_count : scrollback > 0 ? scrollback : 0;
    long long first_line = (long long)term->history_total - back;
    int show_cursor = term->cursor_visible && scrollback == 0 && !view->blink_off;
    for (int row = 0; row < view->rows && row < term->rows; ++row)
    {
        int y = origin_y + row * view->cell_height;
        if (y + view->cell_height <= canvas->clip_y0 || y >= canvas->clip_y1)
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
            if (x >= canvas->clip_x1 || x + width <= canvas->clip_x0)
            {
                continue;
            }
            int selected = select && term_selected(select, first_line + row, col);
            int cursor = show_cursor && row == term->y && col <= term->x && col + cell->width > term->x;
            if (cache)
            {
                vt_cell* old = cache->cells + row * view->cols + col;
                vt_cell visible = *cell;
                visible.reserved = (uint8_t)(1 + selected + (cursor ? 2 * (1 + term->cursor_shape) : 0));
                if (!memcmp(old, &visible, sizeof(visible)))
                {
                    continue;
                }
                *old = visible;
                if (cell->width == 2)
                {
                    old[1].reserved = 0;
                }
            }
            if (view->painted)
            {
                ++*view->painted;
            }
            uint32_t fg = colour(cell->fg, 1, cell->attrs & VT_BOLD);
            uint32_t bg = colour(cell->bg, 0, 0);
            if (cell->attrs & VT_REVERSE)
            {
                uint32_t swap = fg;
                fg = bg;
                bg = swap;
            }
            if (selected)
            {
                bg = DEFAULT_FG;
                fg = DEFAULT_BG;
            }
            if (cursor && term->cursor_shape < 3)
            {
                bg = OK_THEME_GAMBOGE; /* the block cursor */
                fg = OK_THEME_TERM_BG;
            }
            if (cache || bg != DEFAULT_BG)
            {
                gui_fill(target, x, y, width, view->cell_height, bg);
            }
            ink(view, target, cell, x, y, width, fg);
            if (cursor && term->cursor_shape >= 5)
            {
                gui_fill(target, x, y, 2, view->cell_height, OK_THEME_GAMBOGE);
            }
            else if (cursor && term->cursor_shape >= 3)
            {
                gui_fill(target, x, y + view->cell_height - 2, width, 2, OK_THEME_GAMBOGE);
            }
        }
    }
    if (cache)
    {
        int x = origin_x < canvas->clip_x0 ? canvas->clip_x0 : origin_x;
        if (right > canvas->clip_x1)
        {
            right = canvas->clip_x1;
        }
        if (bottom > canvas->clip_y1)
        {
            bottom = canvas->clip_y1;
        }
        if (right > x)
        {
            for (int y = origin_y < canvas->clip_y0 ? canvas->clip_y0 : origin_y; y < bottom; ++y)
            {
                memcpy(
                    canvas->pixels + y * canvas->stride + x,
                    target->pixels + y * target->stride + x,
                    (size_t)(right - x) * sizeof(uint32_t)
                );
            }
        }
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
