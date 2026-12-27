/*
 * A raw client for the hosted tests of text input and the input method
 * (scope=model), driven by commands on standard input so that
 * tests/compositor/run_host_tests.py can also do what a toolkit and an engine
 * never do (a second engine, stale serials, a foreign virtual keyboard).
 *
 *   text_client NAME WIDTH HEIGHT    an application: a toplevel, one text input
 *   text_client NAME engine          an input-method engine
 *   text_client --end PID            SIGTERM for PID (the guest's shell has no kill)
 *
 * Application commands:
 *   enable PURPOSE HINT X Y W H CURSOR ANCHOR TEXT   enable, set all state, commit
 *   update X Y W H CURSOR ANCHOR TEXT                the same without enable
 *   disable | drop (destroy the text input) | rogue (create a virtual keyboard)
 * Engine commands:
 *   edit BEFORE AFTER BEGIN END COMMIT PREEDIT   one commit with the current serial ("-": empty)
 *   stale                    a commit_string with the serial of the first activation's predecessor
 *   ack                      an empty commit with the current serial
 *   grab | ungrab | popup W H | unpopup | popup-again (a second one for the surface, which then goes)
 *   keymap | key CODE STATE | mods MASK          the virtual keyboard
 * Both: quit | die
 *
 * Reports: OK_TEXT NAME ready | focus=0|1 | key=CODE state=S | mods=MASK |
 *   ti-enter | ti-leave | preedit=TEXT begin=B end=E | commit=TEXT | delete=B,A | done=SERIAL |
 *   activate | deactivate | surrounding=TEXT cursor=C anchor=A | content=HINT,PURPOSE | imdone=COUNT |
 *   unavailable | grab-keymap=SIZE | grab-key=CODE state=S | grab-mods=MASK | rect=X,Y,W,H |
 *   button=CODE state=S x=X y=Y | error=INTERFACE:CODE | exit
 */
#define _GNU_SOURCE
#include "input-method-unstable-v2-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

static struct
{
    const char* name;
    int width, height, engine, configured;
    struct wl_display* display;
    struct wl_compositor* compositor;
    struct wl_shm* shm;
    struct wl_seat* seat;
    struct xdg_wm_base* wm_base;
    struct zwp_text_input_manager_v3* text_manager;
    struct zwp_text_input_v3* text;
    struct zwp_input_method_manager_v2* method_manager;
    struct zwp_input_method_v2* method;
    struct zwp_input_method_keyboard_grab_v2* grab;
    struct zwp_virtual_keyboard_manager_v1* keyboard_manager;
    struct zwp_virtual_keyboard_v1* keyboard;
    struct zwp_input_popup_surface_v2* popup;
    struct wl_surface* popup_surface;
    uint32_t done;
    int x, y;
} app;

static void report(const char* format, ...)
{
    char line[1024];
    int used = snprintf(line, sizeof(line), "OK_TEXT %s ", app.name);
    va_list arguments;
    va_start(arguments, format);
    used += vsnprintf(line + used, sizeof(line) - (size_t)used - 1, format, arguments);
    va_end(arguments);
    line[used++] = '\n';
    if (write(1, line, (size_t)used) != used)
    {
        _exit(3);
    }
}

/* zwp_text_input_v3 */

static void text_enter(void* d, struct zwp_text_input_v3* t, struct wl_surface* s)
{
    (void)d, (void)t, (void)s;
    report("ti-enter");
}

static void text_leave(void* d, struct zwp_text_input_v3* t, struct wl_surface* s)
{
    (void)d, (void)t, (void)s;
    report("ti-leave");
}

static void text_preedit(void* d, struct zwp_text_input_v3* t, const char* text, int32_t begin, int32_t end)
{
    (void)d, (void)t;
    report("preedit=%s begin=%d end=%d", text ? text : "", begin, end);
}

static void text_commit(void* d, struct zwp_text_input_v3* t, const char* text)
{
    (void)d, (void)t;
    report("commit=%s", text ? text : "");
}

static void text_delete(void* d, struct zwp_text_input_v3* t, uint32_t before, uint32_t after)
{
    (void)d, (void)t;
    report("delete=%u,%u", before, after);
}

