#ifndef OK_KIT_INTERNAL_H
#define OK_KIT_INTERNAL_H
#include "controls.h"

#include <pthread.h>

enum
{
    KIT_MENU = 100,
    KIT_TIMERS = 16
};

struct branch
{
    int depth, closed, visible_index;
};

struct ak_view
{
    ak_app* app;
    gui_widget* w;
    int kind, value;
    ak_action action;
    void* user;
    struct branch* branches;
    ak_view *first, *second, *menu;
    ak_paint paint;
    void* painter;
    ak_drop drop;
    void* receiver;
};

struct kit_timer
{
    uint64_t due;
    int id, interval;
    ak_tick tick;
    void* user;
};

struct ak_app
{
    char id[32];
    gui_ui ui;
    gui_font_data* fonts;
    gui_window* window;
    ak_view views[GUI_MAX_WIDGETS];
    ak_view *dialog, *restore, *grab, *escape;
    int down_x, down_y, down_value, dragged;
    struct kit_timer timers[KIT_TIMERS];

    struct
    {
        pthread_t thread;
        int pipe[2], result;
        ak_work work;
        ak_complete complete;
        void* user;
    } job;

    ak_notifier notify;
    void* notifier;
};

void kit_changed(ak_app* app);
void kit_font_style(gui_fontset* fonts, int dark, int rtl);
size_t kit_text_step(const gui_widget* field, int step, int extend);
void kit_key(ak_app* app, const gui_key* key);
void kit_pointer(ak_app* app, int x, int y, int pressed);
void kit_motion(ak_app* app, int x, int y);
void kit_cancel(ak_app* app);
void kit_draw(ak_app* app, gui_canvas* canvas);
void kit_finish(ak_app* app, int deliver);
int kit_name(const char* name);
#endif
