#ifndef OK_GUI_TEXTINPUT_POPUP_H
#define OK_GUI_TEXTINPUT_POPUP_H
#include "textinput_protocol.h"

struct ti_popup
{
    gui_fontset* fonts;
    uint32_t window;
    int x, y, width, step;
    struct ti_reply page;
};

void ti_popup_close(struct ti_popup* popup, int windows);
void ti_popup_show(
    struct ti_popup* popup,
    int windows,
    pid_t peer,
    int width,
    int height,
    const gui_text_state* caret,
    const struct ti_reply* reply
);

#endif