static void text_done(void* d, struct zwp_text_input_v3* t, uint32_t serial)
{
    (void)d, (void)t;
    report("done=%u", serial);
}
static const struct zwp_text_input_v3_listener text_listener = {
    .enter = text_enter,
    .leave = text_leave,
    .preedit_string = text_preedit,
    .commit_string = text_commit,
    .delete_surrounding_text = text_delete,
    .done = text_done
};

/* zwp_input_method_v2 */

static void method_activate(void* d, struct zwp_input_method_v2* m)
{
    (void)d, (void)m;
    report("activate");
}

static void method_deactivate(void* d, struct zwp_input_method_v2* m)
{
    (void)d, (void)m;
    report("deactivate");
}

static void method_surrounding(
    void* d,
    struct zwp_input_method_v2* m,
    const char* text,
    uint32_t cursor,
    uint32_t anchor
)
{
    (void)d, (void)m;
    report("surrounding=%s cursor=%u anchor=%u", text, cursor, anchor);
}

static void method_cause(void* d, struct zwp_input_method_v2* m, uint32_t cause)
{
    (void)d, (void)m, (void)cause;
}

static void method_content(void* d, struct zwp_input_method_v2* m, uint32_t hint, uint32_t purpose)
{
    (void)d, (void)m;
    report("content=%u,%u", hint, purpose);
}

static void method_done(void* d, struct zwp_input_method_v2* m)
{
    (void)d, (void)m;
    report("imdone=%u", ++app.done);
}

static void method_unavailable(void* d, struct zwp_input_method_v2* m)
{
    (void)d, (void)m;
    report("unavailable");
}
static const struct zwp_input_method_v2_listener method_listener = {
    .activate = method_activate,
    .deactivate = method_deactivate,
    .surrounding_text = method_surrounding,
    .text_change_cause = method_cause,
    .content_type = method_content,
    .done = method_done,
    .unavailable = method_unavailable
};

static void grab_keymap(
    void* d,
    struct zwp_input_method_keyboard_grab_v2* g,
    uint32_t format,
    int32_t fd,
    uint32_t size
)
{
    (void)d, (void)g;
    char* text = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    report("grab-keymap=%s", format == 1 && text != MAP_FAILED && !strncmp(text, "xkb_keymap", 10) ? "ok" : "bad");
    if (text != MAP_FAILED)
    {
        munmap(text, size);
    }
    close(fd);
}

static void grab_key(
    void* d,
    struct zwp_input_method_keyboard_grab_v2* g,
    uint32_t s,
    uint32_t t,
    uint32_t key,
    uint32_t state
)
{
    (void)d, (void)g, (void)s, (void)t;
    report("grab-key=%u state=%u", key, state);
}

static void grab_mods(
    void* d,
    struct zwp_input_method_keyboard_grab_v2* g,
    uint32_t s,
    uint32_t depressed,
    uint32_t b,
    uint32_t c,
    uint32_t e
)
{
    (void)d, (void)g, (void)s, (void)b, (void)c, (void)e;
    report("grab-mods=%u", depressed);
}

static void grab_repeat(void* d, struct zwp_input_method_keyboard_grab_v2* g, int32_t r, int32_t e)
{
    (void)d, (void)g, (void)r, (void)e;
}
static const struct zwp_input_method_keyboard_grab_v2_listener grab_listener =
    {.keymap = grab_keymap, .key = grab_key, .modifiers = grab_mods, .repeat_info = grab_repeat};

static void popup_rect(void* d, struct zwp_input_popup_surface_v2* p, int32_t x, int32_t y, int32_t w, int32_t h)
{
    (void)d, (void)p;
    report("rect=%d,%d,%d,%d", x, y, w, h);
}
static const struct zwp_input_popup_surface_v2_listener popup_listener = {.text_input_rectangle = popup_rect};

/* the window */

static void fill(struct wl_surface* surface, int width, int height, uint32_t colour)
{
    int size = width * height * 4, fd = memfd_create("text", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, size))
    {
        _exit(3);
    }
    uint32_t* pixels = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED)
    {
        _exit(3);
    }
    for (int index = 0; index < width * height; ++index)
    {
        pixels[index] = colour;
    }
    munmap(pixels, (size_t)size);
    struct wl_shm_pool* pool = wl_shm_create_pool(app.shm, fd, size);
    struct wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, width, height);
    wl_surface_commit(surface);
    close(fd);
}

static void wm_ping(void* data, struct xdg_wm_base* base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(base, serial);
}
static const struct xdg_wm_base_listener wm_listener = {.ping = wm_ping};

