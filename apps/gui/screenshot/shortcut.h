#ifndef OK_SCREENSHOT_SHORTCUT_H
#define OK_SCREENSHOT_SHORTCUT_H

#include "../session/shot.h"
#include "shortcuts.h"

static inline int shot_shortcut(int action)
{
    return (unsigned)action <= GUI_SC_AREA ? SHOT_SCREEN + action : 0;
}
#endif
