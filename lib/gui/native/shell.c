/* The shell connection owns watches and the clock. Layers own their pictures. */
#include "shell.h"

#include "../../../apps/lib/startup.h"
#include "textinput_start.h"
#include "window.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>

struct gui_layer
{
    gui_shell* shell;
    gui_layer* next;
    gui_window* popup;
    struct ok_window_layer layout;
};

struct gui_shell
{
    gui_window* root;
    gui_layer* overlays;
    int width, height, listed, channel;
    uint32_t tasks[OK_WINDOW_MAX_DESKTOP_WINDOWS];
    gui_shell_handlers handlers;
    void* user;
};

static int output(gui_shell* shell)
{
    struct ok_window_output info = {.size = sizeof(info)};
    if (native_request(shell->root, OK_WINDOW_IOC_GET_OUTPUT, &info) < 0)
    {
        return -1;
    }
    shell->width = info.width;
    shell->height = info.height;
    return 0;
}

int gui_shell_list_toplevels(gui_shell* shell)
{
    uint32_t cursor = 0;
    for (;;)
    {
        struct ok_window_toplevel item = {.size = sizeof(item), .cursor = cursor};
        if (native_request(shell->root, OK_WINDOW_IOC_GET_TOPLEVEL, &item) < 0)
        {
            return -1;
        }
        if (item.window && (item.cursor <= cursor || item.cursor > OK_WINDOW_MAX_DESKTOP_WINDOWS))
        {
            errno = EPROTO;
            return -1;
        }
        uint32_t end = item.window ? item.cursor : OK_WINDOW_MAX_DESKTOP_WINDOWS;
        while (cursor < end)
        {
            uint32_t old = shell->tasks[cursor];
            uint32_t id = cursor + 1 == end ? item.window : 0;
            shell->tasks[cursor++] = id;
            if (old && old != id && shell->handlers.toplevel_removed)
            {
                shell->handlers.toplevel_removed(shell->user, old);
            }
        }
        if (!item.window)
        {
            break;
        }
        if (shell->handlers.toplevel)
        {
            unsigned state = (item.state & OK_WINDOW_STATE_MINIMIZED ? GUI_TOPLEVEL_MINIMIZED : 0)
                             | (item.flags & OK_WINDOW_SCENE_FOCUSED ? GUI_TOPLEVEL_ACTIVATED : 0)
                             | (item.flags & OK_WINDOW_SCENE_UNRESPONSIVE ? GUI_TOPLEVEL_UNRESPONSIVE : 0);
            shell->handlers.toplevel(shell->user, item.window, item.pid, state, item.application, item.title);
        }
    }
    shell->listed = 1;
    if (shell->handlers.toplevel_done)
    {
        shell->handlers.toplevel_done(shell->user);
    }
    return 0;
}

static int changed(void* user, uint32_t type)
{
    gui_shell* shell = user;
    if (type == OK_WINDOW_EVENT_OUTPUT_CHANGED)
    {
        return output(shell);
    }
    if (type == OK_WINDOW_EVENT_LIST_CHANGED && shell->listed)
    {
        return gui_shell_list_toplevels(shell);
    }
    return 0;
}

gui_shell* gui_shell_open(const gui_shell_handlers* handlers, void* user)
{
    if (!handlers)
    {
        errno = EINVAL;
        return NULL;
    }
    gui_shell* shell = calloc(1, sizeof(*shell));
    if (!shell)
    {
        return NULL;
    }
    shell->channel = -1;
    if (getenv("OK_SHELL_START_FD"))
    {
        shell->channel = ti_start_grant("OK_SHELL_START_FD");
        if (shell->channel < 0)
        {
            free(shell);
            return NULL;
        }
    }
    shell->handlers = *handlers;
    shell->user = user;
    gui_window* root = shell->root = native_connect(OK_WINDOW_ROLE_SHELL);
    if (!root || (shell->channel >= 0 && !ti_start_byte(shell->channel, 1, 'S', ti_start_time() + TI_START_MS)))
    {
        goto failed;
    }
    root->user = user;
    root->handlers.ready = handlers->ready;
    root->handlers.timer = handlers->timer;
    root->shell = shell;
    root->global = changed;
    if (output(shell) < 0)
    {
        goto failed;
    }
#if OK_STARTUP_TRACE
    if (!shell->width || !shell->height)
    {
        const char* task = getenv("OK_GREETER_MODE") ? "greeter" : "shell";
        STARTUP(task, "granted");
        STARTUP_WAIT(task, "compositor");
    }
#endif
    /* The greeter needs a real extent before it lays out the form. */
    while (!shell->width || !shell->height)
    {
        struct pollfd p = {.fd = root->fd, .events = POLLIN};
        if (poll(&p, 1, -1) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            goto failed;
        }
        if (!(p.revents & POLLIN) || native_read_events(root) < 0)
        {
            goto failed;
        }
    }
    return shell;
failed:
{
    int error = errno;
    gui_shell_close(shell);
    errno = error;
    return NULL;
}
}

