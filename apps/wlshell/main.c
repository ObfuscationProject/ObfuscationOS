/*
 * wlshell: the test peer of the compositor's session mode (libwayland-client,
 * static musl). Three programs in one binary; the first two are driven by
 * lines on stdin:
 *
 *   wlshell NAME     a scripted client of WAYLAND_DISPLAY: flat-coloured
 *                    layer surfaces (ok_shell_v1) and toplevels, and the task
 *                    list
 *   wlshell --driver the guest gate's stand-in for sessiond, run by root: it
 *                    creates /run/wayland, starts the compositor as `display`,
 *                    speaks OKCOMP1 and starts clients as any uid
 *   wlshell          (no arguments, as PID1 starts services) a root notify
 *                    service that creates /run/wayland for `display`
 *
 * scripts/compositor_session.py has the scenario; the hosted test plays the
 * driver's part itself. Not a program of the distribution's desktop.
 *
 * Client commands (KEY names a surface of this client):
 *   layer KEY LAYER ANCHOR WIDTH HEIGHT ZONE KEYBOARD 0xRRGGBB
 *   window KEY WIDTH HEIGHT 0xRRGGBB
 *   unmap KEY | map KEY | destroy KEY | stubborn KEY (ignores close)
 *   maximize KEY | unmaximize KEY | minimize KEY
 *   list | activate ID | hide ID | close ID
 *   exit
 * Client records (OK_WLSHELL name=NAME ...):
 *   ready | configured key=K width=W height=H state=0xS | mapped key=K | presented key=K
 *   close key=K | dismissed key=K | focus key=K | unfocused key=K
 *   key key=K code=C state=0|1 | button key=K code=C state=0|1
 *   toplevel id=N state=S app_id=A title=T | removed id=N | done
 *   error interface=I code=C | disconnected | exit
 * Driver commands:
 *   start PATH [ARGS...]      the compositor PATH, uid 71, readiness on a pipe
 *   connect | drop            the control connection
 *   ctl TEXT                  sends "OKCOMP1 TEXT"
 *   client NAME UID DISPLAY   starts `wlshell NAME`
 *   to NAME TEXT              a line to its stdin
 *   run PATH [ARGS...]        a program as root (seatctl)
 *   signal SIGNO              to the compositor
 *   quit
 * Driver records: OK_DRIVER ready=1 | reply=LINE | eof | started pid=P |
 * exited name=N status=S | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "ok-shell-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <grp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <wayland-client.h>

#define SURFACES 8

struct client;

struct window
{
    struct client* client;
    char key[16];
    struct wl_surface* surface;
    struct ok_layer_surface_v1* layer;
    struct xdg_surface* xdg;
    struct xdg_toplevel* toplevel;
    struct zxdg_toplevel_decoration_v1* decoration;
    int width, height; /* wanted; a toplevel's configure of 0 keeps them */
    uint32_t colour, states;
    int stubborn, wanted, mapped; /* wanted: draw at the next configure */
};

static struct client
{
    const char* name;
    struct wl_display* display;
    struct wl_compositor* compositor;
    struct wl_shm* shm;
    struct wl_seat* seat;
    struct wl_keyboard* keyboard;
    struct wl_pointer* pointer;
    struct xdg_wm_base* wm_base;
    struct zxdg_decoration_manager_v1* decorations;
    struct ok_shell_v1* shell;
    struct ok_toplevel_list_v1* list;
    struct window windows[SURFACES];
    struct window *key_focus, *pointer_focus;
    int done;
} client;

/* One write per record: several processes share the console. */
static void emit(const char* prefix, const char* name, const char* format, va_list arguments)
{
    char line[512];
    int used = snprintf(line, sizeof(line), "%s%s ", prefix, name);
    int length = vsnprintf(line + used, sizeof(line) - (size_t)used - 1, format, arguments);
    if (length < 0)
    {
        return;
    }
    size_t size = (size_t)used + (size_t)length;
    if (size > sizeof(line) - 2)
    {
        size = sizeof(line) - 2;
    }
    line[size++] = '\n';
    if (write(1, line, size) < 0)
    {
        return;
    }
}

