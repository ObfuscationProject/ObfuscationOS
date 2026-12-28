/*
 * okgui key repeat: the held key and its deadline (gui.h). Pure: the callers
 * (window.c, shell.c) supply the monotonic time in milliseconds.
 *
 * Only keys that move or edit repeat. Escape, Enter, the function keys and
 * Ctrl or Alt chords act once per press: a held Ctrl+Q or F5 must not
 * confirm or copy again. A repeated press has gui_key.pressed == 2, as evdev.
 */
#include "gui.h"

#include <string.h>

void gui_repeat_configure(gui_repeat* repeat, int rate, int delay)
{
    repeat->rate = rate > 0 ? rate : 0;
    repeat->delay = delay > 0 ? delay : 0;
    if (!repeat->rate)
    {
        repeat->held = 0;
    }
}

static int repeats(const gui_key* key)
{
    switch (key->sym)
    {
        case GUI_KEY_CHAR:
            return !(key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT));
        case GUI_KEY_DELETE:
            return !(key->mods & GUI_MOD_SHIFT); /* Shift+Delete cuts. */
        case GUI_KEY_BACKSPACE:
        case GUI_KEY_TAB:
        case GUI_KEY_LEFT:
        case GUI_KEY_RIGHT:
        case GUI_KEY_UP:
        case GUI_KEY_DOWN:
        case GUI_KEY_HOME:
        case GUI_KEY_END:
        case GUI_KEY_PAGE_UP:
        case GUI_KEY_PAGE_DOWN:
            return 1;
        default:
            return 0;
    }
}

void gui_repeat_key(gui_repeat* repeat, const gui_key* key, uint64_t now)
{
    if (!key->pressed)
    {
        if (repeat->held && repeat->code == key->code)
        {
            repeat->held = 0;
        }
        return;
    }
    if (key->sym == GUI_KEY_MODIFIER)
    {
        return;
    }
    repeat->held = repeat->rate > 0 && repeats(key);
    repeat->code = key->code;
    repeat->due = now + (uint64_t)repeat->delay;
}

void gui_repeat_sync(gui_repeat* repeat, const gui_ui* ui)
{
    if (ui && repeat->held && (ui->text_field != repeat->field || ui->menu_open != repeat->menu))
    {
        gui_repeat_stop(repeat);
    }
}

void gui_repeat_input(gui_repeat* repeat, const gui_ui* ui, const gui_key* key, uint64_t now)
{
    gui_repeat_sync(repeat, ui);
    gui_repeat_key(repeat, key, now);
    if (ui && repeat->held && repeat->code == key->code)
    {
        repeat->field = ui->text_field;
        repeat->menu = ui->menu_open;
    }
}

void gui_repeat_stop(gui_repeat* repeat)
{
    repeat->held = 0;
}

int gui_repeat_timeout(const gui_repeat* repeat, uint64_t now)
{
    if (!repeat->held)
    {
        return -1;
    }
    return repeat->due <= now ? 0 : repeat->due - now > 60000 ? 60000 : (int)(repeat->due - now);
}

int gui_repeat_fire(gui_repeat* repeat, uint32_t mods, uint64_t now, gui_key* key)
{
    if (!repeat->held || now < repeat->due)
    {
        return 0;
    }
    /* From now, not from the deadline: a late client does not catch up. */
    repeat->due = now + (uint64_t)(1000 / repeat->rate);
    gui_key_translate(repeat->code, mods, 2, key);
    if (!repeats(key))
    {
        gui_repeat_stop(repeat);
        return 0;
    }
    return 1;
}
