/*
 * okgui window chrome in the 朱印夜墨 style (theme.h): the title bar with
 * its focus line, the title "<display name> — <document>", minimise and
 * close squares, the window's ink border and the status bar (its 12 px
 * text in OK_THEME_MUTED_ON_AGED, which keeps 4.5:1 on aged). Drawn by the
 * client inside its own surface; the compositor frames other clients' windows
 * from the same tokens (apps/compositor/render.c, title.c).
 */
#include "access.h"
#include "gui.h"

#include <stdio.h>
#include <string.h>

int gui_chrome_open(gui_chrome* chrome, const char* font_dir, const char* name)
{
    memset(chrome, 0, sizeof(*chrome));
    snprintf(chrome->name, sizeof(chrome->name), "%s", name ? name : "");
    chrome->data = gui_font_data_load(font_dir);
    if (!chrome->data)
    {
        return -1;
    }
    int extra = 0;
#ifdef OK_GUI_NATIVE
    extra = gui_access_read() & GUI_LARGE_TEXT ? 2 : 0;
#endif
    chrome->title = gui_font_data_open(chrome->data, GUI_FACE_BOLD, OK_THEME_FONT_TITLE + extra);
    chrome->status = gui_font_data_open(chrome->data, GUI_FACE_UI, OK_THEME_FONT_STATUS + extra);
    if (!chrome->title || !chrome->status)
    {
        gui_chrome_close(chrome);
        return -1;
    }
    return 0;
}

gui_fontset* gui_chrome_open_app(
    gui_chrome* chrome,
    const char* font_dir,
    const char* name,
    enum gui_face face,
    int size
)
{
    if (gui_chrome_open(chrome, font_dir, name))
    {
        return NULL;
    }
#ifdef OK_GUI_NATIVE
    if (gui_fontset_size(chrome->title) > OK_THEME_FONT_TITLE && size <= 62)
    {
        size += 2;
    }
#endif
    chrome->content = gui_font_data_open(chrome->data, face, size);
    if (!chrome->content)
    {
        gui_chrome_close(chrome);
    }
    return chrome->content;
}

void gui_chrome_close(gui_chrome* chrome)
{
    gui_fontset_close(chrome->content);
    gui_fontset_close(chrome->title);
    gui_fontset_close(chrome->status);
    gui_font_data_free(chrome->data);
    chrome->data = NULL;
    chrome->content = chrome->title = chrome->status = NULL;
}

static int close_x(int width)
{
    return width - OK_THEME_BORDER_WINDOW - 6 - OK_THEME_CLOSE_SIZE;
}

static int minimize_x(int width)
{
    return close_x(width) - 8 - OK_THEME_CLOSE_SIZE;
}

static int button_y(void)
{
    return OK_THEME_FOCUS_LINE + (OK_THEME_TITLE_HEIGHT - OK_THEME_FOCUS_LINE - OK_THEME_CLOSE_SIZE) / 2;
}

int gui_chrome_hit(int width, int x, int y)
{
    int top = button_y();
    if (y >= top && y < top + OK_THEME_CLOSE_SIZE)
    {
        if (x >= close_x(width) && x < close_x(width) + OK_THEME_CLOSE_SIZE)
        {
            return GUI_CHROME_CLOSE;
        }
        if (x >= minimize_x(width) && x < minimize_x(width) + OK_THEME_CLOSE_SIZE)
        {
            return GUI_CHROME_MINIMIZE;
        }
    }
    return y >= 0 && y < OK_THEME_TITLE_HEIGHT ? GUI_CHROME_TITLE : GUI_CHROME_NONE;
}

void gui_chrome_draw(const gui_chrome* chrome, gui_canvas* canvas, int width, int height, const char* document)
{
    const int border = OK_THEME_BORDER_WINDOW, title = OK_THEME_TITLE_HEIGHT;
    uint32_t bar = chrome->focused ? OK_THEME_AGED : OK_THEME_TITLE_INACTIVE;
    uint32_t ink = chrome->focused ? OK_THEME_TEXT : OK_THEME_TITLE_INACTIVE_TEXT;
    gui_fill(canvas, 0, 0, width, title, bar);
    gui_fill(canvas, 0, title - 1, width, 1, OK_THEME_AGED_LINE);
    /* Minimise: a paper square with an ink border and a short ink bar. */
    int top = button_y(), mx = minimize_x(width), cx = close_x(width), size = OK_THEME_CLOSE_SIZE;
    gui_box(canvas, mx, top, size, size, 4, OK_THEME_PAPER_HI, OK_THEME_INK, OK_THEME_BORDER_CONTROL);
    gui_fill(canvas, mx + 7, top + size - 9, size - 14, 2, OK_THEME_INK);
    /* Close: a cinnabar square with a paper cross. */
    gui_fill_round(canvas, cx, top, size, size, 4, OK_THEME_CINNABAR);
    gui_line(canvas, cx + 8, top + 8, cx + size - 9, top + size - 9, 2, OK_THEME_PAPER_HI);
    gui_line(canvas, cx + size - 9, top + 8, cx + 8, top + size - 9, 2, OK_THEME_PAPER_HI);
    if (chrome->title)
    {
        char text[512];
        if (document && *document)
        {
            snprintf(text, sizeof(text), "%s \xe2\x80\x94 %s", chrome->name, document);
        }
        else
        {
            snprintf(text, sizeof(text), "%s", chrome->name);
        }
        int line = gui_fontset_line_height(chrome->title);
        int baseline =
            OK_THEME_FOCUS_LINE + (title - OK_THEME_FOCUS_LINE - line) / 2 + gui_fontset_ascent(chrome->title);
        gui_canvas_clip(canvas, border + 12, 0, mx - 12 - border - 12, title);
        gui_draw_text(canvas, chrome->title, border + 12, baseline, text, strlen(text), ink);
        gui_canvas_unclip(canvas);
    }
    /* The window's ink border over everything, and over its top edge the
     * focused window's full 3 px cinnabar line. */
    gui_frame(canvas, 0, 0, width, height, border, OK_THEME_INK);
    if (chrome->focused)
    {
        gui_fill(canvas, 0, 0, width, OK_THEME_FOCUS_LINE, OK_THEME_CINNABAR);
    }
}

void gui_chrome_status(const gui_chrome* chrome, gui_canvas* canvas, int width, int height, const char* text)
{
    const int border = OK_THEME_BORDER_WINDOW, bar = OK_THEME_STATUS_HEIGHT;
    int y = height - border - bar;
    gui_fill(canvas, border, y, width - 2 * border, bar, OK_THEME_AGED);
    gui_fill(canvas, border, y, width - 2 * border, 1, OK_THEME_AGED_LINE);
    if (chrome && chrome->status && text && *text)
    {
        int line = gui_fontset_line_height(chrome->status);
        int baseline = y + 1 + (bar - 1 - line) / 2 + gui_fontset_ascent(chrome->status);
        gui_canvas_clip(canvas, border + 12, y, width - 2 * border - 24, bar);
        gui_draw_text(canvas, chrome->status, border + 12, baseline, text, strlen(text), OK_THEME_MUTED_ON_AGED);
        gui_canvas_unclip(canvas);
    }
}
