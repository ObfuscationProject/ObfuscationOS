#include "../../lib/gui/shell.c"

static void cancel(void* user)
{
    gui_ui_pointer_cancel(user);
}

static void button(void* user, int x, int y, uint32_t code, int pressed)
{
    gui_ui_pointer_button(user, x, y, code, pressed);
}

int test_layer_leave(gui_ui* ui)
{
    gui_layer layer = {.left_down = 1, .user = ui, .handlers = {.pointer_cancel = cancel, .pointer_button = button}};
    gui_shell shell = {.pointer_focus = &layer};
    pointer_leave(&shell, NULL, 0, NULL);
    return !shell.pointer_focus && !layer.left_down;
}
