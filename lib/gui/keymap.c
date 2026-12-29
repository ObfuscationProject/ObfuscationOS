/*
 * okgui keys: evdev key codes to key symbols and text with built-in US and UK ASCII
 * layouts. The compositor announces no XKB keymap yet (docs/COMPOSITOR.md:
 * `wl_keyboard.keymap` is `no_keymap`), and xkbcommon is not ported, so a
 * keymap file the compositor may send later is ignored here; text input is
 * limited to printable ASCII in both layouts. CJK text reaches the applications through
 * files and programs, not through an input method (a later increment).
 */
#include "gui.h"

#include <stdlib.h>
#include <string.h>

/* Unshifted and shifted characters for evdev codes 0..57. */
static const char plain[58] = {
    0,    0,   '1', '2',  '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0,   0,   'q', 'w', 'e', 'r',
    't',  'y', 'u', 'i',  'o', 'p', '[', ']', 0,   0,   'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';',
    '\'', '`', 0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,   '*', 0,   ' ',
};
static const char shifted[58] = {
    0,   0,   '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0,   0,   'Q', 'W', 'E', 'R',
    'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0,   0,   'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':',
    '"', '~', 0,   '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,   '*', 0,   ' ',
};

enum
{
    KEY_ESC = 1,
    KEY_BACKSPACE = 14,
    KEY_TAB = 15,
    KEY_ENTER = 28,
    KEY_LEFTCTRL = 29,
    KEY_LEFTSHIFT = 42,
    KEY_RIGHTSHIFT = 54,
    KEY_LEFTALT = 56,
    KEY_CAPSLOCK = 58,
    KEY_F1 = 59,
    KEY_F10 = 68,
    KEY_F11 = 87,
    KEY_F12 = 88,
    KEY_KPENTER = 96,
    KEY_RIGHTCTRL = 97,
    KEY_RIGHTALT = 100,
    KEY_HOME = 102,
    KEY_UP = 103,
    KEY_PAGEUP = 104,
    KEY_LEFT = 105,
    KEY_RIGHT = 106,
    KEY_END = 107,
    KEY_DOWN = 108,
    KEY_PAGEDOWN = 109,
    KEY_INSERT = 110,
    KEY_DELETE = 111,
};

void gui_key_translate(uint32_t code, uint32_t mods, int pressed, gui_key* out)
{
    memset(out, 0, sizeof(*out));
    out->code = code;
    out->mods = mods;
    out->pressed = pressed;
    switch (code)
    {
        case KEY_ESC:
            out->sym = GUI_KEY_ESCAPE;
            return;
        case KEY_BACKSPACE:
            out->sym = GUI_KEY_BACKSPACE;
            return;
        case KEY_TAB:
            out->sym = GUI_KEY_TAB;
            return;
        case KEY_ENTER:
        case KEY_KPENTER:
            out->sym = GUI_KEY_ENTER;
            return;
        case KEY_LEFTCTRL:
        case KEY_RIGHTCTRL:
        case KEY_LEFTSHIFT:
        case KEY_RIGHTSHIFT:
        case KEY_LEFTALT:
        case KEY_RIGHTALT:
        case KEY_CAPSLOCK:
            out->sym = GUI_KEY_MODIFIER;
            return;
        case KEY_HOME:
            out->sym = GUI_KEY_HOME;
            return;
        case KEY_UP:
            out->sym = GUI_KEY_UP;
            return;
        case KEY_PAGEUP:
            out->sym = GUI_KEY_PAGE_UP;
            return;
        case KEY_LEFT:
            out->sym = GUI_KEY_LEFT;
            return;
        case KEY_RIGHT:
            out->sym = GUI_KEY_RIGHT;
            return;
        case KEY_END:
            out->sym = GUI_KEY_END;
            return;
        case KEY_DOWN:
            out->sym = GUI_KEY_DOWN;
            return;
        case KEY_PAGEDOWN:
            out->sym = GUI_KEY_PAGE_DOWN;
            return;
        case KEY_INSERT:
            out->sym = GUI_KEY_INSERT;
            return;
        case KEY_DELETE:
            out->sym = GUI_KEY_DELETE;
            return;
        case KEY_F11:
            out->sym = GUI_KEY_F11;
            return;
        case KEY_F12:
            out->sym = GUI_KEY_F12;
            return;
        default:
            break;
    }
    if (code >= KEY_F1 && code <= KEY_F10)
    {
        out->sym = GUI_KEY_F1 + (int)(code - KEY_F1);
        return;
    }
    const char* layout = getenv("OK_KEYBOARD");
    if (layout && !strcmp(layout, "gb"))
    {
        const int upper = (mods & GUI_MOD_SHIFT) != 0;
        char mapped = code == 86            ? (upper ? '|' : '\\')
                      : code == 43          ? (upper ? '~' : '#')
                      : upper && code == 3  ? '"'
                      : upper && code == 40 ? '@'
                                            : 0;
        if (mapped)
        {
            out->sym = GUI_KEY_CHAR;
            out->utf8[0] = mapped;
            return;
        }
    }
    if (code >= sizeof(plain) || !plain[code])
    {
        out->sym = GUI_KEY_NONE;
        return;
    }
    char c = plain[code];
    int shift = (mods & GUI_MOD_SHIFT) != 0;
    if ((mods & GUI_MOD_CAPS) && c >= 'a' && c <= 'z')
    {
        shift = !shift;
    }
    out->sym = GUI_KEY_CHAR;
    out->utf8[0] = shift ? shifted[code] : c;
}

uint32_t gui_key_track_mods(uint32_t mods, uint32_t code, int pressed)
{
    uint32_t bit = 0;
    switch (code)
    {
        case KEY_LEFTSHIFT:
        case KEY_RIGHTSHIFT:
            bit = GUI_MOD_SHIFT;
            break;
        case KEY_LEFTCTRL:
        case KEY_RIGHTCTRL:
            bit = GUI_MOD_CTRL;
            break;
        case KEY_LEFTALT:
        case KEY_RIGHTALT:
            bit = GUI_MOD_ALT;
            break;
        case KEY_CAPSLOCK:
            return pressed ? mods ^ GUI_MOD_CAPS : mods;
        default:
            return mods;
    }
    return pressed ? mods | bit : mods & ~bit;
}

static char fold_ascii(char c)
{
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

int gui_prefix_key(gui_prefix* prefix, const gui_key* key, int selected, int count, gui_row_name name, void* context)
{
    if (key->sym != GUI_KEY_CHAR || (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT | GUI_MOD_SUPER)) || !key->utf8[0])
    {
        if (key->sym != GUI_KEY_MODIFIER)
        {
            prefix->text[0] = 0;
        }
        return -1;
    }
    if (key->pressed != 1 || !count)
    {
        return -1;
    }
    size_t n = strlen(prefix->text), bytes = strlen(key->utf8);
    if (n + bytes >= sizeof(prefix->text))
    {
        n = 0;
    }
    /* Extend from the current row. On a miss, start a new search after it.
     * This also lets repeated initials cycle between names. */
    for (;;)
    {
        memcpy(prefix->text + n, key->utf8, bytes + 1);
        int start = selected < 0 ? 0 : selected + !n;
        for (int i = 0; i < count; ++i)
        {
            int row = (start + i) % count;
            const char* label = name(context, row);
            size_t j = 0;
            while (prefix->text[j] && fold_ascii(label[j]) == fold_ascii(prefix->text[j]))
            {
                ++j;
            }
            if (!prefix->text[j])
            {
                return row;
            }
        }
        if (!n)
        {
            prefix->text[0] = 0;
            return -1;
        }
        n = 0;
    }
}
