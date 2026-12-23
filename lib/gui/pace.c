/* okgui key repeat against a slow compositor (wayland.h). */
#include "gui.h"
#include "wayland.h"

static void answered(void* data, struct wl_callback* callback, uint32_t serial)
{
    (void)serial;
    struct gui_pace* pace = data;
    wl_callback_destroy(callback);
    pace->callback = NULL;
    ++pace->answers;
}

static const struct wl_callback_listener listener = {.done = answered};

void gui_pace_drop(struct gui_pace* pace)
{
    if (pace->callback)
    {
        wl_callback_destroy(pace->callback);
    }
    pace->callback = NULL;
    pace->answers = 0;
}

void gui_pace_ask(struct gui_pace* pace, struct wl_display* display, const struct gui_repeat* repeat)
{
    if (gui_repeat_timeout(repeat, gui_now_ms()) != 0)
    {
        gui_pace_drop(pace); /* released, or another key */
        return;
    }
    if (pace->callback)
    {
        return;
    }
    pace->callback = wl_display_sync(display);
    if (pace->callback)
    {
        wl_callback_add_listener(pace->callback, &listener, pace);
    }
}

int gui_pace_timeout(const struct gui_pace* pace, const struct gui_repeat* repeat)
{
    return pace->callback ? -1 : gui_repeat_timeout(repeat, gui_now_ms());
}

int gui_pace_answered(struct gui_pace* pace)
{
    if (pace->answers < 2)
    {
        return 0;
    }
    pace->answers = 0;
    return 1;
}
