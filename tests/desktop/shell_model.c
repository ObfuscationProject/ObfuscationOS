#define _GNU_SOURCE
/* A shell with delayed output, independent surfaces and reused task slots. */
#include "native/window.h"
#include "shell.h"

#include <errno.h>
#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static gui_shell* shell;
static gui_layer* overlay;
static int channel[2], queries, created, removed, listed, focused, closed, clicked;
static unsigned tasks, moves, token;
static int drain;

int __real_poll(struct pollfd* fds, nfds_t count, int timeout);

int __wrap_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    if (drain)
    {
        assert(!timeout);
        drain = 0;
    }
    return __real_poll(fds, count, timeout);
}

int __wrap___poll_chk(struct pollfd* fds, nfds_t count, int timeout, size_t bytes)
{
    assert(bytes >= count * sizeof(*fds));
    return __wrap_poll(fds, count, timeout);
}

static void complete(void* user)
{
    gui_window_quit(user, 0);
}

static void send_event(unsigned type, unsigned window, unsigned serial, int a, int b)
{
    struct ok_window_event event =
        {.size = sizeof(event), .type = type, .window = window, .serial = serial, .values = {a, b, 0, 0}};
    assert(write(channel[0], &event, sizeof(event)) == sizeof(event));
}

int __wrap_open(const char* name, int flags, ...)
{
    if (strcmp(name, "/dev/windows"))
    {
        errno = ENOENT;
        return -1;
    }
    assert(!socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0, channel));
    return channel[1];
}

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    va_list ap;
    va_start(ap, op);
    switch (op)
    {
        case OK_WINDOW_IOC_CONNECT:
        {
            struct ok_window_connect* connect = va_arg(ap, struct ok_window_connect*);
            assert(connect->role == OK_WINDOW_ROLE_SHELL && connect->version == 3);
        }
        break;
        case OK_WINDOW_IOC_GET_BUDGET:
        {
            struct ok_window_budget* b = va_arg(ap, struct ok_window_budget*);
            b->pair_pixels = b->available_pixels = b->max_pixels = 1022 * 1024;
        }
        break;
        case OK_WINDOW_IOC_GET_OUTPUT:
        {
            struct ok_window_output* o = va_arg(ap, struct ok_window_output*);
            if (!queries++)
            {
                send_event(OK_WINDOW_EVENT_OUTPUT_CHANGED, 0, 0, 0, 0);
            }
            else
            {
                o->width = 800;
                o->height = 600;
            }
            break;
        }
        case OK_WINDOW_IOC_CREATE_WINDOW:
        {
            struct ok_window_create* w = va_arg(ap, struct ok_window_create*);
            if (w->kind == OK_WINDOW_KIND_POPUP)
            {
                if (w->serial == 83)
                {
                    w->window = 17;
                    break;
                }
                va_end(ap);
                errno = ENXIO;
                return -1;
            }
            assert(w->kind == OK_WINDOW_KIND_LAYER && !w->width && !w->height);
            w->window = ++created;
            break;
        }
        case OK_WINDOW_IOC_SET_LAYER:
        {
            struct ok_window_layer* l = va_arg(ap, struct ok_window_layer*);
            if (l->window == 1)
            {
                assert(l->layer == OK_WINDOW_LAYER_PANEL && l->exclusive == 34 && l->height == 34);
                assert(l->anchors == (OK_WINDOW_EDGE_LEFT | OK_WINDOW_EDGE_RIGHT | OK_WINDOW_EDGE_TOP));
                assert(l->keyboard == OK_WINDOW_KEYBOARD_NONE);
            }
            else
            {
                assert(l->window > 2 || l->layer == OK_WINDOW_LAYER_OVERLAY);
                assert(l->window > 2 || l->keyboard == OK_WINDOW_KEYBOARD_EXCLUSIVE);
            }
            break;
        }
        case OK_WINDOW_IOC_GET_TOPLEVEL:
        {
            struct ok_window_toplevel* t = va_arg(ap, struct ok_window_toplevel*);
            if (t->cursor == 0)
            {
                t->cursor = 256;
                t->window = listed ? 513 : 257;
                t->state = OK_WINDOW_STATE_MINIMIZED;
                t->flags = OK_WINDOW_SCENE_UNRESPONSIVE;
            }
            else
            {
                assert(t->cursor == 256);
            }
            break;
        }
        case OK_WINDOW_IOC_TASK:
        {
            struct ok_window_task* t = va_arg(ap, struct ok_window_task*);
            assert(t->window == 257);
            assert(
                t->action
                == (tasks == 0   ? OK_WINDOW_TASK_ACTIVATE
                    : tasks == 1 ? OK_WINDOW_TASK_MINIMIZE
                                 : OK_WINDOW_TASK_CLOSE)
            );
            ++tasks;
            va_end(ap);
            errno = ENXIO;
            return -1;
        }
        case OK_WINDOW_IOC_REPOSITION:
        {
            struct ok_window_reposition* r = va_arg(ap, struct ok_window_reposition*);
            assert(r->window == 17 && r->x == 61 && r->size == 28);
            assert(r->token && token != r->token);
            token = r->token;
            ++moves;
            break;
        }
        case OK_WINDOW_IOC_DESTROY_BUFFER:
            assert(va_arg(ap, unsigned long) == 77);
            break;
        case OK_WINDOW_IOC_DESTROY_WINDOW:
            break;
        default:
            assert(0);
    }
    va_end(ap);
    return 0;
}