static void say(const char* format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    emit("OK_WLSHELL name=", client.name, format, arguments);
    va_end(arguments);
}

static void token(char* out, size_t capacity, const char* text)
{
    size_t index = 0;
    for (; text[index] && index + 1 < capacity; ++index)
    {
        out[index] = text[index] > ' ' ? text[index] : '_';
    }
    out[index] = '\0';
}

/* Drawing: one buffer per frame, destroyed when the compositor releases it. */

static void buffer_release(void* data, struct wl_buffer* buffer)
{
    (void)data;
    wl_buffer_destroy(buffer);
}
static const struct wl_buffer_listener buffer_listener = {.release = buffer_release};

static void frame_done(void* data, struct wl_callback* callback, uint32_t time)
{
    (void)time;
    struct window* window = data;
    wl_callback_destroy(callback);
    if (window->surface)
    {
        say("presented key=%s", window->key);
    }
}
static const struct wl_callback_listener frame_listener = {.done = frame_done};

static void draw(struct window* window)
{
    const size_t size = (size_t)window->width * (size_t)window->height * 4;
    int fd = memfd_create("wlshell", MFD_CLOEXEC);
    uint32_t* pixels = MAP_FAILED;
    if (fd >= 0 && ftruncate(fd, (off_t)size) == 0)
    {
        pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    }
    if (pixels == MAP_FAILED)
    {
        say("fail=buffer errno=%d", errno);
        client.done = 1;
        return;
    }
    for (size_t index = 0; index < size / 4; ++index)
    {
        pixels[index] = window->colour;
    }
    munmap(pixels, size);
    struct wl_shm_pool* pool = wl_shm_create_pool(client.shm, fd, (int32_t)size);
    struct wl_buffer* buffer =
        wl_shm_pool_create_buffer(pool, 0, window->width, window->height, window->width * 4, WL_SHM_FORMAT_XRGB8888);
    wl_buffer_add_listener(buffer, &buffer_listener, NULL);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_surface_attach(window->surface, buffer, 0, 0);
    wl_surface_damage_buffer(window->surface, 0, 0, window->width, window->height);
    wl_callback_add_listener(wl_surface_frame(window->surface), &frame_listener, window);
    wl_surface_commit(window->surface);
    if (!window->mapped)
    {
        say("mapped key=%s", window->key);
    }
    window->mapped = 1;
}

/* Layer surfaces */

static void layer_configure(
    void* data,
    struct ok_layer_surface_v1* layer,
    uint32_t serial,
    uint32_t width,
    uint32_t height
)
{
    struct window* window = data;
    window->width = (int)width;
    window->height = (int)height;
    say("configured key=%s width=%u height=%u state=0x0", window->key, width, height);
    ok_layer_surface_v1_ack_configure(layer, serial);
    if (window->wanted)
    {
        draw(window);
    }
}

static void layer_dismissed(void* data, struct ok_layer_surface_v1* layer)
{
    (void)layer;
    say("dismissed key=%s", ((struct window*)data)->key);
}

static void layer_closed(void* data, struct ok_layer_surface_v1* layer)
{
    (void)layer;
    say("close key=%s", ((struct window*)data)->key);
}

static const struct ok_layer_surface_v1_listener layer_listener =
    {.configure = layer_configure, .dismissed = layer_dismissed, .closed = layer_closed};

/* Toplevels */

static void window_destroy(struct window* window)
{
    if (client.key_focus == window)
    {
        client.key_focus = NULL;
    }
    if (client.pointer_focus == window)
    {
        client.pointer_focus = NULL;
    }
    if (window->layer)
    {
        ok_layer_surface_v1_destroy(window->layer);
    }
    if (window->decoration)
    {
        zxdg_toplevel_decoration_v1_destroy(window->decoration);
    }
    if (window->toplevel)
    {
        xdg_toplevel_destroy(window->toplevel);
    }
    if (window->xdg)
    {
        xdg_surface_destroy(window->xdg);
    }
    if (window->surface)
    {
        wl_surface_destroy(window->surface);
    }
    memset(window, 0, sizeof(*window));
}

