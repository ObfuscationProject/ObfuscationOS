/* Popups share their parent's connection. The keyboard stays on the toplevel. */
#include "shell.h"
#include "window.h"

#include <errno.h>

#include <stdlib.h>

gui_window* native_popup(gui_window* parent, gui_rect rect, const gui_window_handlers* handlers, void* user)
{
    gui_window* popup = calloc(1, sizeof(*popup));
    if (!popup)
    {
        return NULL;
    }
    struct ok_window_create create = {
        .size = sizeof(create),
        .kind = OK_WINDOW_KIND_POPUP,
        .parent = parent->client.window,
        .x = rect.x,
        .y = rect.y,
        .width = rect.width,
        .height = rect.height
    };
    if (native_request(parent, OK_WINDOW_IOC_CREATE_WINDOW, &create) < 0)
    {
        free(popup);
        return NULL;
    }
    popup->parent = parent;
    popup->fd = parent->fd;
    popup->client.window = create.window;
    popup->transparent = 1;
    gui_native_configure(&popup->client, rect.width, rect.height, 0);
    if (native_reserve(popup) < 0)
    {
        int error = errno;
        ioctl(parent->fd, OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)create.window);
        free(popup);
        errno = error;
        return NULL;
    }
    popup->handlers = *handlers;
    popup->user = user;
    popup->sibling = parent->popups;
    parent->popups = popup;
    return popup;
}

/* A callback can close its own popup, including from inside a draw. */
void native_collect(gui_window* window)
{
    gui_window** link = &window->popups;
    while (*link)
    {
        gui_window* popup = *link;
        if (!popup->closing)
        {
            link = &popup->sibling;
            continue;
        }
        *link = popup->sibling;
        native_unmap(popup);
        int result;
        do
        {
            result = ioctl(window->fd, OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)popup->client.window);
        } while (result < 0 && errno == EINTR);
        free(popup);
    }
}

static void draw_menu(void* user, gui_canvas* canvas)
{
    gui_window* parent = user;
    gui_fill(canvas, 0, 0, canvas->width, canvas->height, GUI_TRANSPARENT);
    gui_ui_draw_menu(parent->handlers.widgets, canvas);
}

static void menu_button(void* user, int x, int y, uint32_t button, int pressed)
{
    gui_window* parent = user;
    gui_ui* ui = parent->handlers.widgets;
    if (ui->menu_open >= 0 && parent->handlers.pointer_button)
    {
        gui_widget* menu = &ui->widgets[ui->menu_open];
        parent->handlers.pointer_button(parent->user, x + menu->x, y + menu->y, button, pressed);
    }
}

static void dismiss_menu(void* user)
{
    gui_window* parent = user;
    gui_ui* ui = parent->handlers.widgets;
    if (ui->menu_open >= 0)
    {
        gui_menu_toggle(ui, &ui->widgets[ui->menu_open]);
        gui_window_redraw(parent);
    }
}

void native_menu(gui_window* window)
{
    gui_ui* ui = window->handlers.widgets;
    if (!ui)
    {
        return;
    }
    if (ui->menu_open < 0)
    {
        if (window->menu)
        {
            window->menu->closing = 1;
            window->menu = NULL;
        }
        ui->menu_popup = 0;
        window->inline_menu = 0;
        return;
    }
    if (window->inline_menu)
    {
        return;
    }
    if (!window->menu)
    {
        gui_widget* menu = &ui->widgets[ui->menu_open];
        gui_rect area = {menu->x, menu->y, menu->width + OK_THEME_SHADOW_BUTTON, menu->height + OK_THEME_SHADOW_BUTTON};
        const gui_window_handlers handlers = {.draw = draw_menu, .pointer_button = menu_button};
        window->menu = native_popup(window, area, &handlers, window);
        if (!window->menu)
        {
            window->inline_menu = 1; /* Retry on the next opening, not on every event. */
            return;
        }
        window->menu->dismiss = dismiss_menu;
        ui->menu_popup = 1;
        gui_window_redraw(window);
        native_cursor(window->menu, OK_WINDOW_CURSOR_HAND);
    }
    else if (ui->dirty)
    {
        gui_window_redraw(window->menu);
    }
}
