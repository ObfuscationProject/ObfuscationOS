/* Shared by native key dispatch, Settings and the quick guide. */
#ifndef OK_GUI_SHORTCUTS_H
#define OK_GUI_SHORTCUTS_H
#include "gui.h"
#include "notify.h"

#include <stdio.h>
#include <string.h>

enum gui_action_id
{
    GUI_SC_SCREEN,
    GUI_SC_WINDOW,
    GUI_SC_AREA,
    GUI_SC_LAUNCHER,
    GUI_SC_LEFT_HALF,
    GUI_SC_RIGHT_HALF,
    GUI_SC_MAXIMIZE,
    GUI_SC_RESTORE,
    GUI_SC_TOP_LEFT,
    GUI_SC_TOP_RIGHT,
    GUI_SC_BOTTOM_LEFT,
    GUI_SC_BOTTOM_RIGHT,
    GUI_SC_DESKTOP,
    GUI_SC_FILES,
    GUI_SC_LOCK,
    GUI_SC_NEXT,
    GUI_SC_PREVIOUS,
    GUI_SC_CLOSE,
    GUI_SC_BACK,
    GUI_SC_FORWARD,
    GUI_SC_MOVE_BACK,
    GUI_SC_MOVE_FORWARD,
    GUI_SC_ALL,
    GUI_SC_PANEL,
    GUI_SC_FIRST_PROGRAM,
    GUI_SC_LAST_PROGRAM = GUI_SC_FIRST_PROGRAM + 8,
    GUI_SC_COUNT,
    GUI_SC_ACCEPT,
    GUI_SC_CANCEL
};

struct gui_binding
{
    const char *en, *zh;
    unsigned code, mods;
};

#define GUI_PROGRAM_KEY(n) {"Panel " #n, "面板 " #n, 1 + n, GUI_MOD_SUPER}
static const struct gui_binding gui_bindings[GUI_SC_COUNT] = {
    {"Capture screen", "截取屏幕", 99, 0},
    {"Capture window", "截取窗口", 99, GUI_MOD_ALT},
    {"Capture area", "截取区域", 99, GUI_MOD_SHIFT},
    {"Launcher", "启动器", 125, 0},
    {"Left half", "左半屏", 105, GUI_MOD_SUPER},
    {"Right half", "右半屏", 106, GUI_MOD_SUPER},
    {"Maximise", "最大化", 103, GUI_MOD_SUPER},
    {"Restore", "还原", 108, GUI_MOD_SUPER},
    {"Top left", "左上角", 105, GUI_MOD_SUPER | GUI_MOD_SHIFT},
    {"Top right", "右上角", 106, GUI_MOD_SUPER | GUI_MOD_SHIFT},
    {"Bottom left", "左下角", 105, GUI_MOD_SUPER | GUI_MOD_ALT},
    {"Bottom right", "右下角", 106, GUI_MOD_SUPER | GUI_MOD_ALT},
    {"Show desktop", "显示桌面", 32, GUI_MOD_SUPER},
    {"Files", "文件管理器", 18, GUI_MOD_SUPER},
    {"Lock", "锁屏", 38, GUI_MOD_SUPER},
    {"Next window", "下一个窗口", 15, GUI_MOD_ALT},
    {"Previous window", "上一个窗口", 15, GUI_MOD_ALT | GUI_MOD_SHIFT},
    {"Close window", "关闭窗口", 62, GUI_MOD_ALT},
    {"Previous desktop", "上一个桌面", 105, GUI_MOD_SUPER | GUI_MOD_CTRL},
    {"Next desktop", "下一个桌面", 106, GUI_MOD_SUPER | GUI_MOD_CTRL},
    {"Move to previous", "移到上一个桌面", 105, GUI_MOD_SUPER | GUI_MOD_CTRL | GUI_MOD_SHIFT},
    {"Move to next", "移到下一个桌面", 106, GUI_MOD_SUPER | GUI_MOD_CTRL | GUI_MOD_SHIFT},
    {"On all desktops", "所有桌面显示", 30, GUI_MOD_SUPER | GUI_MOD_CTRL},
    {"Focus panel", "聚焦面板", 25, GUI_MOD_SUPER},
    GUI_PROGRAM_KEY(1),
    GUI_PROGRAM_KEY(2),
    GUI_PROGRAM_KEY(3),
    GUI_PROGRAM_KEY(4),
    GUI_PROGRAM_KEY(5),
    GUI_PROGRAM_KEY(6),
    GUI_PROGRAM_KEY(7),
    GUI_PROGRAM_KEY(8),
    GUI_PROGRAM_KEY(9)
};
#undef GUI_PROGRAM_KEY

typedef struct gui_shortcuts
{
    unsigned chord[GUI_SC_COUNT];
    int super_down;
} gui_shortcuts;

static inline unsigned gui_chord(unsigned code, unsigned mods)
{
    if (code > 255)
    {
        return 0;
    }
    if (code == 210)
    {
        code = 99;
    }
    if (code == 126)
    {
        code = 125;
    }
    return code | ((mods & ~GUI_MOD_CAPS) << 8);
}