static void toplevel_configure(
    void* data,
    struct xdg_toplevel* toplevel,
    int32_t width,
    int32_t height,
    struct wl_array* states
)
{
    (void)toplevel;
    struct window* window = data;
    if (width > 0 && height > 0)
    {
        window->width = width;
        window->height = height;
    }
    window->states = 0;
    uint32_t* state;
    wl_array_for_each(state, states) window->states |= *state < 32 ? 1u << *state : 0;
}

static void toplevel_close(void* data, struct xdg_toplevel* toplevel)
{
    (void)toplevel;
    struct window* window = data;
    say("close key=%s", window->key);
    if (!window->stubborn)
    {
        window_destroy(window);
    }
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close
};

static void xdg_configure(void* data, struct xdg_surface* xdg, uint32_t serial)
{
    struct window* window = data;
    say("configured key=%s width=%d height=%d state=0x%x", window->key, window->width, window->height, window->states);
    xdg_surface_ack_configure(xdg, serial);
    if (window->wanted)
    {
        draw(window);
    }
}
static const struct xdg_surface_listener xdg_listener = {.configure = xdg_configure};

static void wm_ping(void* data, struct xdg_wm_base* wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}
static const struct xdg_wm_base_listener wm_listener = {.ping = wm_ping};

/* The task list */

static void list_toplevel(
    void* data,
    struct ok_toplevel_list_v1* list,
    uint32_t id,
    uint32_t pid,
    uint32_t state,
    const char* app_id,
    const char* title
)
{
    (void)data, (void)list, (void)pid;
    char app_token[64], title_token[64];
    token(app_token, sizeof(app_token), app_id);
    token(title_token, sizeof(title_token), title);
    say("toplevel id=%u state=%u app_id=%s title=%s", id, state, app_token, title_token);
}

static void list_removed(void* data, struct ok_toplevel_list_v1* list, uint32_t id)
{
    (void)data, (void)list;
    say("removed id=%u", id);
}

static void list_done(void* data, struct ok_toplevel_list_v1* list)
{
    (void)data, (void)list;
    say("done");
}

static const struct ok_toplevel_list_v1_listener list_listener =
    {.toplevel = list_toplevel, .removed = list_removed, .done = list_done};

/* Input */

static struct window* window_of(struct wl_surface* surface)
{
    for (int index = 0; index < SURFACES; ++index)
    {
        if (surface && client.windows[index].surface == surface)
        {
            return &client.windows[index];
        }
    }
    return NULL;
}

static const char* key_of(const struct window* window)
{
    return window ? window->key : "-";
}

static void keyboard_keymap(void* data, struct wl_keyboard* keyboard, uint32_t format, int32_t fd, uint32_t size)
{
    (void)data, (void)keyboard, (void)format, (void)size;
    close(fd);
}

static void keyboard_enter(
    void* data,
    struct wl_keyboard* keyboard,
    uint32_t serial,
    struct wl_surface* surface,
    struct wl_array* keys
)
{
    (void)data, (void)keyboard, (void)serial, (void)keys;
    client.key_focus = window_of(surface);
    say("focus key=%s", key_of(client.key_focus));
}

static void keyboard_leave(void* data, struct wl_keyboard* keyboard, uint32_t serial, struct wl_surface* surface)
{
    (void)data, (void)keyboard, (void)serial;
    client.key_focus = NULL;
    say("unfocused key=%s", key_of(window_of(surface)));
}

static void keyboard_key(
    void* data,
    struct wl_keyboard* keyboard,
    uint32_t serial,
    uint32_t time,
    uint32_t code,
    uint32_t state
)
{
    (void)data, (void)keyboard, (void)serial, (void)time;
    say("key key=%s code=%u state=%u", key_of(client.key_focus), code, state);
}

static void keyboard_modifiers(
    void* data,
    struct wl_keyboard* keyboard,
    uint32_t serial,
    uint32_t depressed,
    uint32_t latched,
    uint32_t locked,
    uint32_t group
)
{
    (void)data, (void)keyboard, (void)serial, (void)depressed, (void)latched, (void)locked, (void)group;
}

static void keyboard_repeat(void* data, struct wl_keyboard* keyboard, int32_t rate, int32_t delay)
{
    (void)data, (void)keyboard, (void)rate, (void)delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat
};

