#ifndef OK_GUI_TEXTINPUT_POPUP_H
#define OK_GUI_TEXTINPUT_POPUP_H
#include "textinput_protocol.h"

#if TI_ENABLED && !defined(OK_IME_HEADLESS)
struct ti_page
{
    uint32_t window, buffers[OK_WINDOW_MAX_BUFFERS];
};

struct ti_popup
{
    gui_fontset* fonts;
    struct ti_page live, retired[OK_WINDOW_MAX_WINDOWS];
    uint32_t serial;
    int width, height, step, rows, redraw, visible;
    int hit_width, hit_height, hit_rows, delay;
    int64_t retry;
    struct ti_reply page;
};

void ti_popup_close(struct ti_popup* popup, int windows);
void ti_popup_retire(struct ti_popup* popup, int windows);
void ti_popup_show(struct ti_popup* popup, int windows, const struct ti_reply* reply);
int ti_popup_timeout(const struct ti_popup* popup, int timeout);
void ti_popup_draw(struct ti_popup* popup, int windows);
int ti_popup_event(struct ti_popup* popup, int windows, const ti_event* event);
#endif
#endif
