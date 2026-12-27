/* One program connection per toplevel. */
#ifndef OK_GUI_NATIVE_WINDOW_H
#define OK_GUI_NATIVE_WINDOW_H

#include <ok/uapi/window.h>
#include "gui.h"

#include <poll.h>

#define MAX_WATCHED 8

struct picture
{
    uint32_t number;
    size_t length;
    gui_canvas canvas;
    int busy;
};

struct gui_window
{
    int fd;
    uint32_t number, configure, state;
    int width, height;
    char title[OK_WINDOW_TEXT_CAPACITY];
    uint64_t retry_at;
    unsigned retry_ms;
    struct picture pictures[2];
    int redraw, pending, quit, status;
    unsigned frames;
    uint32_t digest;

    int focused;
    uint32_t press, mods;
    gui_repeat repeat;
    int x, y, clicks, click_x, click_y;
    uint32_t click_time, click_button, buttons;
    int paste_pending, paste_error;

    int interval;
    uint64_t deadline;
    struct pollfd watched[MAX_WATCHED];
    int count;
    gui_window_handlers handlers;
    void* user;
};

uint64_t gui_now_ms(void);
int native_request(gui_window* window, unsigned request, void* record);
int native_draw(gui_window* window);
void native_release(gui_window* window, uint32_t number);
void native_unmap(gui_window* window);
void native_input(gui_window* window, const struct ok_window_event* event);
void native_paste(gui_window* window);

#endif