static void surface_configure(void* data, struct xdg_surface* surface, uint32_t serial)
{
    (void)data;
    xdg_surface_ack_configure(surface, serial);
    app.configured = 1;
}
static const struct xdg_surface_listener surface_listener = {.configure = surface_configure};

static void top_configure(void* d, struct xdg_toplevel* t, int32_t w, int32_t h, struct wl_array* s)
{
    (void)d, (void)t, (void)w, (void)h, (void)s;
}

static void top_close(void* d, struct xdg_toplevel* t)
{
    (void)d, (void)t;
}
static const struct xdg_toplevel_listener toplevel_listener = {.configure = top_configure, .close = top_close};

static void map_window(void)
{
    struct wl_surface* surface = wl_compositor_create_surface(app.compositor);
    struct xdg_surface* xdg = xdg_wm_base_get_xdg_surface(app.wm_base, surface);
    xdg_surface_add_listener(xdg, &surface_listener, NULL);
    struct xdg_toplevel* toplevel = xdg_surface_get_toplevel(xdg);
    xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
    xdg_toplevel_set_title(toplevel, app.name);
    wl_surface_commit(surface);
    while (!app.configured && wl_display_dispatch(app.display) >= 0)
        ;
    fill(surface, app.width, app.height, 0x00ffffff);
}

/* the seat */

static void key_keymap(void* d, struct wl_keyboard* k, uint32_t f, int32_t fd, uint32_t s)
{
    (void)d, (void)k, (void)f, (void)s;
    close(fd);
}

static void key_enter(void* d, struct wl_keyboard* k, uint32_t s, struct wl_surface* u, struct wl_array* a)
{
    (void)d, (void)k, (void)s, (void)u, (void)a;
    report("focus=1");
}

static void key_leave(void* d, struct wl_keyboard* k, uint32_t s, struct wl_surface* u)
{
    (void)d, (void)k, (void)s, (void)u;
    report("focus=0");
}

static void key_key(void* d, struct wl_keyboard* k, uint32_t s, uint32_t t, uint32_t key, uint32_t state)
{
    (void)d, (void)k, (void)s, (void)t;
    report("key=%u state=%u", key, state);
}

static void key_mods(void* d, struct wl_keyboard* k, uint32_t s, uint32_t depressed, uint32_t b, uint32_t c, uint32_t g)
{
    (void)d, (void)k, (void)s, (void)b, (void)c, (void)g;
    report("mods=%u", depressed);
}

static void key_repeat(void* d, struct wl_keyboard* k, int32_t r, int32_t e)
{
    (void)d, (void)k, (void)r, (void)e;
}
static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = key_keymap,
    .enter = key_enter,
    .leave = key_leave,
    .key = key_key,
    .modifiers = key_mods,
    .repeat_info = key_repeat
};

static void pointer_place(wl_fixed_t x, wl_fixed_t y)
{
    app.x = wl_fixed_to_int(x), app.y = wl_fixed_to_int(y);
}

static void pointer_enter(void* d, struct wl_pointer* p, uint32_t s, struct wl_surface* u, wl_fixed_t x, wl_fixed_t y)
{
    (void)d, (void)p, (void)s, (void)u;
    pointer_place(x, y);
}

static void pointer_leave(void* d, struct wl_pointer* p, uint32_t s, struct wl_surface* u)
{
    (void)d, (void)p, (void)s, (void)u;
}

static void pointer_motion(void* d, struct wl_pointer* p, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
    (void)d, (void)p, (void)t;
    pointer_place(x, y);
}

static void pointer_button(void* d, struct wl_pointer* p, uint32_t s, uint32_t t, uint32_t button, uint32_t state)
{
    (void)d, (void)p, (void)s, (void)t;
    report("button=%u state=%u x=%d y=%d", button, state, app.x, app.y);
}

static void pointer_axis(void* d, struct wl_pointer* p, uint32_t t, uint32_t a, wl_fixed_t v)
{
    (void)d, (void)p, (void)t, (void)a, (void)v;
}
static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis
};

