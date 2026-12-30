/* The service routes physical keys. The program owns translation and repeat. */
#include "../../audio/audio.h"
#include "access.h"
#include "desktop_keys.h"
#include "notify.h"
#include "seat_options.h"
#include "window.h"

#include <string.h>

static void cancel_buttons(gui_window* window)
{
    if (window->buttons && window->handlers.pointer_cancel)
    {
        window->handlers.pointer_cancel(window->user);
    }
    window->buttons = 0;
    window->clicks = 0;
}

void gui_window_preferences(gui_window* window)
{
    gui_shortcuts_load(&window->shortcuts);
    unsigned access = gui_access_read();
    if (access != window->access)
    {
        window->access = access;
        gui_window_redraw(window);
    }
}

static void cancel_keys(gui_window* window)
{
    gui_cancel_shortcuts(&window->shortcuts, &window->switch_key);
    if (window->handlers.key_cancel)
    {
        window->handlers.key_cancel(window->user);
    }
}

static void focus(gui_window* window, int focused, uint32_t mods)
{
    int changed = focused != window->focused;
    if (focused)
    {
        gui_seat_refresh(&window->repeat);
    }
    window->focused = focused;
    window->mods = focused ? mods : 0;
    window->press = 0;
    memset(window->consumed, 0, sizeof(window->consumed));
    if (!changed || !focused)
    {
        cancel_keys(window);
    }
    if (focused && !window->parent && !window->shell)
    {
        gui_window_preferences(window);
    }
    gui_repeat_stop(&window->repeat);
    if (window->paste.pending)
    {
        window->paste.error = EPERM;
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
    uint32_t shape = window->handlers.text_cursor ? OK_WINDOW_CURSOR_TEXT : OK_WINDOW_CURSOR_ARROW;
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
    if (!pressed && (!(window->buttons & bit) || window->button_serial[code - OK_INPUT_BTN_LEFT] != event->serial))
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
        if (event->serial && event->serial == window->dismissed && window->handlers.widgets)
        {
            window->client.left_down = 0;
            cancel_buttons(window);
            return;
        }
        window->button_serial[code - OK_INPUT_BTN_LEFT] = event->serial;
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

static void resize_to(gui_window* window, int action)
{
    struct ok_window_set set = {.size = sizeof(set), .window = window->client.window, .fields = OK_WINDOW_SET_STATE};
    if (action == GUI_SC_MAXIMIZE)
    {
        set.state = OK_WINDOW_STATE_MAXIMIZED;
        native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set);
        return;
    }
    if (action == GUI_SC_RESTORE && (!window->tile || (window->state & OK_WINDOW_STATE_MAXIMIZED)))
    {
        native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set);
        return;
    }
    struct ok_window_output info = {.size = sizeof(info)};
    if (native_request(window, OK_WINDOW_IOC_GET_OUTPUT, &info) < 0 || !info.work.width || !info.work.height)
    {
        return;
    }
    if (!window->tile)
    {
        window->saved_width = window->client.width;
        window->saved_height = window->client.height;
    }
    int width = window->saved_width, height = window->saved_height;
    if (action != GUI_SC_RESTORE)
    {
        if (!gui_tile_size(&info, action, &width, &height))
        {
            return;
        }
        native_fit(window, &width, &height);
    }
    /* v3 accepts size constraints and maximisation. Origins belong to the service. */
    set.fields |= OK_WINDOW_SET_LIMITS;
    set.minimum_width = set.maximum_width = width;
    set.minimum_height = set.maximum_height = height;
    if (!native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set))
    {
        window->tile = action != GUI_SC_RESTORE;
        set.fields = OK_WINDOW_SET_LIMITS;
        set.minimum_width = window->minimum_width;
        set.minimum_height = window->minimum_height;
        set.maximum_width = set.maximum_height = 0;
        native_request(window, OK_WINDOW_IOC_SET_WINDOW, &set);
    }
}