static void pointer_enter(
    void* data,
    struct wl_pointer* pointer,
    uint32_t serial,
    struct wl_surface* surface,
    wl_fixed_t x,
    wl_fixed_t y
)
{
    (void)data, (void)pointer, (void)serial, (void)x, (void)y;
    client.pointer_focus = window_of(surface);
}

static void pointer_leave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface)
{
    (void)data, (void)pointer, (void)serial, (void)surface;
    client.pointer_focus = NULL;
}

static void pointer_motion(void* data, struct wl_pointer* pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)data, (void)pointer, (void)time, (void)x, (void)y;
}

static void pointer_button(
    void* data,
    struct wl_pointer* pointer,
    uint32_t serial,
    uint32_t time,
    uint32_t button,
    uint32_t state
)
{
    (void)data, (void)pointer, (void)serial, (void)time;
    say("button key=%s code=%u state=%u", key_of(client.pointer_focus), button, state);
}

static void pointer_axis(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    (void)data, (void)pointer, (void)time, (void)axis, (void)value;
}

static void pointer_frame(void* data, struct wl_pointer* pointer)
{
    (void)data, (void)pointer;
}

static void pointer_axis_source(void* data, struct wl_pointer* pointer, uint32_t source)
{
    (void)data, (void)pointer, (void)source;
}

static void pointer_axis_stop(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis)
{
    (void)data, (void)pointer, (void)time, (void)axis;
}

static void pointer_axis_discrete(void* data, struct wl_pointer* pointer, uint32_t axis, int32_t steps)
{
    (void)data, (void)pointer, (void)axis, (void)steps;
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete
};

static void registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface,
    uint32_t version
)
{
    (void)data, (void)version;
    if (!strcmp(interface, wl_compositor_interface.name))
    {
        client.compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    }
    else if (!strcmp(interface, wl_shm_interface.name))
    {
        client.shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    }
    else if (!strcmp(interface, wl_seat_interface.name))
    {
        client.seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
    }
    else if (!strcmp(interface, xdg_wm_base_interface.name))
    {
        client.wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
    }
    else if (!strcmp(interface, zxdg_decoration_manager_v1_interface.name))
    {
        client.decorations = wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1);
    }
    else if (!strcmp(interface, ok_shell_v1_interface.name))
    {
        client.shell = wl_registry_bind(registry, name, &ok_shell_v1_interface, 1);
    }
}