static inline int gui_binding_for(const gui_shortcuts* keys, unsigned chord)
{
    for (int i = 0; i < GUI_SC_COUNT; ++i)
    {
        if (chord && keys->chord[i] == chord)
        {
            return i;
        }
    }
    return -1;
}

static inline int gui_valid_chord(unsigned chord)
{
    unsigned code = chord & 255, mods = chord >> 8;
    if (mods & ~(GUI_MOD_CTRL | GUI_MOD_SHIFT | GUI_MOD_ALT | GUI_MOD_SUPER))
    {
        return 0;
    }
    if (gui_notify_chord(code, mods) || (code == 66 && !mods) || (code == 68 && mods == GUI_MOD_SHIFT))
    {
        return 0;
    }
    if (code == 125)
    {
        return !mods;
    }
    if (code == 99 || (code >= 59 && code <= 68) || code == 87 || code == 88)
    {
        return 1;
    }
    if (!(mods & (GUI_MOD_SUPER | GUI_MOD_CTRL | GUI_MOD_ALT)))
    {
        return 0;
    }
    return (code >= 2 && code <= 11) || code == 15 || (code >= 16 && code <= 25) || (code >= 30 && code <= 38)
           || (code >= 44 && code <= 50) || code == 103 || code == 105 || code == 106 || code == 108;
}

static inline void gui_shortcuts_parse(gui_shortcuts* keys, const char* value)
{
    gui_shortcuts next = {0};
    if (strlen(value) == GUI_SC_COUNT * 4 && strspn(value, "0123456789abcdef") == GUI_SC_COUNT * 4)
    {
        for (int i = 0; i < GUI_SC_COUNT; ++i)
        {
            unsigned chord;
            if (sscanf(value + i * 4, "%4x", &chord) != 1 || !gui_valid_chord(chord)
                || gui_binding_for(&next, chord) >= 0)
            {
                break;
            }
            next.chord[i] = chord;
        }
        if (next.chord[GUI_SC_COUNT - 1])
        {
            *keys = next;
            return;
        }
    }
    keys->super_down = 0;
    for (int i = 0; i < GUI_SC_COUNT; ++i)
    {
        keys->chord[i] = gui_chord(gui_bindings[i].code, gui_bindings[i].mods);
    }
}

static inline void gui_shortcuts_read(gui_shortcuts* keys, const gui_settings_view* view)
{
    char value[160] = "";
    gui_settings_lookup(view, "shortcuts", value, sizeof(value));
    gui_shortcuts_parse(keys, value);
}

static inline void gui_shortcuts_load(gui_shortcuts* keys)
{
    gui_shortcuts_read(keys, NULL);
}

static inline void gui_shortcuts_write(const gui_shortcuts* keys, char* value)
{
    for (int i = 0; i < GUI_SC_COUNT; ++i)
    {
        snprintf(value + i * 4, 5, "%04x", keys->chord[i] & 65535);
    }
}

static inline int gui_shortcut(gui_shortcuts* keys, const gui_key* key)
{
    if (key->code == 125 || key->code == 126)
    {
        if (key->pressed)
        {
            if (key->pressed == 1)
            {
                keys->super_down = key->mods == (key->mods & (GUI_MOD_CAPS | GUI_MOD_SUPER)) ? (int)key->code : 0;
            }
            return -1;
        }
        int single = keys->super_down == (int)key->code;
        keys->super_down = 0;
        return single ? gui_binding_for(keys, 125) : -1;
    }
    if (key->pressed != 1)
    {
        return -1;
    }
    keys->super_down = 0;
    return gui_binding_for(keys, gui_chord(key->code, key->mods));
}

static inline void gui_shortcut_line(const gui_shortcuts* keys, int i, int zh, char* out, size_t size)
{
    static const char letters[] = "  1234567890    QWERTYUIOP    ASDFGHJKL     ZXCVBNM";
    unsigned code = keys->chord[i] & 255, mods = keys->chord[i] >> 8;
    char single[8] = {0};
    if (code < sizeof(letters))
    {
        single[0] = letters[code];
    }
    else if (code <= 88)
    {
        snprintf(single, sizeof(single), "F%u", code < 87 ? code - 58 : code - 76);
    }
    const char* name = code == 125   ? "Super"
                       : code == 15  ? "Tab"
                       : code == 99  ? "Print"
                       : code == 103 ? (zh ? "上" : "Up")
                       : code == 108 ? (zh ? "下" : "Down")
                       : code == 105 ? (zh ? "左" : "Left")
                       : code == 106 ? (zh ? "右" : "Right")
                                     : single;
    snprintf(
        out,
        size,
        "%s    %s%s%s%s%s",
        zh ? gui_bindings[i].zh : gui_bindings[i].en,
        mods & GUI_MOD_SUPER ? "Super+" : "",
        mods & GUI_MOD_CTRL ? "Ctrl+" : "",
        mods & GUI_MOD_ALT ? "Alt+" : "",
        mods & GUI_MOD_SHIFT ? "Shift+" : "",
        name
    );
}
#endif
