#ifndef OK_SCREENSHOT_SHORTCUT_H
#define OK_SCREENSHOT_SHORTCUT_H

#include "../session/shot.h"
#include "gui.h"

static inline int shot_shortcut(const gui_key* key)
{
    /* evdev SysRq / Print Screen, or the dedicated Print key. */
    if (key->pressed != 1 || (key->code != 99 && key->code != 210))
    {
        return 0;
    }
    switch (key->mods & ~GUI_MOD_CAPS)
    {
        case 0:
            return SHOT_SCREEN;
        case GUI_MOD_ALT:
            return SHOT_WINDOW;
        case GUI_MOD_SHIFT:
            return SHOT_AREA;
        default:
            return 0;
    }
}
#endif
