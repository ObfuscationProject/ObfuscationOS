#ifndef OK_GUI_DESKTOP_KEYS_H
#define OK_GUI_DESKTOP_KEYS_H
#include <ok/uapi/window.h>
#include "../shortcuts.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdlib.h>

static inline uint32_t gui_window_modifiers(uint32_t mask)
{
    return (mask & OK_WINDOW_MODIFIER_SUPER ? GUI_MOD_SUPER : 0) | (mask & OK_WINDOW_MODIFIER_SHIFT ? GUI_MOD_SHIFT : 0)
           | (mask & OK_WINDOW_MODIFIER_CONTROL ? GUI_MOD_CTRL : 0)
           | (mask & (OK_WINDOW_MODIFIER_ALT | OK_WINDOW_MODIFIER_ALT_GR) ? GUI_MOD_ALT : 0)
           | (mask & OK_WINDOW_MODIFIER_CAPS_LOCK ? GUI_MOD_CAPS : 0);
}

/* The focused program can ask the shell for an action, never assert a trusted press. */
static inline void gui_desktop_action(int action)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime || *runtime != '/'
        || snprintf(address.sun_path, sizeof(address.sun_path), "%s/keys.sock", runtime)
               >= (int)sizeof(address.sun_path))
    {
        return;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
    {
        return;
    }
    if (!connect(fd, (struct sockaddr*)&address, sizeof(address)))
    {
        unsigned char byte = action;
        (void)!send(fd, &byte, 1, MSG_NOSIGNAL | MSG_DONTWAIT);
    }
    close(fd);
}

static inline void gui_cancel_shortcuts(gui_shortcuts* keys, int* held)
{
    keys->super_down = 0;
    if (*held)
    {
        *held = 0;
        gui_desktop_action(GUI_SC_CANCEL);
    }
}

static inline int gui_desktop_key(gui_shortcuts* keys, int* held, const gui_key* key)
{
    if (*held && ((!key->pressed && !(key->mods & *held)) || (key->pressed == 1 && key->code == 1)))
    {
        *held = 0;
        keys->super_down = 0;
        return key->pressed ? GUI_SC_CANCEL : GUI_SC_ACCEPT;
    }
    int action = gui_shortcut(keys, key);
    if (action == GUI_SC_NEXT || action == GUI_SC_PREVIOUS)
    {
        *held = key->mods & (GUI_MOD_ALT | GUI_MOD_SUPER | GUI_MOD_CTRL);
    }
    return action;
}

static inline void gui_forward_key(int action, int held)
{
    gui_desktop_action(action);
    if (!held && (action == GUI_SC_NEXT || action == GUI_SC_PREVIOUS))
    {
        gui_desktop_action(GUI_SC_ACCEPT);
    }
}

static inline int gui_tile_size(const struct ok_window_output* info, int action, int* width, int* height)
{
    *width = (int)info->work.width / 2 - 2 * OK_THEME_BORDER_WINDOW;
    *height =
        (int)info->work.height / (action >= GUI_SC_TOP_LEFT ? 2 : 1) - OK_THEME_TITLE_HEIGHT - OK_THEME_BORDER_WINDOW;
    return *width > 0 && *height > 0;
}
#endif
