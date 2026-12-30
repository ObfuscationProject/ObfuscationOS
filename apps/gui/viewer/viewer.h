#ifndef OK_VIEWER_H
#define OK_VIEWER_H
#include "../../../lib/image/image.h"
#include "gui.h"

#include <stdatomic.h>

enum viewer_action
{
    PREVIOUS,
    NEXT,
    FIT,
    ACTUAL,
    SMALLER,
    LARGER,
    ROTATE,
    VIEWER_ACTIONS
};

enum
{
    VIEWER_ONE = 65536,
    VIEWER_PATH = 1024
};

typedef struct viewer
{
    gui_ui ui;
    gui_chrome* chrome;
    image picture;
    char path[VIEWER_PATH];
    const char* message;
    int width, height, top, bottom;
    int zoom, fit, turns, pan_x, pan_y;
    int dragging, last_x, last_y;
    int navigate, quit;
} viewer;

int viewer_init(viewer* v, gui_chrome* chrome, int width, int height);
void viewer_draw(viewer* v, gui_canvas* canvas);
void viewer_command(viewer* v, enum viewer_action action);
void viewer_key(viewer* v, const gui_key* key);
void viewer_button(viewer* v, int x, int y, unsigned button, int pressed);
void viewer_motion(viewer* v, int x, int y);
void viewer_wheel(viewer* v, int x, int y, int steps);
void viewer_cancel(viewer* v);
int viewer_neighbor(char path[VIEWER_PATH], int direction, const atomic_int* cancelled);
#endif
