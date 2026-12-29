#ifndef OK_APPKIT_H
#define OK_APPKIT_H

#include <gui/gui.h>
#include <string.h>

struct appkit_message
{
    gui_window* window;
    gui_fontset* fonts;
    const char* text;
};

static inline void appkit_draw(void* user, gui_canvas* canvas)
{
    struct appkit_message* message = (struct appkit_message*)user;
    gui_fill(canvas, 0, 0, canvas->width, canvas->height, OK_THEME_PAPER);
    gui_draw_text(canvas, message->fonts, 20, 50, message->text, strlen(message->text), OK_THEME_TEXT);
}

static inline void appkit_close(void* user)
{
    gui_window_quit(((struct appkit_message*)user)->window, 0);
}

/* Run one native window. All callbacks finish before the message goes out of scope. */
static inline int appkit_show(const char* id, const char* title, const char* text)
{
    struct appkit_message message = {NULL, gui_open_ui_fonts(NULL, OK_THEME_FONT_UI), text};
    if (!message.fonts)
    {
        return 1;
    }
    gui_window_handlers handlers = {.draw = appkit_draw, .close = appkit_close};
    message.window = gui_window_open(title, id, 360, 96, &handlers, &message);
    int status = 1;
    if (message.window)
    {
        status = gui_window_run(message.window);
        gui_window_close(message.window);
    }
    gui_fontset_close(message.fonts);
    return status;
}
#endif