static void registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t id,
    const char* interface,
    uint32_t version
)
{
    (void)data, (void)version;
#define BIND(field, type, number)                                                                                      \
    if (!strcmp(interface, #type))                                                                                     \
    app.field = wl_registry_bind(registry, id, &type##_interface, number)
    BIND(compositor, wl_compositor, 4);
    BIND(shm, wl_shm, 1);
    BIND(seat, wl_seat, 1);
    BIND(wm_base, xdg_wm_base, 1);
    BIND(text_manager, zwp_text_input_manager_v3, 1);
    BIND(method_manager, zwp_input_method_manager_v2, 1);
    BIND(keyboard_manager, zwp_virtual_keyboard_manager_v1, 1);
}

static void registry_remove(void* d, struct wl_registry* r, uint32_t id)
{
    (void)d, (void)r, (void)id;
}
static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove
};

static const char* plain(const char* text)
{
    return !strcmp(text, "-") ? "" : text;
}

static int command(const char* line)
{
    int n[8];
    char first[512] = "", second[512] = "";
    if (sscanf(
            line,
            "enable %d %d %d %d %d %d %d %d %511s",
            &n[0],
            &n[1],
            &n[2],
            &n[3],
            &n[4],
            &n[5],
            &n[6],
            &n[7],
            first
        )
        == 9)
    {
        zwp_text_input_v3_enable(app.text);
        zwp_text_input_v3_set_content_type(app.text, (uint32_t)n[1], (uint32_t)n[0]);
        zwp_text_input_v3_set_cursor_rectangle(app.text, n[2], n[3], n[4], n[5]);
        zwp_text_input_v3_set_surrounding_text(app.text, plain(first), n[6], n[7]);
        zwp_text_input_v3_commit(app.text);
    }
    else if (sscanf(line, "update %d %d %d %d %d %d %511s", &n[0], &n[1], &n[2], &n[3], &n[4], &n[5], first) == 7)
    {
        zwp_text_input_v3_set_cursor_rectangle(app.text, n[0], n[1], n[2], n[3]);
        zwp_text_input_v3_set_surrounding_text(app.text, plain(first), n[4], n[5]);
        zwp_text_input_v3_commit(app.text);
    }
    else if (!strcmp(line, "disable"))
    {
        zwp_text_input_v3_disable(app.text);
        zwp_text_input_v3_commit(app.text);
    }
    else if (!strcmp(line, "drop"))
    {
        zwp_text_input_v3_destroy(app.text);
    }
    else if (!strcmp(line, "rogue") || !strcmp(line, "keyboard"))
    {
        app.keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(app.keyboard_manager, app.seat);
    }
    else if (sscanf(line, "edit %d %d %d %d %511s %511s", &n[0], &n[1], &n[2], &n[3], first, second) == 6)
    {
        zwp_input_method_v2_delete_surrounding_text(app.method, (uint32_t)n[0], (uint32_t)n[1]);
        zwp_input_method_v2_commit_string(app.method, plain(first));
        zwp_input_method_v2_set_preedit_string(app.method, plain(second), n[2], n[3]);
        zwp_input_method_v2_commit(app.method, app.done);
    }
    else if (sscanf(line, "stale %d", &n[0]) == 1)
    {
        zwp_input_method_v2_commit_string(app.method, "stale");
        zwp_input_method_v2_commit(app.method, app.done - (uint32_t)n[0]);
    }
    else if (!strcmp(line, "ack"))
    {
        zwp_input_method_v2_commit(app.method, app.done);
    }
    else if (!strcmp(line, "grab"))
    {
        app.grab = zwp_input_method_v2_grab_keyboard(app.method);
        zwp_input_method_keyboard_grab_v2_add_listener(app.grab, &grab_listener, NULL);
    }
    else if (!strcmp(line, "ungrab"))
    {
        zwp_input_method_keyboard_grab_v2_release(app.grab);
    }
    else if (sscanf(line, "popup %d %d", &n[0], &n[1]) == 2)
    {
        if (!app.popup)
        {
            app.popup_surface = wl_compositor_create_surface(app.compositor);
            app.popup = zwp_input_method_v2_get_input_popup_surface(app.method, app.popup_surface);
            zwp_input_popup_surface_v2_add_listener(app.popup, &popup_listener, NULL);
        }
        fill(app.popup_surface, n[0], n[1], 0x00ff0000);
    }
    else if (!strcmp(line, "popup-again"))
    {
        zwp_input_method_v2_get_input_popup_surface(app.method, app.popup_surface);
        wl_surface_destroy(app.popup_surface);
        app.popup_surface = NULL;
    }
    else if (!strcmp(line, "unpopup"))
    {
        wl_surface_attach(app.popup_surface, NULL, 0, 0);
        wl_surface_commit(app.popup_surface);
    }
    else if (!strcmp(line, "keymap"))
    {
        int fd = memfd_create("keymap", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, 1)) /* a write does not grow a memfd on ObfuscationKernel */
        {
            _exit(3);
        }
        zwp_virtual_keyboard_v1_keymap(app.keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, 1);
        close(fd);
    }
    else if (sscanf(line, "key %d %d", &n[0], &n[1]) == 2)
    {
        zwp_virtual_keyboard_v1_key(app.keyboard, 0, (uint32_t)n[0], (uint32_t)n[1]);
    }
    else if (sscanf(line, "mods %d", &n[0]) == 1)
    {
        zwp_virtual_keyboard_v1_modifiers(app.keyboard, (uint32_t)n[0], 0, 0, 0);
    }
    else if (!strcmp(line, "die"))
    {
        _exit(0);
    }
    else if (!strcmp(line, "quit"))
    {
        return 1;
    }
    else
    {
        report("bad-command=%s", line);
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 3 && !strcmp(argv[1], "--end"))
    {
        return kill((pid_t)atoi(argv[2]), SIGTERM) != 0;
    }
    app.engine = argc == 3 && !strcmp(argv[2], "engine");
    if (argc != 4 && !app.engine)
    {
        return 2;
    }
    app.name = argv[1];
    signal(SIGPIPE, SIG_IGN);
    app.display = wl_display_connect(NULL);
    if (!app.display)
    {
        return 1;
    }
    wl_registry_add_listener(wl_display_get_registry(app.display), &registry_listener, NULL);
    wl_display_roundtrip(app.display);
    if (!app.compositor || !app.shm || !app.seat || !app.wm_base || !app.text_manager || !app.method_manager
        || !app.keyboard_manager)
    {
        return 1;
    }
    wl_pointer_add_listener(wl_seat_get_pointer(app.seat), &pointer_listener, NULL);
    if (app.engine)
    {
        app.method = zwp_input_method_manager_v2_get_input_method(app.method_manager, app.seat);
        zwp_input_method_v2_add_listener(app.method, &method_listener, NULL);
    }
    else
    {
        app.width = atoi(argv[2]);
        app.height = atoi(argv[3]);
        xdg_wm_base_add_listener(app.wm_base, &wm_listener, NULL);
        wl_keyboard_add_listener(wl_seat_get_keyboard(app.seat), &keyboard_listener, NULL);
        app.text = zwp_text_input_manager_v3_get_text_input(app.text_manager, app.seat);
        zwp_text_input_v3_add_listener(app.text, &text_listener, NULL);
        map_window();
    }
    wl_display_roundtrip(app.display);
    report("ready");
    static char input[4096];
    size_t used = 0;
    for (;;)
    {
        while (wl_display_prepare_read(app.display) != 0)
        {
            wl_display_dispatch_pending(app.display);
        }
        wl_display_flush(app.display);
        struct pollfd fds[2] = {{.fd = wl_display_get_fd(app.display), .events = POLLIN}, {.fd = 0, .events = POLLIN}};
        poll(fds, 2, -1);
        int failed = 0;
        if (fds[0].revents)
        {
            failed = wl_display_read_events(app.display) < 0;
        }
        else
        {
            wl_display_cancel_read(app.display);
        }
        if (failed || wl_display_dispatch_pending(app.display) < 0)
        {
            const struct wl_interface* interface = NULL;
            uint32_t code = wl_display_get_error(app.display) == EPROTO
                                ? wl_display_get_protocol_error(app.display, &interface, NULL)
                                : 0;
            report("error=%s:%u", interface ? interface->name : "connection", code);
            return 0;
        }
        if (fds[1].revents)
        {
            ssize_t got = read(0, input + used, sizeof(input) - 1 - used);
            if (got <= 0)
            {
                return 0;
            }
            used += (size_t)got;
            input[used] = 0;
            char *start = input, *end;
            while ((end = strchr(start, '\n')))
            {
                *end = 0;
                if (command(start))
                {
                    wl_display_roundtrip(app.display);
                    wl_display_disconnect(app.display);
                    report("exit");
                    return 0;
                }
                start = end + 1;
            }
            used = strlen(start);
            memmove(input, start, used + 1);
        }
    }
}
