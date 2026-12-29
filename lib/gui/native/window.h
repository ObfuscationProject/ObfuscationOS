/* One program connection per toplevel. */
#ifndef OK_GUI_NATIVE_WINDOW_H
#define OK_GUI_NATIVE_WINDOW_H

#include "clipboard.h"
#include "native.h"
#include "shortcuts.h"
#include "textinput.h"

#include <poll.h>

#define MAX_WATCHED 64

struct picture
{
    uint32_t number;
    size_t length;
    gui_canvas canvas;
};

struct gui_window
{
    int fd;
    uint32_t max_pixels, pair_pixels;
    int whole;    /* a picture that does not cover its area is worth nothing */
    int reserved; /* its pictures may use the share kept for the shell */
    int paints_background;
    gui_window *parent, *popups, *sibling, *menu;
    uint32_t dismissed, cursor, token;
    int popup_x, popup_y, positioning, dismiss_pending;
    gui_rect requested;
    int closing, transparent, lost, inline_menu;
    int (*global)(void* shell, uint32_t type);
    void* shell;
    void (*dismiss)(void* user);
    int (*secret)(void* user);
    struct gui_native client;
    uint32_t state;
    int minimum_width, minimum_height;
    char title[OK_WINDOW_TEXT_CAPACITY];
    struct picture pictures[OK_WINDOW_MAX_BUFFERS];
    gui_damage next;
    int painting, quit, status, frame_pending;
    unsigned frames;
    uint32_t digest;

    int focused;
    void (*leave)(void* user);
    unsigned access;
    gui_shortcuts shortcuts;
    int switch_key, tile, saved_width, saved_height;
    uint32_t press, mods, button_serial[8];
    gui_repeat repeat;
    uint32_t repeat_serial;
    uint32_t consumed[256];
    struct gui_text_input* input;
    int x, y, clicks, click_x, click_y;
    uint32_t click_time, click_button, buttons;
    struct gui_paste paste;

    int interval;
    uint64_t deadline;
    struct pollfd watched[MAX_WATCHED];
    int count;
    gui_window_handlers handlers;
    void* user;
};

void native_fit(gui_window* window, int* width, int* height);
gui_window* native_connect(uint32_t role);
int native_read_events(gui_window* window);
gui_window* native_popup(gui_window* parent, gui_rect rect, const gui_window_handlers* handlers, void* user);
void native_collect(gui_window* window);
void native_menu(gui_window* window);
int native_cursor(gui_window* window, uint32_t cursor);
int native_request(gui_window* window, unsigned request, void* record);
int native_trim(gui_window* window, int pressure);
int native_draw(gui_window* window);
void native_unmap(gui_window* window);
void native_input(gui_window* window, const struct ok_window_event* event, enum gui_native_action action);
void native_key(gui_window* window, const gui_key* key);
void native_paste(gui_window* window);

#endif