static void registry_remove(void* data, struct wl_registry* registry, uint32_t name)
{
    (void)data, (void)registry, (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove
};

/* Commands */

static struct window* find(const char* key)
{
    for (int index = 0; index < SURFACES; ++index)
    {
        if (client.windows[index].surface && !strcmp(client.windows[index].key, key))
        {
            return &client.windows[index];
        }
    }
    return NULL;
}

static struct window* create(const char* key, int width, int height, uint32_t colour)
{
    for (int index = 0; index < SURFACES; ++index)
    {
        struct window* window = &client.windows[index];
        if (window->surface)
        {
            continue;
        }
        window->client = &client;
        snprintf(window->key, sizeof(window->key), "%s", key);
        window->surface = wl_compositor_create_surface(client.compositor);
        window->width = width;
        window->height = height;
        window->colour = colour & 0xffffffu;
        window->wanted = 1;
        return window;
    }
    return NULL;
}

static int client_command(char* line)
{
    char key[16];
    unsigned a = 0, b = 0, c = 0, d = 0, e = 0, f = 0, colour = 0;
    struct window* window;
    if (sscanf(line, "layer %15s %u %u %u %u %u %u %x", key, &a, &b, &c, &d, &e, &f, &colour) == 8)
    {
        if (!(window = create(key, (int)c, (int)d, colour)))
        {
            return -1;
        }
        window->layer = ok_shell_v1_get_layer_surface(client.shell, window->surface, a);
        ok_layer_surface_v1_add_listener(window->layer, &layer_listener, window);
        ok_layer_surface_v1_set_anchor(window->layer, b);
        ok_layer_surface_v1_set_size(window->layer, c, d);
        ok_layer_surface_v1_set_exclusive_zone(window->layer, e);
        ok_layer_surface_v1_set_keyboard(window->layer, f);
        wl_surface_commit(window->surface);
        return 0;
    }
    if (sscanf(line, "window %15s %u %u %x", key, &a, &b, &colour) == 4)
    {
        if (!(window = create(key, (int)a, (int)b, colour)))
        {
            return -1;
        }
        window->xdg = xdg_wm_base_get_xdg_surface(client.wm_base, window->surface);
        xdg_surface_add_listener(window->xdg, &xdg_listener, window);
        window->toplevel = xdg_surface_get_toplevel(window->xdg);
        xdg_toplevel_add_listener(window->toplevel, &toplevel_listener, window);
        xdg_toplevel_set_title(window->toplevel, key);
        xdg_toplevel_set_app_id(window->toplevel, client.name);
        window->decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(client.decorations, window->toplevel);
        zxdg_toplevel_decoration_v1_set_mode(window->decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
        wl_surface_commit(window->surface);
        return 0;
    }
    if (sscanf(line, "activate %u", &a) == 1 && client.list)
    {
        ok_toplevel_list_v1_activate(client.list, a);
        return 0;
    }
    if (sscanf(line, "hide %u", &a) == 1 && client.list)
    {
        ok_toplevel_list_v1_minimize(client.list, a);
        return 0;
    }
    if (sscanf(line, "close %u", &a) == 1 && client.list)
    {
        ok_toplevel_list_v1_close(client.list, a);
        return 0;
    }
    if (!strcmp(line, "list"))
    {
        client.list = ok_shell_v1_get_toplevel_list(client.shell);
        ok_toplevel_list_v1_add_listener(client.list, &list_listener, NULL);
        return 0;
    }
    if (!strcmp(line, "exit"))
    {
        client.done = 1;
        return 0;
    }
    char verb[16];
    if (sscanf(line, "%15s %15s", verb, key) != 2 || !(window = find(key)))
    {
        return -1;
    }
    if (!strcmp(verb, "unmap"))
    {
        window->mapped = window->wanted = 0;
        wl_surface_attach(window->surface, NULL, 0, 0);
        wl_surface_commit(window->surface);
    }
    else if (!strcmp(verb, "map"))
    {
        window->wanted = 1;
        if (window->layer)
        {
            draw(window); /* the size acknowledged before is still valid */
        }
        else
        {
            wl_surface_commit(window->surface); /* xdg-shell starts over */
        }
    }
    else if (!strcmp(verb, "destroy"))
    {
        window_destroy(window);
    }
    else if (!strcmp(verb, "stubborn"))
    {
        window->stubborn = 1;
    }
    else if (!strcmp(verb, "maximize") && window->toplevel)
    {
        xdg_toplevel_set_maximized(window->toplevel);
    }
    else if (!strcmp(verb, "unmaximize") && window->toplevel)
    {
        xdg_toplevel_unset_maximized(window->toplevel);
    }
    else if (!strcmp(verb, "minimize") && window->toplevel)
    {
        xdg_toplevel_set_minimized(window->toplevel);
    }
    else
    {
        return -1;
    }
    return 0;
}

/* Reads what stdin has and hands each complete line to `command`; -1 at EOF. */
static int read_lines(int (*command)(char* line), void (*bad)(const char* line))
{
    static char input[512];
    static size_t used;
    ssize_t count = read(0, input + used, sizeof(input) - 1 - used);
    if (count <= 0)
    {
        return -1;
    }
    used += (size_t)count;
    char* end;
    while ((end = memchr(input, '\n', used)))
    {
        *end = '\0';
        if (end > input && end[-1] == '\r')
        {
            end[-1] = '\0';
        }
        if (input[0] && command(input) != 0)
        {
            bad(input);
        }
        used -= (size_t)(end + 1 - input);
        memmove(input, end + 1, used);
    }
    return used == sizeof(input) - 1 ? -1 : 0;
}

static void client_bad(const char* line)
{
    say("fail=command errno=0 line=\"%s\"", line);
}

static int gone(void)
{
    const struct wl_interface* interface = NULL;
    uint32_t id = 0;
    if (wl_display_get_error(client.display) == EPROTO)
    {
        uint32_t code = wl_display_get_protocol_error(client.display, &interface, &id);
        say("error interface=%s code=%u", interface ? interface->name : "-", code);
    }
    else
    {
        say("disconnected");
    }
    return 3;
}

static int run_client(const char* name)
{
    client.name = name;
    client.display = wl_display_connect(NULL);
    if (!client.display)
    {
        say("disconnected connect errno=%d", errno);
        return 3;
    }
    struct wl_registry* registry = wl_display_get_registry(client.display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    if (wl_display_roundtrip(client.display) < 0)
    {
        return gone();
    }
    if (!client.compositor || !client.shm || !client.seat || !client.wm_base || !client.decorations || !client.shell)
    {
        say("fail=globals errno=0");
        return 1;
    }
    xdg_wm_base_add_listener(client.wm_base, &wm_listener, NULL);
    client.keyboard = wl_seat_get_keyboard(client.seat);
    wl_keyboard_add_listener(client.keyboard, &keyboard_listener, NULL);
    client.pointer = wl_seat_get_pointer(client.seat);
    wl_pointer_add_listener(client.pointer, &pointer_listener, NULL);
    if (wl_display_roundtrip(client.display) < 0)
    {
        return gone();
    }
    say("ready");
    while (!client.done)
    {
        while (wl_display_prepare_read(client.display) != 0)
        {
            if (wl_display_dispatch_pending(client.display) < 0)
            {
                return gone();
            }
        }
        if (wl_display_flush(client.display) < 0 && errno != EAGAIN)
        {
            wl_display_read_events(client.display); /* the error that ended it */
            wl_display_dispatch_pending(client.display);
            return gone();
        }
        struct pollfd files[2] = {{wl_display_get_fd(client.display), POLLIN, 0}, {0, POLLIN, 0}};
        if (poll(files, 2, -1) < 0 && errno != EINTR)
        {
            wl_display_cancel_read(client.display);
            return 1;
        }
        if (files[0].revents)
        {
            if (wl_display_read_events(client.display) < 0)
            {
                return gone();
            }
        }
        else
        {
            wl_display_cancel_read(client.display);
        }
        if (wl_display_dispatch_pending(client.display) < 0)
        {
            return gone();
        }
        if (files[1].revents && read_lines(client_command, client_bad) != 0)
        {
            break;
        }
    }
    say("exit");
    wl_display_disconnect(client.display);
    return 0;
}

/* The driver */

#define DISPLAY_UID 71
#define CHILDREN 12

static struct
{
    int control, ready;
    char reply[1024];
    size_t used;

    struct
    {
        pid_t pid;
        int input;
        char name[16];
    } children[CHILDREN];

    int done;
} driver = {.control = -1, .ready = -1};

static void note(const char* format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    emit("OK_DRIVER", "", format, arguments);
    va_end(arguments);
}

static int step(const char* what)
{
    note("fail=%s errno=%d", what, errno);
    return 0;
}

/* Forks NAME as uid:uid with a pipe as its stdin. The child gets the pipe,
 * the console and, for the compositor, the readiness descriptor. */
static int spawn(const char* name, uid_t uid, char** arguments, char** environment, int ready)
{
    int slot = 0, pipe_fds[2];
    while (slot < CHILDREN && driver.children[slot].pid)
    {
        ++slot;
    }
    if (slot == CHILDREN || pipe2(pipe_fds, O_CLOEXEC) != 0)
    {
        return step("spawn");
    }
    pid_t pid = fork();
    if (pid == 0)
    {
        dup2(pipe_fds[0], 0);
        if (ready >= 0)
        {
            fcntl(ready, F_SETFD, 0);
        }
        /* The kernel has no supplementary groups, and so no setgroups. */
        if ((setgroups(0, NULL) != 0 && errno != ENOSYS) || setresgid(uid, uid, uid) != 0
            || setresuid(uid, uid, uid) != 0)
        {
            _exit(126);
        }
        execve(arguments[0], arguments, environment);
        _exit(127);
    }
    close(pipe_fds[0]);
    if (pid < 0)
    {
        close(pipe_fds[1]);
        return step("fork");
    }
    driver.children[slot].pid = pid;
    driver.children[slot].input = pipe_fds[1];
    snprintf(driver.children[slot].name, sizeof(driver.children[slot].name), "%s", name);
    note("started name=%s pid=%d", name, (int)pid);
    return 0;
}

/* /run/wayland, as the desktop contract wants it. Where the kernel keeps the
 * seat's nodes root's, the distribution's policy gives them to `display`; the
 * gate does it here (refused, and not needed, where they are open to all). */
static int make_directory(void)
{
    char node[40];
    int given = chown("/dev/seat0", DISPLAY_UID, DISPLAY_UID) == 0;
    for (int index = 0; index < 16; ++index)
    {
        snprintf(node, sizeof(node), "/dev/display%d", index);
        given += chown(node, DISPLAY_UID, DISPLAY_UID) == 0;
        snprintf(node, sizeof(node), "/dev/input/event%d", index);
        given += chown(node, DISPLAY_UID, DISPLAY_UID) == 0;
    }
    note("seat_nodes_given=%d", given);
    if (mkdir("/run/wayland", 0711) != 0 && errno != EEXIST)
    {
        return -1;
    }
    return chown("/run/wayland", DISPLAY_UID, DISPLAY_UID) != 0 || chmod("/run/wayland", 0711) != 0 ? -1 : 0;
}

static int run_directory_service(void)
{
    const char* ready = getenv("OK_SERVICE_READY_FD");
    /* As root it makes the directory; as another user it only keeps the place of
     * the service whose program the gate moved aside. */
    if (!ready || (geteuid() == 0 && make_directory() != 0) || write(atoi(ready), "R", 1) != 1)
    {
        return 1;
    }
    close(atoi(ready));
    for (;;)
    {
        poll(NULL, 0, -1); /* until PID1's SIGTERM; the kernel has no pause(), which would spin here */
    }
}

static int start_compositor(char* line)
{
    char *arguments[16], ready_text[40];
    int count = 0, ready[2];
    for (char* word = strtok(line, " "); word && count < 15; word = strtok(NULL, " "))
    {
        arguments[count++] = word;
    }
    arguments[count] = NULL;
    if (!count)
    {
        return -1;
    }
    if (make_directory() != 0)
    {
        return step("directory");
    }
    if (pipe2(ready, O_CLOEXEC) != 0)
    {
        return step("pipe");
    }
    snprintf(ready_text, sizeof(ready_text), "OK_SERVICE_READY_FD=%d", ready[1]);
    char* environment[] = {"PATH=/bin", "HOME=/", ready_text, NULL};
    spawn("compositor", DISPLAY_UID, arguments, environment, ready[1]);
    close(ready[1]);
    driver.ready = ready[0];
    return 0;
}

static int start_client(const char* name, unsigned uid, const char* display)
{
    char display_text[128];
    char* arguments[] = {"/bin/wlshell", (char*)name, NULL};
    snprintf(display_text, sizeof(display_text), "WAYLAND_DISPLAY=%s", display);
    char* environment[] = {"PATH=/bin", "HOME=/", "XDG_RUNTIME_DIR=/run", display_text, NULL};
    return spawn(name, uid, arguments, environment, -1);
}

static int driver_command(char* line)
{
    char name[16], display[100], text[200];
    unsigned uid;
    int at = 0;
    if (!strncmp(line, "start ", 6))
    {
        return start_compositor(line + 6);
    }
    if (!strcmp(line, "connect"))
    {
        struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = "/run/wayland/control"};
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0 || connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0)
        {
            return step("connect");
        }
        if (driver.control >= 0)
        {
            close(driver.control);
        }
        driver.control = fd;
        driver.used = 0;
        note("connected");
        return 0;
    }
    if (!strcmp(line, "drop"))
    {
        close(driver.control);
        driver.control = -1;
        note("dropped");
        return 0;
    }
    if (!strncmp(line, "ctl ", 4))
    {
        int length = snprintf(text, sizeof(text), "OKCOMP1 %s\n", line + 4);
        return send(driver.control, text, (size_t)length, MSG_NOSIGNAL) == length ? 0 : step("send");
    }
    if (sscanf(line, "client %15s %u %99s", name, &uid, display) == 3)
    {
        return start_client(name, uid, display);
    }
    if (sscanf(line, "to %15s %n", name, &at) == 1 && at)
    {
        size_t length = strlen(line + at);
        line[at + (int)length] = '\n';
        for (int index = 0; index < CHILDREN; ++index)
        {
            if (driver.children[index].pid && !strcmp(driver.children[index].name, name))
            {
                return write(driver.children[index].input, line + at, length + 1) == (ssize_t)length + 1 ? 0
                                                                                                         : step("to");
            }
        }
        errno = ESRCH;
        return step("to");
    }
    if (!strncmp(line, "run ", 4))
    {
        char* arguments[8] = {NULL};
        char* environment[] = {"PATH=/bin", "HOME=/", NULL};
        int count = 0;
        for (char* word = strtok(line + 4, " "); word && count < 7; word = strtok(NULL, " "))
        {
            arguments[count++] = word;
        }
        return count ? spawn("run", 0, arguments, environment, -1) : -1;
    }
    if (sscanf(line, "signal %u", &uid) == 1)
    {
        for (int index = 0; index < CHILDREN; ++index)
        {
            if (driver.children[index].pid && !strcmp(driver.children[index].name, "compositor"))
            {
                kill(driver.children[index].pid, (int)uid);
            }
        }
        return 0;
    }
    if (!strcmp(line, "quit"))
    {
        driver.done = 1;
        return 0;
    }
    return -1;
}

static void driver_bad(const char* line)
{
    note("fail=command errno=0 line=\"%s\"", line);
}

static void driver_control(void)
{
    ssize_t count = recv(driver.control, driver.reply + driver.used, sizeof(driver.reply) - driver.used, 0);
    if (count <= 0)
    {
        close(driver.control);
        driver.control = -1;
        note("eof");
        return;
    }
    driver.used += (size_t)count;
    char* end;
    while ((end = memchr(driver.reply, '\n', driver.used)))
    {
        *end = '\0';
        note("reply=%s", driver.reply);
        driver.used -= (size_t)(end + 1 - driver.reply);
        memmove(driver.reply, end + 1, driver.used);
    }
}

static int run_driver(void)
{
    signal(SIGPIPE, SIG_IGN);
    /* Commands come over a console: their echo would cut records in two. */
    struct termios saved, quiet;
    const int console = tcgetattr(0, &saved) == 0;
    if (console)
    {
        quiet = saved;
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(0, TCSANOW, &quiet);
    }
    note("up");
    while (!driver.done)
    {
        struct pollfd files[3] = {{0, POLLIN, 0}, {driver.control, POLLIN, 0}, {driver.ready, POLLIN, 0}};
        if (poll(files, 3, 100) < 0 && errno != EINTR)
        {
            return 1;
        }
        if (files[0].revents && read_lines(driver_command, driver_bad) != 0)
        {
            break;
        }
        if (driver.control >= 0 && files[1].fd == driver.control && files[1].revents)
        {
            driver_control();
        }
        if (driver.ready >= 0 && files[2].fd == driver.ready && files[2].revents)
        {
            char byte = 0;
            ssize_t count = read(driver.ready, &byte, 1);
            note("ready=%d", count == 1 && byte == 'R');
            close(driver.ready);
            driver.ready = -1;
        }
        int status;
        pid_t pid;
        while ((pid = waitpid(-1, &status, WNOHANG)) > 0)
        {
            for (int index = 0; index < CHILDREN; ++index)
            {
                if (driver.children[index].pid != pid)
                {
                    continue;
                }
                note(
                    "exited name=%s status=%d",
                    driver.children[index].name,
                    WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status)
                );
                close(driver.children[index].input);
                memset(&driver.children[index], 0, sizeof(driver.children[index]));
            }
        }
    }
    if (console)
    {
        tcsetattr(0, TCSANOW, &saved);
    }
    note("down");
    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 1 && getenv("OK_SERVICE_READY_FD"))
    {
        return run_directory_service();
    }
    if (argc != 2)
    {
        fprintf(stderr, "usage: wlshell NAME | wlshell --driver\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    return !strcmp(argv[1], "--driver") ? run_driver() : run_client(argv[1]);
}
