#include "../../lib/gui/window.c"

static void cancel(void* user)
{
    gui_ui_pointer_cancel(user);
}

static void button(void* user, int x, int y, uint32_t code, int pressed)
{
    gui_ui_pointer_button(user, x, y, code, pressed);
}

int test_window_leave(gui_ui* ui)
{
    gui_window window = {
        .left_down = 1,
        .clicks = 1,
        .pointer_x = 10,
        .pointer_y = 10,
        .user = ui,
        .handlers = {.pointer_cancel = cancel, .pointer_button = button}
    };
    pointer_leave(&window, NULL, 0, NULL);
    return !window.left_down && !window.clicks;
}
