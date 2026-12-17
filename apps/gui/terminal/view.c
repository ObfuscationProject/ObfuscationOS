/* The terminal window's drawing (view.h). */
#include "view.h"

#include <string.h>

static const uint32_t palette[17] = {
    0x000000, 0xc01c28, 0x26a269, 0xa2734c, 0x12488b, 0xa347ba, 0x2aa1b3, 0xd0cfcc,
    0x5e5c64, 0xf66151, 0x33d17a, 0xe9ad0c, 0x2a7bde, 0xc061cb, 0x33c7de, 0xffffff,
    0x000000, /* VT_DEFAULT: replaced below */
};

#define DEFAULT_FG GUI_TEXT
#define DEFAULT_BG GUI_SURFACE

void term_view_init(term_view *view, gui_fontset *ui, gui_fontset *mono, int cols, int rows)
{
    memset(view, 0, sizeof(*view));
    view->ui = ui;
    view->mono = mono;
    view->cols = cols;
    view->rows = rows;
    /* One cell is the advance of the font's Latin glyphs; the monospaced
     * CJK font draws ideographs at exactly twice that. */
    view->cell_width = gui_fontset_advance(mono, 'M');
    view->cell_height = gui_fontset_line_height(mono);
    view->ascent = gui_fontset_ascent(mono);
    view->width = cols * view->cell_width + 2 * TERM_PAD;
    view->height = TERM_HEADER + 1 + rows * view->cell_height + 2 * TERM_PAD;
}

static uint32_t colour(uint8_t index, int foreground, int bold)
{
    if (index == VT_DEFAULT)
        return foreground ? DEFAULT_FG : DEFAULT_BG;
    if (foreground && bold && index < 8)
        index = (uint8_t)(index + 8);
    return palette[index & 15];
}

void term_view_draw(const term_view *view, const vt *term, int scrollback, gui_canvas *canvas, const char *title)
{
    gui_fill(canvas, 0, 0, view->width, TERM_HEADER, GUI_CANVAS_BG);
    gui_fill(canvas, 0, TERM_HEADER, view->width, 1, GUI_BORDER);
    int line = gui_fontset_line_height(view->ui);
    int baseline = (TERM_HEADER - line) / 2 + gui_fontset_ascent(view->ui);
    gui_canvas_clip(canvas, TERM_PAD, 0, view->width - 2 * TERM_PAD, TERM_HEADER);
    gui_draw_text(canvas, view->ui, TERM_PAD + 4, baseline, title, strlen(title), GUI_TEXT);
    gui_canvas_unclip(canvas);
    int origin_x = TERM_PAD, origin_y = TERM_HEADER + 1 + TERM_PAD;
    gui_fill(canvas, 0, TERM_HEADER + 1, view->width, view->height - TERM_HEADER - 1, DEFAULT_BG);
    int show_cursor = term->cursor_visible && scrollback == 0;
    for (int row = 0; row < view->rows && row < term->rows; ++row) {
        int y = origin_y + row * view->cell_height;
        for (int col = 0; col < view->cols && col < term->cols; ++col) {
            const vt_cell *cell = vt_view_cell(term, scrollback, row, col);
            if (cell->width == 0)
                continue;
            int x = origin_x + col * view->cell_width;
            int width = cell->width * view->cell_width;
            uint32_t fg = colour(cell->fg, 1, cell->attrs & VT_BOLD);
            uint32_t bg = colour(cell->bg, 0, 0);
            if (cell->attrs & VT_REVERSE) {
                uint32_t swap = fg;
                fg = bg;
                bg = swap;
            }
            if (show_cursor && row == term->y && col == term->x) {
                bg = GUI_ACCENT;
                fg = GUI_SURFACE;
            }
            if (bg != DEFAULT_BG)
                gui_fill(canvas, x, y, width, view->cell_height, bg);
            if (cell->codepoint > ' ')
                gui_draw_codepoint(canvas, view->mono, x, y + view->ascent, width, cell->codepoint, fg);
            if (cell->attrs & VT_UNDERLINE)
                gui_fill(canvas, x, y + view->ascent + 2, width, 1, fg);
        }
    }
    /* A cursor on the right half of a wide character marks its left half. */
    if (show_cursor && term->x < term->cols && vt_view_cell(term, 0, term->y, term->x)->width == 0) {
        int x = origin_x + (term->x - 1) * view->cell_width, y = origin_y + term->y * view->cell_height;
        gui_frame(canvas, x, y, 2 * view->cell_width, view->cell_height, 1, GUI_ACCENT);
    }
}