int gui_shell_control(const gui_shell* shell)
{
    return shell->channel;
}

void gui_shell_output(const gui_shell* shell, int* width, int* height)
{
    *width = shell->width;
    *height = shell->height;
}

static void task(gui_shell* shell, uint32_t id, uint32_t action)
{
    struct ok_window_task request = {.size = sizeof(request), .window = id, .action = action};
    /* A stale task can return ENXIO on a live connection. */
    while (ioctl(shell->root->fd, OK_WINDOW_IOC_TASK, &request) < 0 && errno == EINTR)
    {
    }
}

void gui_shell_activate(gui_shell* shell, uint32_t id)
{
    task(shell, id, OK_WINDOW_TASK_ACTIVATE);
}

void gui_shell_minimize(gui_shell* shell, uint32_t id)
{
    task(shell, id, OK_WINDOW_TASK_MINIMIZE);
}

void gui_shell_close_toplevel(gui_shell* shell, uint32_t id)
{
    task(shell, id, OK_WINDOW_TASK_CLOSE);
}

gui_layer* gui_layer_open(
    gui_shell* shell,
    const gui_layer_options* options,
    const gui_layer_handlers* handlers,
    void* user
)
{
    static const unsigned kinds[] =
        {OK_WINDOW_LAYER_BACKGROUND, OK_WINDOW_LAYER_PANEL, OK_WINDOW_LAYER_OVERLAY, OK_WINDOW_LAYER_LOCK};
    static const unsigned keyboards[] =
        {OK_WINDOW_KEYBOARD_NONE, OK_WINDOW_KEYBOARD_ON_DEMAND, OK_WINDOW_KEYBOARD_EXCLUSIVE};
    if (!shell || !handlers || !handlers->draw || !options || (unsigned)options->layer > GUI_LAYER_LOCK
        || (unsigned)options->keyboard > GUI_KEYBOARD_EXCLUSIVE)
    {
        errno = EINVAL;
        return NULL;
    }
    unsigned a = options->anchor;
    struct ok_window_layer layer = {
        .size = sizeof(layer),
        .layer = kinds[options->layer],
        .keyboard = keyboards[options->keyboard],
        .anchors = (a & GUI_ANCHOR_LEFT ? OK_WINDOW_EDGE_LEFT : 0) | (a & GUI_ANCHOR_TOP ? OK_WINDOW_EDGE_TOP : 0)
                   | (a & GUI_ANCHOR_RIGHT ? OK_WINDOW_EDGE_RIGHT : 0)
                   | (a & GUI_ANCHOR_BOTTOM ? OK_WINDOW_EDGE_BOTTOM : 0),
        .width = options->width,
        .height = options->height,
        .exclusive = options->exclusive,
        .top = options->top,
        .bottom = options->bottom,
        .left = options->left,
        .right = options->right
    };
    gui_layer* result = calloc(1, sizeof(*result));
    gui_window* window = calloc(1, sizeof(*window));
    struct ok_window_create create = {.size = sizeof(create), .kind = OK_WINDOW_KIND_LAYER};
    gui_window* root = shell->root;
    if (!result || !window || native_request(root, OK_WINDOW_IOC_CREATE_WINDOW, &create) < 0)
    {
        free(window);
        free(result);
        return NULL;
    }
    window->parent = root;
    /* The background would take the whole share. It waits for ordinary storage
     * instead, and the desktop runs without it. */
    window->whole = options->layer == GUI_LAYER_BACKGROUND || options->layer == GUI_LAYER_LOCK;
    window->reserved = options->layer == GUI_LAYER_PANEL || options->layer == GUI_LAYER_LOCK;
    window->fd = root->fd;
    window->client.window = layer.window = create.window;
    window->sibling = root->popups;
    root->popups = window;
    window->transparent = options->transparent;
    window->paints_background = options->paints_background && !options->transparent;
    window->user = user;
    window->secret = handlers->secret;
    window->leave = handlers->leave;
    if (options->preview)
    {
        char name[48];
        snprintf(name, sizeof(name), "okgui-preview-%u-%u", options->preview, options->zone);
        gui_window_set_title(window, name);
    }
    if (options->layer == GUI_LAYER_OVERLAY)
    {
        window->dismiss = handlers->dismissed;
    }
    gui_repeat_configure(&window->repeat, 25, 400);
    window->handlers = (gui_window_handlers){
        .draw = handlers->draw,
        .key = handlers->key,
        .key_cancel = handlers->key_cancel,
        .pointer_button = handlers->pointer_button,
        .pointer_motion = handlers->pointer_motion,
        .pointer_cancel = handlers->pointer_cancel,
        .wheel = handlers->wheel,
        .presented = handlers->presented,
        .focus = handlers->focus,
        .widgets = handlers->widgets
    };
    if (native_request(window, OK_WINDOW_IOC_SET_LAYER, &layer) < 0)
    {
        window->closing = 1;
        free(result);
        return NULL;
    }
    result->layout = layer;
    result->shell = shell;
    result->popup = window;
    result->next = shell->overlays;
    shell->overlays = result;
    return result;
}