static void task(void* user, uint32_t id, uint32_t pid, uint32_t state, const char* app, const char* title)
{
    assert(state == (GUI_TOPLEVEL_MINIMIZED | GUI_TOPLEVEL_UNRESPONSIVE));
    assert(id == (listed ? 513 : 257) && listed == removed);
    ++listed;
}

static void gone(void* user, uint32_t id)
{
    assert(id == 257);
    ++removed;
}

static void dismiss(void* user)
{
    ++closed;
    gui_layer_close(overlay);
}

static void abort_draw(void* user, gui_canvas* canvas)
{
    gui_window_quit(user, 1);
}

static void draw(void* user, gui_canvas* canvas)
{
    assert(0);
}

static void focus(void* user, int on)
{
    focused = on;
}

static void button(void* user, int x, int y, uint32_t code, int pressed)
{
    assert(pressed && closed == 1 && gui_shell_dismissed_press(shell));
    ++clicked;
    gui_shell_quit(shell, 0);
}

int main(void)
{
    gui_ui ui = {.menu_open = 0};
    ui.widgets[0].x = 61;
    gui_window popup = {.client.window = 17, .popup_x = 13};
    gui_window parent = {.menu = &popup, .handlers.widgets = &ui};
    native_menu(&parent);
    native_menu(&parent);
    assert(moves == 1 && popup.popup_x == 13);
    parent.menu = NULL;
    native_menu(&parent);
    assert(!parent.lost && !parent.inline_menu && ui.menu_open == -1);
    setenv("OK_DESKTOP", "7", 1);
    gui_shell_handlers events = {.toplevel = task, .toplevel_removed = gone};
    shell = gui_shell_open(&events, NULL);
    assert(shell && queries == 2 && !created);
    int w, h;
    gui_shell_output(shell, &w, &h);
    assert(w == 800 && h == 600);
    assert(!gui_shell_list_toplevels(shell));
    gui_shell_activate(shell, 257);
    gui_shell_minimize(shell, 257);
    gui_shell_close_toplevel(shell, 257);
    gui_layer_options options = {
        .layer = GUI_LAYER_PANEL,
        .anchor = GUI_ANCHOR_TOP | GUI_ANCHOR_LEFT | GUI_ANCHOR_RIGHT,
        .exclusive = 34,
        .height = 34
    };
    gui_layer_handlers handlers = {.draw = draw, .pointer_button = button};
    assert(gui_layer_open(shell, &options, &handlers, NULL));
    options = (gui_layer_options){
        .layer = GUI_LAYER_OVERLAY,
        .width = 200,
        .height = 100,
        .keyboard = GUI_KEYBOARD_EXCLUSIVE
    };
    handlers.dismissed = dismiss;
    handlers.focus = focus;
    overlay = gui_layer_open(shell, &options, &handlers, NULL);
    assert(overlay);
    token = 0;
    parent.fd = channel[1];
    parent.press = 83;
    parent.handlers.widgets = &ui;
    ui.menu_open = 0;
    parent.menu = native_popup(&parent, (gui_rect){0, 0, 768, 555}, &(gui_window_handlers){0}, NULL);
    assert(parent.menu && !parent.menu->client.width && !parent.menu->pictures[0].number);
    send_event(OK_WINDOW_EVENT_CONFIGURE, 17, 7, 70, 50);
    assert(native_read_events(&parent) == 1 && parent.menu->client.width == 70);
    native_menu(&parent);
    assert(moves == 2);
    ui.widgets[0].height = 32;
    send_event(OK_WINDOW_EVENT_CONFIGURE, 17, 8, 60, 45);
    assert(native_read_events(&parent) == 1 && parent.menu->client.width == 60);
    native_menu(&parent);
    assert(moves == 2);
    struct ok_window_event fit = {
        .size = sizeof(fit),
        .window = 17,
        .type = OK_WINDOW_EVENT_CONFIGURE,
        .serial = 9,
        .token = token,
        .values = {50, 43, 21, -7}
    };
    assert(write(channel[0], &fit, sizeof(fit)) == sizeof(fit));
    assert(native_read_events(&parent) == 1 && parent.menu->popup_x == 21);
    native_menu(&parent);
    assert(moves == 3);
    parent.menu->closing = 1;
    native_collect(&parent);
    assert(!parent.popups);
    gui_window connection = {.fd = channel[1], .shell = shell, .max_pixels = 1024 * 1024};
    gui_window layer = {.parent = &connection, .client.window = 7};
    connection.popups = &layer;
    send_event(OK_WINDOW_EVENT_CONFIGURE, 7, 6, 1280, 1024);
    assert(native_read_events(&connection) == 1);
    assert(layer.client.width * layer.client.height <= 1024 * 1024 && layer.client.height > 768);
    layer.pictures[1].number = 77;
    layer.client.busy[1] = 77;
    layer.state = OK_WINDOW_STATE_MINIMIZED;
    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, 7, 0, 77, 0);
    assert(native_read_events(&connection) == 1 && !layer.pictures[1].number);
    layer.state = 0;
    uint32_t pixels[16 * 16];
    gui_native_configure(&layer.client, 16, 16, 7);
    layer.pictures[0].number = 3;
    gui_canvas_init(&layer.pictures[0].canvas, pixels, 16, 16, 16);
    layer.handlers.draw = abort_draw;
    layer.user = &connection;
    assert(!native_draw(&layer) && connection.quit && !layer.client.waiting);
    connection.quit = 0;
    /* A dismissal in the last slot of a read quota must finish without more input. */
    connection.popups = calloc(1, sizeof(*connection.popups));
    assert(connection.popups);
    connection.popups->client.window = 9;
    connection.popups->dismiss_pending = 1;
    connection.popups->dismiss = complete;
    connection.popups->user = &connection;
    drain = 1;
    assert(!gui_window_run(&connection) && !drain);
    send_event(OK_WINDOW_EVENT_LIST_CHANGED, 0, 0, 0, 0);
    send_event(OK_WINDOW_EVENT_CLOSE, 1, 0, 0, 0);
    send_event(OK_WINDOW_EVENT_CONFIGURE, 1, 1, 800, 34);
    send_event(OK_WINDOW_EVENT_FOCUS, 2, 0, 1, 0);
    send_event(OK_WINDOW_EVENT_CLOSE, 2, 417, 0, 0);
    send_event(OK_WINDOW_EVENT_BUTTON, 1, 417, OK_INPUT_BTN_LEFT, 1);
    assert(!gui_shell_run(shell));
    assert(clicked == 1 && focused && tasks == 3 && listed == 2 && removed == 1);

    /* The share kept for the shell is for what the user cannot do without. */
    static const struct
    {
        unsigned layer;
        int whole, reserved;
    } kinds[] =
        {{GUI_LAYER_BACKGROUND, 1, 0}, {GUI_LAYER_PANEL, 0, 1}, {GUI_LAYER_OVERLAY, 0, 0}, {GUI_LAYER_LOCK, 1, 1}};

    for (int kind = 0; kind < 4; ++kind)
    {
        options.layer = kinds[kind].layer;
        assert(gui_layer_open(shell, &options, &handlers, NULL));
        const gui_window* opened = (*(gui_window**)shell)->popups; /* of the shell's first member, its connection */
        assert(opened->whole == kinds[kind].whole && opened->reserved == kinds[kind].reserved);
    }
    gui_shell_close(shell);
    close(channel[0]);
}
