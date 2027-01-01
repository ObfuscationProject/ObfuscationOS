/* The candidate window's drawing (panel.h). */
#include "panel.h"

#include <string.h>

#define EDGE OK_THEME_BORDER_WINDOW
#define PAD 10
#define NUMBER 18 /* the number's column */
#define ARROW 28  /* a page arrow's field in the foot */
#define NARROW 128
#define WIDE 560
#define STEP 32 /* widths, so that typing rarely changes the window's size */

static int row_height(const ime_panel* panel)
{
    return gui_fontset_line_height(panel->fonts) + 4;
}

static int foot_height(const ime_panel* panel)
{
    return gui_fontset_line_height(panel->small) + 4;
}

static int first_of(const ime_engine* engine)
{
    return engine->selected / IME_PAGE * IME_PAGE;
}

static int rows_of(const ime_engine* engine)
{
    int rows = ime_engine_candidates(engine) - first_of(engine);
    return rows > IME_PAGE ? IME_PAGE : rows;
}

static int pages_of(const ime_engine* engine)
{
    return (ime_engine_candidates(engine) + IME_PAGE - 1) / IME_PAGE;
}

void ime_panel_size(const ime_panel* panel, const ime_engine* engine, int* width, int* height)
{
    int widest = 0, rows = rows_of(engine);
    for (int row = 0; row < rows; ++row)
    {
        char text[IME_TEXT];
        size_t length = ime_engine_candidate(engine, first_of(engine) + row, text);
        int wide = gui_text_width(panel->fonts, text, length);
        widest = wide > widest ? wide : widest;
    }
    *width = 2 * EDGE + 2 * PAD + NUMBER + widest;
    char status[IME_STATUS];
    ime_engine_status(engine, status);
    int foot = gui_text_width(panel->small, status, strlen(status)) + 2 * (EDGE + PAD + ARROW);
    if (*width < foot)
    {
        *width = foot;
    }
    *width = *width < NARROW ? NARROW : *width > WIDE ? WIDE : (*width + STEP - 1) / STEP * STEP;
    *height = 2 * EDGE + rows * row_height(panel) + foot_height(panel);
}

/* A triangle pointing left or right, `size` high. */
static void arrow(gui_canvas* canvas, int x, int y, int size, int right, uint32_t rgb)
{
    for (int column = 0; column <= size / 2; ++column)
    {
        int half = right ? size / 2 - column : column;
        gui_fill(canvas, x + column, y + size / 2 - half, 1, 2 * half + 1, rgb);
    }
}

void ime_panel_draw(const ime_panel* panel, const ime_engine* engine, gui_canvas* canvas)
{
    const int width = canvas->width, height = canvas->height, row_high = row_height(panel);
    const int first = first_of(engine), rows = rows_of(engine);
    gui_fill(canvas, 0, 0, width, height, OK_THEME_PAPER_HI);
    for (int row = 0; row < rows; ++row)
    {
        char text[IME_TEXT];
        size_t length = ime_engine_candidate(engine, first + row, text);
        const int here = first + row == engine->selected, y = EDGE + row * row_high;
        const int baseline = y + 2 + gui_fontset_ascent(panel->fonts);
        const char number[2] = {(char)('1' + row), 0};
        if (here)
        {
            gui_fill(canvas, EDGE, y, width - 2 * EDGE, row_high, OK_THEME_INK);
        }
        gui_draw_text(
            canvas,
            panel->small,
            EDGE + PAD,
            baseline,
            number,
            1,
            here ? OK_THEME_GAMBOGE : OK_THEME_CINNABAR
        );
        /* A sentence wider than the window ends at its edge; all of it shows
         * in the application's preedit once chosen. */
        gui_canvas_clip(canvas, EDGE + PAD + NUMBER, y, width - 2 * EDGE - 2 * PAD - NUMBER, row_high);
        gui_draw_text(
            canvas,
            panel->fonts,
            EDGE + PAD + NUMBER,
            baseline,
            text,
            length,
            here ? OK_THEME_PAPER_HI : OK_THEME_TEXT
        );
        gui_canvas_unclip(canvas);
    }
    const int top = height - EDGE - foot_height(panel), page = first / IME_PAGE, pages = pages_of(engine);
    gui_fill(canvas, EDGE, top, width - 2 * EDGE, height - EDGE - top, OK_THEME_AGED);
    char counter[IME_STATUS];
    ime_engine_status(engine, counter);
    size_t length = strlen(counter);
    gui_draw_text(
        canvas,
        panel->small,
        (width - gui_text_width(panel->small, counter, length)) / 2,
        top + 2 + gui_fontset_ascent(panel->small),
        counter,
        length,
        OK_THEME_MUTED_ON_AGED
    );
    const int middle = top + (height - EDGE - top - 8) / 2;
    arrow(canvas, EDGE + PAD, middle, 8, 0, page ? OK_THEME_TEXT : OK_THEME_AGED_LINE);
    arrow(canvas, width - EDGE - PAD - 5, middle, 8, 1, page + 1 < pages ? OK_THEME_TEXT : OK_THEME_AGED_LINE);
    gui_frame(canvas, 0, 0, width, height, EDGE, OK_THEME_INK);
}

int ime_panel_hit(const ime_panel* panel, const ime_engine* engine, int width, int x, int y)
{
    const int row = y < EDGE ? -1 : (y - EDGE) / row_height(panel), rows = rows_of(engine);
    if (x < EDGE || x >= width - EDGE || row < 0)
    {
        return IME_HIT_NONE;
    }
    if (row < rows)
    {
        return first_of(engine) + row;
    }
    if (y >= EDGE + rows * row_height(panel) + foot_height(panel))
    {
        return IME_HIT_NONE;
    }
    return x < EDGE + PAD + ARROW ? IME_HIT_BACK : x >= width - EDGE - PAD - ARROW ? IME_HIT_NEXT : IME_HIT_NONE;
}