void gui_panel_keyboard(gui_layer* layer, int idle)
{
    struct ok_window_layer layout = layer->layout;
    layout.keyboard = idle ? OK_WINDOW_KEYBOARD_EXCLUSIVE : OK_WINDOW_KEYBOARD_NONE;
    if (layout.keyboard != layer->layout.keyboard && !native_request(layer->popup, OK_WINDOW_IOC_SET_LAYER, &layout))
    {
        layer->layout = layout;
    }
}

void gui_layer_close(gui_layer* layer)
{
    if (!layer)
    {
        return;
    }
    gui_layer** link = &layer->shell->overlays;
    while (*link != layer)
    {
        link = &(*link)->next;
    }
    *link = layer->next;
    layer->popup->closing = 1;
    free(layer);
}

void gui_shell_close(gui_shell* shell)
{
    if (shell)
    {
        while (shell->overlays)
        {
            gui_layer_close(shell->overlays);
        }
        if (shell->channel >= 0)
        {
            close(shell->channel);
        }
        if (shell->root)
        {
            gui_window_close(shell->root);
        }
        free(shell);
    }
}

int gui_shell_watch(gui_shell* shell, int fd, short events)
{
    return gui_window_watch(shell->root, fd, events);
}

void gui_shell_unwatch(gui_shell* shell, int fd)
{
    gui_window_unwatch(shell->root, fd);
}

void gui_shell_set_timer(gui_shell* shell, int interval_ms)
{
    gui_window_set_timer(shell->root, interval_ms);
}

int gui_shell_run(gui_shell* shell)
{
    return gui_window_run(shell->root);
}

void gui_shell_quit(gui_shell* shell, int status)
{
    gui_window_quit(shell->root, status);
}

int gui_shell_dismissed_press(const gui_shell* shell)
{
    return shell->root->dismissed && shell->root->dismissed == shell->root->press;
}

void gui_layer_redraw(gui_layer* layer)
{
    gui_window* window = layer->popup;
    gui_layer_damage(layer, 0, 0, window->client.width, window->client.height);
}

void gui_layer_damage(gui_layer* layer, int x, int y, int width, int height)
{
    gui_window* window = layer->popup;
    int h = window->client.height;
    gui_damage changed = {0};
    gui_damage_add(&changed, window->client.width, h, (gui_rect){x, y, width, height});
    gui_window_damage(window, &changed);
}
