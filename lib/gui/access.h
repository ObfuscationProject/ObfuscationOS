#ifndef OK_GUI_ACCESS_H
#define OK_GUI_ACCESS_H
#include "gui.h"

#include <string.h>

enum
{
    GUI_LESS_MOTION = 1,
    GUI_LARGE_TEXT = 2,
    GUI_CONTRAST = 4
};

static inline unsigned gui_access_value(const gui_settings_view* view)
{
    char text[8] = "";
    return gui_settings_lookup(view, "access", text, sizeof(text)) && strlen(text) == 1 && text[0] >= '0'
                   && text[0] <= '7'
               ? (unsigned)(text[0] - '0')
               : 0;
}

static inline unsigned gui_access_read(void)
{
    return gui_access_value(NULL);
}

static inline int gui_desktops_value(const gui_settings_view* view)
{
    char text[8] = "";
    return gui_settings_lookup(view, "desktops", text, sizeof(text)) && strlen(text) == 1 && text[0] >= '2'
                   && text[0] <= '8'
               ? text[0] - '0'
               : 2;
}

static inline int gui_desktops_read(void)
{
    return gui_desktops_value(NULL);
}

static inline uint32_t gui_contrast(uint32_t colour)
{
    switch (colour)
    {
        case OK_THEME_MUTED:
        case OK_THEME_MUTED_ON_AGED:
        case OK_THEME_TITLE_INACTIVE_TEXT:
        case OK_THEME_AGED_LINE:
        case OK_THEME_TEXT:
            return OK_THEME_INK;
        case OK_THEME_SMOKE:
        case OK_THEME_LINE_DARK:
        case OK_THEME_NOTE_TEXT:
        case OK_THEME_PAPER:
        case OK_THEME_TERM_FG:
            return OK_THEME_PAPER_HI;
        case OK_THEME_TERM_BG:
        case OK_THEME_DAI:
            return OK_THEME_SHADOW;
        default:
            return colour;
    }
}
#endif
