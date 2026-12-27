/* The service routes physical keys. The program owns translation and repeat. */
#include "window.h"

#include <stdlib.h>

static uint32_t modifiers(uint32_t mask)
{
    return (mask & OK_WINDOW_MODIFIER_SHIFT ? GUI_MOD_SHIFT : 0)
           | (mask & OK_WINDOW_MODIFIER_CONTROL ? GUI_MOD_CTRL : 0)
           | (mask & (OK_WINDOW_MODIFIER_ALT | OK_WINDOW_MODIFIER_ALT_GR) ? GUI_MOD_ALT : 0)
           | (mask & OK_WINDOW_MODIFIER_CAPS_LOCK ? GUI_MOD_CAPS : 0);
}

static void cancel_buttons(gui_window* window)
{
    if (window->buttons && window->handlers.pointer_cancel)
    {
        window->handlers.pointer_cancel(window->user);
    }
    window->buttons = 0;
    window->clicks = 0;
}

static void focus(gui_window* window, int focused, uint32_t mods)
{
    int changed = focused != window->focused;
    window->focused = focused;
    window->mods = focused ? mods : 0;
    window->press = 0;
    gui_repeat_stop(&window->repeat);
    if (window->paste_pending)
    {
        window->paste_error = EPERM;
    }
    cancel_buttons(window);
    if (changed && window->handlers.focus && !window->quit)
    {
        window->handlers.focus(window->user, focused);
    }
}

static int contains(const gui_widget* widget, int x, int y)
{
    return widget->visible && !widget->disabled && x >= widget->x && y >= widget->y && x < widget->x + widget->width
           && y < widget->y + widget->height;
}

static void cursor(gui_window* window, int x, int y)
{
    gui_ui* ui = window->handlers.widgets;
    if (!ui)
    {
        return;
    }
    uint32_t shape = OK_WINDOW_CURSOR_ARROW;
    for (int i = ui->count - 1; i >= 0; --i)
    {
        gui_widget* widget = &ui->widgets[i];
        if (!contains(widget, x, y))
        {
            continue;
        }
        if (widget->kind == GUI_ENTRY || widget->kind == GUI_SECRET || widget->content_text_state)
        {
            shape = OK_WINDOW_CURSOR_TEXT;
        }
        else if (
            widget->kind == GUI_BUTTON || widget->kind == GUI_SEGMENTED || widget->kind == GUI_MENU
            || widget->kind == GUI_LIST
        )
        {
            shape = OK_WINDOW_CURSOR_HAND;
        }
        break;
    }
    native_cursor(window, shape);
}

static void button(gui_window* window, const struct ok_window_event* event)
{
    uint32_t code = event->values[0];
    if (code < OK_INPUT_BTN_LEFT || code >= OK_INPUT_BTN_LEFT + 8)
    {
        return;
    }
    uint32_t bit = 1u << (code - OK_INPUT_BTN_LEFT);
    int pressed = event->values[1];
    if (!pressed && !(window->buttons & bit))
    {
        return; /* The grab was cancelled. */
    }
    if (code != OK_INPUT_BTN_LEFT && gui_native_cancelled_release(&window->client, event))
    {
        window->client.left_down = 0;
        cancel_buttons(window);
        return;
    }
    int moved = window->x != event->values[2] || window->y != event->values[3];
    window->x = event->values[2];
    window->y = event->values[3];
    if (pressed)
    {
        window->press = event->serial;
        if (event->serial == window->dismissed && window->handlers.widgets && code == OK_INPUT_BTN_LEFT)
        {
            gui_ui* ui = window->handlers.widgets;
            for (int i = 0; i < ui->count; ++i)
            {
                gui_widget* menu = &ui->widgets[i];
                if (menu->kind == GUI_MENU && contains(menu->anchor, window->x, window->y))
                {
                    return; /* This press closed the anchor's popup. */
                }
            }
        }
        window->buttons |= bit;
        int again = window->clicks && window->clicks < 3 && code == window->click_button
                    && event->milliseconds - window->click_time <= 400
                    && llabs((long long)window->x - window->click_x) <= 4
                    && llabs((long long)window->y - window->click_y) <= 4;
        window->clicks = again ? window->clicks + 1 : 1;
        window->click_time = event->milliseconds;
        window->click_button = code;
        window->click_x = window->x;
        window->click_y = window->y;
        pressed = window->clicks;
    }
    else
    {
        /* Queued edges precede the coalesced pointer position. */
        if (moved && window->handlers.pointer_motion)
        {
            window->handlers.pointer_motion(window->user, window->x, window->y);
        }
        window->buttons &= ~bit;
    }
    if (!window->quit && !window->closing && window->handlers.pointer_button)
    {
        window->handlers.pointer_button(window->user, window->x, window->y, code, pressed);
    }
}

void native_key(gui_window* window, const gui_key* key)
{
    if (window->input && gui_text_input_key(window->input, key))
    {
        return;
    }
    if (window->handlers.key)
    {
        window->handlers.key(window->user, key);
    }
}

void native_input(gui_window* window, const struct ok_window_event* event, enum gui_native_action action)
{
    const int32_t* value = event->values;
    switch (event->type)
    {
        case OK_WINDOW_EVENT_SYNC_LOST:
            focus(window, event->window == window->client.window, modifiers(event->modifiers));
            break;
        case OK_WINDOW_EVENT_FOCUS:
            focus(window, value[0] != 0, modifiers(event->modifiers));
            break;
        case OK_WINDOW_EVENT_KEY:
        {
            if (value[1] && !window->focused)
            {
                break;
            }
            if (value[1])
            {
                window->press = event->serial;
            }
            gui_key key;
            window->mods = window->focused ? modifiers(event->modifiers) : 0;
            gui_key_translate(value[0], window->mods, value[1], &key);
            gui_repeat_key(&window->repeat, &key, gui_now_ms());
            gui_ui* ui = window->handlers.widgets;
            if (ui && window->repeat.held && window->repeat.code == key.code)
            {
                window->repeat_field = ui->text_field;
                window->repeat_menu = ui->menu_open;
            }
            native_key(window, &key);
            gui_wipe(&key, sizeof(key));
            break;
        }
        case OK_WINDOW_EVENT_BUTTON:
            if (action == GUI_NATIVE_CANCEL)
            {
                cancel_buttons(window);
            }
            else if (value[0] != OK_INPUT_BTN_LEFT || action == GUI_NATIVE_PRESS || action == GUI_NATIVE_RELEASE)
            {
                button(window, event);
            }
            break;
        case OK_WINDOW_EVENT_POINTER:
            window->x = value[0];
            window->y = value[1];
            if (!value[2] && window->buttons)
            {
                cancel_buttons(window);
            }
            if (value[2])
            {
                cursor(window, value[0], value[1]);
            }
            if (value[2] && window->handlers.pointer_motion)
            {
                window->handlers.pointer_motion(window->user, window->x, window->y);
            }
            break;
        case OK_WINDOW_EVENT_WHEEL:
            if (value[0] && window->handlers.wheel)
            {
                /* The service counts up; widgets count down. */
                int steps = value[0] < -32767 ? -32767 : value[0] > 32767 ? 32767 : value[0];
                window->handlers.wheel(window->user, value[2], value[3], -steps);
            }
            break;
    }
}
