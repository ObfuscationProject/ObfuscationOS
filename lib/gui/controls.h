/* Internal bridge for clients that already own an okgui event loop. */
#ifndef OK_CONTROLS_H
#define OK_CONTROLS_H
#include "appkit.h"
#include "gui.h"

gui_widget* kit_control(gui_ui* ui, int kind, ak_rect r, const char* text, gui_action action, void* user);
void kit_background(gui_ui* ui, gui_canvas* canvas, int width, int height);
int kit_visible_rows(const gui_widget* widget);
int kit_row_at(const gui_widget* widget, int x, int y);
void kit_entry_move(gui_widget* widget, size_t caret, int extend);

static inline void kit_frame(gui_chrome* chrome, gui_canvas* canvas, int width, int height, const char* status)
{
    gui_chrome_status(chrome, canvas, width, height, status);
    if (chrome)
    {
        gui_chrome_draw(chrome, canvas, width, height, NULL);
    }
}
#endif
