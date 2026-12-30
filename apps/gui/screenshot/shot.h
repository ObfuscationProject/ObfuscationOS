#ifndef OK_SCREENSHOT_H
#define OK_SCREENSHOT_H

#include "shortcut.h"

#include <time.h>

struct shot_image
{
    uint32_t* pixels;
    int width, height;
    gui_rect area;
    struct tm when;
    unsigned char* png;
    size_t length;
    char name[64];
    int error;
};

int shot_save(struct shot_image* image, const char* home);

enum shot_page
{
    CHOOSE,
    SELECT_AREA,
    WRITING,
    SAVED,
    FAILED,
    UNAVAILABLE,
    DISCARD
};

struct shot_view
{
    gui_ui ui;
    gui_chrome* chrome;
    gui_widget *mode, *delay, *primary, *secondary, *copy;
    enum shot_page page;
    struct shot_image image;
    gui_rect preview, before;
    int anchor_x, anchor_y, dragging;
    int width, copied, closing, expired;
    gui_widget* action;
};

int shot_init(struct shot_view* view, gui_chrome* chrome);
void shot_page(struct shot_view* view, enum shot_page page);
void shot_draw(void* user, gui_canvas* canvas);
void shot_key(void* user, const gui_key* key);
void shot_button(void* user, int x, int y, unsigned button, int pressed);
void shot_motion(void* user, int x, int y);
void shot_cancel(void* user);

#endif