static int shortcut(gui_window* window, const gui_key* key)
{
    if (window->parent || window->shell || !window->focused)
    {
        return 0;
    }
    if (window->handlers.capture_shortcut && *window->handlers.capture_shortcut)
    {
        window->shortcuts.super_down = 0;
        return 0;
    }
    if (gui_notify_key(key))
    {
        window->shortcuts.super_down = 0;
        return 1;
    }
    int action = gui_desktop_key(&window->shortcuts, &window->switch_key, key);
    if (action < 0)
    {
        return key->code == 125 || key->code == 126;
    }
    if (action <= GUI_SC_AREA && window->handlers.screenshot)
    {
        window->handlers.screenshot(window->user, action);
        return 1;
    }
    if (action == GUI_SC_CLOSE)
    {
        if (window->handlers.close)
        {
            window->handlers.close(window->user);
        }
        else
        {
            gui_window_quit(window, 0);
        }
    }
    else if (action >= GUI_SC_LEFT_HALF && action <= GUI_SC_BOTTOM_RIGHT)
    {
        resize_to(window, action);
        if (action != GUI_SC_RESTORE)
        {
            gui_desktop_action(action);
        }
    }
    else
    {
        gui_forward_key(action, window->switch_key);
    }
    return 1;
}

void native_key(gui_window* window, const gui_key* key)
{
    if (!audio_key(key->code, key->pressed) && window->handlers.key)
    {
        window->handlers.key(window->user, key);
    }
}

void native_input(gui_window* window, const struct ok_window_event* event, enum gui_native_action action)
{
    const int32_t* value = event->values;
    if (window->handlers.pointer_mods)
    {
        *window->handlers.pointer_mods = gui_window_modifiers(event->modifiers);
    }
    switch (event->type)
    {
        case OK_WINDOW_EVENT_SYNC_LOST:
            focus(window, event->window == window->client.window, gui_window_modifiers(event->modifiers));
            break;
        case OK_WINDOW_EVENT_FOCUS:
            focus(window, value[0] != 0, gui_window_modifiers(event->modifiers));
            break;
        case OK_WINDOW_EVENT_KEY:
        {
            if (!value[1] && window->repeat.held
                && window->repeat.code == gui_seat_code(&window->repeat, (uint32_t)value[0])
                && window->repeat_serial != event->serial)
            {
                break;
            }
            if (value[1] && !window->focused)
            {
                break;
            }
            if (value[1])
            {
                window->press = event->serial;
            }
            gui_key key;
            window->mods = window->focused ? gui_window_modifiers(event->modifiers) : 0;
            gui_key_translate(gui_seat_code(&window->repeat, (uint32_t)value[0]), window->mods, value[1], &key);
            uint32_t* consumed = key.code < 256 ? &window->consumed[key.code] : NULL;
            if (!key.pressed && consumed && *consumed && *consumed != event->serial)
            {
                gui_wipe(&key, sizeof(key));
                break;
            }
            int handled = 0;
            if (event->flags & OK_WINDOW_RELEASE_CANCELLED)
            {
                cancel_keys(window);
                key.pressed = 0;
            }
            else
            {
                handled = shortcut(window, &key);
            }
            /* A modifier release can accept a switch and still belong to the program. */
            if (key.pressed)
            {
                if (consumed)
                {
                    *consumed = handled ? event->serial : 0;
                }
                if (handled)
                {
                    gui_repeat_stop(&window->repeat);
                }
            }
            else
            {
                handled = consumed && *consumed;
                if (handled)
                {
                    *consumed = 0;
                }
            }
            if (handled || window->closing)
            {
                gui_wipe(&key, sizeof(key));
                break;
            }
            gui_repeat_input(&window->repeat, window->handlers.widgets, &key, gui_now_ms());
            if (window->repeat.held && window->repeat.code == key.code)
            {
                window->repeat_serial = event->serial;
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
            if (!value[2] && window->leave)
            {
                window->leave(window->user);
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
                window->handlers.wheel(window->user, value[2], value[3], gui_seat_scroll(&window->repeat, -steps));
            }
            break;
    }
}
