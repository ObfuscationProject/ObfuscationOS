/* The shell connection owns watches and the clock. Layers own their pictures. */
#include "shell.h"

#include "window.h"

#include <errno.h>

#include <stdlib.h>

struct gui_layer
{
    gui_shell* shell;
    gui_layer* next;
    gui_window* popup;
    gui_layer_handlers handlers;
    gui_layer_options options;
    void* user;
};

struct gui_shell
{
    gui_window* root;
    gui_layer *base, *panel, *overlays, *grab;
#ifdef OK_WINDOW_ROLE_SHELL
    int width, height, listed;
    uint32_t tasks[OK_WINDOW_MAX_DESKTOP_WINDOWS];
#endif
    gui_shell_handlers handlers;
    void* user;
};

#ifdef OK_WINDOW_ROLE_SHELL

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
    shell->handlers = *handlers;
    shell->user = user;
    gui_window* root = shell->root = native_connect(OK_WINDOW_ROLE_SHELL);
    if (!root)
    {
        free(shell);
        return NULL;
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
    window->fd = root->fd;
    window->client.window = layer.window = create.window;
    window->sibling = root->popups;
    root->popups = window;
    window->transparent = options->transparent;
    window->user = user;
    window->secret = handlers->secret;
    if (options->layer == GUI_LAYER_OVERLAY)
    {
        window->dismiss = handlers->dismissed;
    }
    gui_repeat_configure(&window->repeat, 25, 400);
    window->handlers = (gui_window_handlers){
        .draw = handlers->draw,
        .key = handlers->key,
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
    result->shell = shell;
    result->popup = window;
    result->next = shell->overlays;
    shell->overlays = result;
    return result;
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

#else
static gui_layer* keyboard(gui_shell* shell)
{
    for (gui_layer* layer = shell->overlays; layer; layer = layer->next)
    {
        if (layer->options.keyboard != GUI_KEYBOARD_NONE && layer->popup->client.displayed_width)
        {
            return layer;
        }
    }
    return shell->base;
}

static gui_layer* at(gui_shell* shell, int y)
{
    return shell->grab ? shell->grab : shell->panel && y < shell->panel->options.height ? shell->panel : shell->base;
}

static void draw(void* user, gui_canvas* canvas)
{
    gui_shell* shell = user;
    gui_layer* panel = shell->panel;
    int split = panel ? panel->options.height : 0;
    int top = canvas->bounds.y, bottom = top + canvas->bounds.height;
    if (shell->base && bottom > split)
    {
        gui_canvas part = *canvas;
        part.bounds.y = top < split ? split : top;
        part.bounds.height = bottom - part.bounds.y;
        gui_canvas_unclip(&part);
        shell->base->handlers.draw(shell->base->user, &part);
    }
    if (shell->panel && top < split)
    {
        gui_canvas part = *canvas;
        part.height = split < canvas->height ? split : canvas->height;
        part.bounds.height = (bottom < split ? bottom : split) - top;
        gui_canvas_unclip(&part);
        shell->panel->handlers.draw(shell->panel->user, &part);
    }
}

static int secret(void* user)
{
    gui_layer* layer = ((gui_shell*)user)->base;
    return layer && layer->handlers.secret && layer->handlers.secret(layer->user);
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    gui_shell* shell = user;
    if (shell->base && shell->base->handlers.presented)
    {
        shell->base->handlers.presented(shell->base->user, frame, digest);
    }
    if (shell->panel && shell->panel->handlers.presented)
    {
        shell->panel->handlers.presented(shell->panel->user, frame, digest);
    }
}

static void key(void* user, const gui_key* event)
{
    gui_layer* layer = keyboard(user);
    if (layer && layer->handlers.key)
    {
        layer->handlers.key(layer->user, event);
    }
}

static int text_state(void* user, gui_text_state* out)
{
    gui_layer* layer = keyboard(user);
    return layer && layer->handlers.text_state && layer->handlers.text_edit
           && layer->handlers.text_state(layer->user, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    gui_layer* layer = keyboard(user);
    layer->handlers.text_edit(layer->user, edit);
}

static void button(void* user, int x, int y, uint32_t code, int pressed)
{
    gui_shell* shell = user;
    gui_layer* layer = at(shell, y);
    shell->grab = shell->root->buttons ? layer : NULL;
    if (layer && layer->handlers.pointer_button)
    {
        layer->handlers.pointer_button(layer->user, x, y, code, pressed);
    }
}

static void cancel(void* user)
{
    gui_shell* shell = user;
    gui_layer* layer = shell->grab;
    shell->grab = NULL;
    if (layer && layer->handlers.pointer_cancel)
    {
        layer->handlers.pointer_cancel(layer->user);
    }
}

static void motion(void* user, int x, int y)
{
    gui_shell* shell = user;
    gui_layer* layer = at(shell, y);
    if (!shell->root->handlers.widgets)
    {
        native_cursor(shell->root, layer && layer == shell->panel ? OK_WINDOW_CURSOR_HAND : OK_WINDOW_CURSOR_ARROW);
    }
    if (layer && layer->handlers.pointer_motion)
    {
        layer->handlers.pointer_motion(layer->user, x, y);
    }
}

static void wheel(void* user, int x, int y, int steps)
{
    gui_layer* layer = at(user, y);
    if (layer && layer->handlers.wheel)
    {
        layer->handlers.wheel(layer->user, x, y, steps);
    }
}

static void ready(void* user, int fd, short events)
{
    gui_shell* shell = user;
    if (shell->handlers.ready)
    {
        shell->handlers.ready(shell->user, fd, events);
    }
}

static void timer(void* user)
{
    gui_shell* shell = user;
    if (shell->handlers.timer)
    {
        shell->handlers.timer(shell->user);
    }
}

static void closed(void* user)
{
    /* Closing a temporary shell frame is not a session request. */
    (void)user;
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
    shell->handlers = *handlers;
    shell->user = user;
    const gui_window_handlers events = {
        .draw = draw,
        .key = key,
        .text_state = text_state,
        .text_edit = text_edit,
        .pointer_button = button,
        .pointer_motion = motion,
        .pointer_cancel = cancel,
        .wheel = wheel,
        .ready = ready,
        .timer = timer,
        .presented = presented,
        .close = closed
    };
    shell->root = gui_window_open("Desktop", "org.obfuscationos.desktop", 800, 600, &events, shell);
    if (!shell->root || native_maximize(shell->root) < 0)
    {
        int error = errno;
        gui_shell_close(shell);
        errno = error;
        return NULL;
    }
    shell->root->secret = secret;
    return shell;
}

void gui_shell_output(const gui_shell* shell, int* width, int* height)
{
    *width = shell->root->client.width;
    *height = shell->root->client.height;
}

int gui_shell_list_toplevels(gui_shell* shell)
{
    (void)shell;
    errno = ENOTSUP;
    return -1;
}

void gui_shell_activate(gui_shell* shell, uint32_t id)
{
    (void)shell, (void)id;
    errno = ENOTSUP;
}

void gui_shell_minimize(gui_shell* shell, uint32_t id)
{
    (void)shell, (void)id;
    errno = ENOTSUP;
}

void gui_shell_close_toplevel(gui_shell* shell, uint32_t id)
{
    (void)shell, (void)id;
    errno = ENOTSUP;
}

gui_layer* gui_layer_open(
    gui_shell* shell,
    const gui_layer_options* options,
    const gui_layer_handlers* handlers,
    void* user
)
{
    if (!shell || !options || !handlers || !handlers->draw)
    {
        errno = EINVAL;
        return NULL;
    }
    gui_window* root = shell->root;
    gui_layer** slot;
    switch (options->layer)
    {
        case GUI_LAYER_BACKGROUND:
        case GUI_LAYER_LOCK:
            slot = &shell->base;
            break;
        case GUI_LAYER_PANEL:
            slot = &shell->panel;
            break;
        case GUI_LAYER_OVERLAY:
            slot = &shell->overlays;
            break;
        default:
            errno = EINVAL;
            return NULL;
    }
    if (*slot && slot != &shell->overlays)
    {
        errno = EBUSY;
        return NULL;
    }
    gui_layer* layer = calloc(1, sizeof(*layer));
    if (!layer)
    {
        return NULL;
    }
    *layer = (gui_layer){.shell = shell, .options = *options, .handlers = *handlers, .user = user, .next = *slot};
    if (slot == &shell->overlays)
    {
        int x =
            options->anchor & GUI_ANCHOR_LEFT ? options->left : root->client.width - options->right - options->width;
        int y =
            options->anchor & GUI_ANCHOR_TOP ? options->top : root->client.height - options->bottom - options->height;
        gui_rect rect = {x, y, options->width, options->height};
        gui_window_handlers events = {
            .draw = handlers->draw,
            .pointer_button = handlers->pointer_button,
            .pointer_cancel = handlers->pointer_cancel,
            .pointer_motion = handlers->pointer_motion,
            .wheel = handlers->wheel,
            .presented = handlers->presented
        };
        layer->popup = native_popup(root, rect, &events, user);
        if (!layer->popup)
        {
            free(layer);
            return NULL;
        }
        if (options->keyboard != GUI_KEYBOARD_NONE)
        {
            gui_repeat_stop(&root->repeat);
            if (root->input)
            {
                gui_text_input_finish(root->input);
            }
        }
        layer->popup->dismiss = handlers->dismissed;
        layer->popup->secret = handlers->secret;
        layer->popup->transparent = options->transparent;
        native_cursor(layer->popup, OK_WINDOW_CURSOR_HAND);
    }
    else if (options->layer == GUI_LAYER_LOCK)
    {
        root->handlers.widgets = handlers->widgets;
        gui_window_set_title(root, "Greeter");
    }
    *slot = layer;
    gui_layer_redraw(layer);
    return layer;
}

void gui_layer_close(gui_layer* layer)
{
    if (!layer)
    {
        return;
    }
    gui_shell* shell = layer->shell;
    if (layer == keyboard(shell) && shell->root->input)
    {
        gui_text_input_finish(shell->root->input);
    }
    if (shell->grab == layer)
    {
        shell->grab = NULL;
    }
    if (layer->popup)
    {
        gui_layer** link = &shell->overlays;
        while (*link != layer)
        {
            link = &(*link)->next;
        }
        *link = layer->next;
        layer->popup->closing = 1;
        gui_repeat_stop(&shell->root->repeat);
    }
    else
    {
        if (shell->base == layer)
        {
            shell->root->handlers.widgets = NULL;
            shell->base = NULL;
        }
        else
        {
            shell->panel = NULL;
        }
        gui_window_redraw(shell->root);
    }
    free(layer);
}

#endif

void gui_shell_close(gui_shell* shell)
{
    if (shell)
    {
        while (shell->overlays)
        {
            gui_layer_close(shell->overlays);
        }
        free(shell->panel);
        free(shell->base);
        gui_window_close(shell->root);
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
    gui_window* window = layer->popup ? layer->popup : layer->shell->root;
    gui_layer_damage(layer, 0, 0, window->client.width, window->client.height);
}

void gui_layer_damage(gui_layer* layer, int x, int y, int width, int height)
{
    gui_window* window = layer->popup ? layer->popup : layer->shell->root;
    int h = layer == layer->shell->panel ? layer->options.height : window->client.height;
    gui_damage changed = {0};
    gui_damage_add(&changed, window->client.width, h, (gui_rect){x, y, width, height});
    gui_window_damage(window, &changed);
}
