/*
 * A raw wl_data_device client for the hosted compositor tests (scope=model):
 * one toplevel and the clipboard, driven by commands on standard input, so
 * tests/compositor/run_host_tests.py can also do what a toolkit never does
 * (forged and stale serials, reused sources, a source that stalls or dies).
 *
 *   clip_client NAME WIDTH HEIGHT
 *
 * Commands, one per line:
 *   copy TEXT          a new source with TEXT, set with the latest input serial
 *   copy-serial N TEXT the same with serial N ("enter": the first enter's)
 *   clear              set_selection(NULL)
 *   forget             destroy the source
 *   reuse              set the current source a second time
 *   paste [TYPE]       receive the current offer (default the UTF-8 type), 2 s deadline
 *   paste-kept         receive the offer kept from before the last selection event
 *   block-paste        request a paste into an already full pipe
 *   check-blocked      count the pastes whose writers are still open
 *   check-closed       check that all blocked pastes have ended
 *   finish | actions   wl_data_offer.finish / set_actions on a selection offer
 *   drag               start_drag with a new source
 *   stall | die-on-send  keep the descriptor open without writing / exit when asked for data
 *   partial            write one byte and keep the descriptor open
 *   hang               stop serving the connection until killed
 *   quit | die         orderly end / _exit without a word
 *
 * Reports: OK_CLIP NAME ready | focus=0|1 | selection=TYPES|none | copied=TEXT
 *   | send=TYPE | cancelled | paste=TEXT|empty|timeout|no-offer | error=INTERFACE:CODE
 */
#define _GNU_SOURCE
#include "xdg-shell-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#define UTF8 "text/plain;charset=utf-8"

struct source
{
    struct wl_data_source* proxy;
    char text[256];
};

static struct
{
    const char* name;
    int width, height;
    struct wl_display* display;
    struct wl_compositor* compositor;
    struct wl_shm* shm;
    struct wl_seat* seat;
    struct xdg_wm_base* wm_base;
    struct wl_data_device_manager* manager;
    struct wl_data_device* device;
    struct wl_surface* surface;
    struct wl_data_offer *introduced, *offer, *kept;
    char types[256], introduced_types[256];
    struct source* source;
    uint32_t serial, enter_serial;
    int configured, stall, die_on_send, partial;
    struct pollfd blocked[8];
    unsigned blocked_count;
} app;

static void report(const char* format, ...)
{
    char line[1024];
    int used = snprintf(line, sizeof(line), "OK_CLIP %s ", app.name);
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

/* source */

static void source_target(void* data, struct wl_data_source* proxy, const char* type)
{
    (void)data, (void)proxy, (void)type;
}

static void source_send(void* data, struct wl_data_source* proxy, const char* type, int fd)
{
    (void)proxy;
    struct source* source = data;
    if (app.die_on_send)
    {
        _exit(0);
    }
    report("send=%s", type);
    if (app.partial)
    {
        if (write(fd, source->text, 1) != 1)
        {
            _exit(3);
        }
        report("partial");
        return;
    }
    if (app.stall)
    {
        return; /* the descriptor stays open */
    }
    size_t length = strlen(source->text);
    if (write(fd, source->text, length) != (ssize_t)length)
    {
        report("write-failed=%d", errno);
    }
    close(fd);
}

static void source_cancelled(void* data, struct wl_data_source* proxy)
{
    (void)proxy;
    struct source* source = data;
    report("cancelled=%s", source->text);
    wl_data_source_destroy(source->proxy);
    if (app.source == source)
    {
        app.source = NULL;
    }
    free(source);
}

static void source_none(void* data, struct wl_data_source* proxy)
{
    (void)data, (void)proxy;
}

static void source_action(void* data, struct wl_data_source* proxy, uint32_t action)
{
    (void)data, (void)proxy, (void)action;
}

static const struct wl_data_source_listener source_listener = {
    .target = source_target,
    .send = source_send,
    .cancelled = source_cancelled,
    .dnd_drop_performed = source_none,
    .dnd_finished = source_none,
    .action = source_action
};

static struct source* new_source(const char* text)
{
    struct source* source = calloc(1, sizeof(*source));
    snprintf(source->text, sizeof(source->text), "%s", text);
    source->proxy = wl_data_device_manager_create_data_source(app.manager);
    wl_data_source_add_listener(source->proxy, &source_listener, source);
    wl_data_source_offer(source->proxy, UTF8);
    wl_data_source_offer(source->proxy, "text/plain");
    return source;
}

/* offers */

static void offer_offer(void* data, struct wl_data_offer* offer, const char* type)
{
    (void)data, (void)offer;
    size_t used = strlen(app.introduced_types);
    snprintf(app.introduced_types + used, sizeof(app.introduced_types) - used, "%s%s", used ? "," : "", type);
}

static void offer_actions(void* data, struct wl_data_offer* offer, uint32_t actions)
{
    (void)data, (void)offer, (void)actions;
}

static const struct wl_data_offer_listener offer_listener =
    {.offer = offer_offer, .source_actions = offer_actions, .action = offer_actions};

static void device_offer(void* data, struct wl_data_device* device, struct wl_data_offer* offer)
{
    (void)data, (void)device;
    app.introduced = offer;
    app.introduced_types[0] = 0;
    wl_data_offer_add_listener(offer, &offer_listener, NULL);
}

static void device_selection(void* data, struct wl_data_device* device, struct wl_data_offer* offer)
{
    (void)data, (void)device;
    if (app.kept)
    {
        wl_data_offer_destroy(app.kept);
    }
    app.kept = app.offer; /* a well-behaved client destroys it here */
    app.offer = offer;
    snprintf(app.types, sizeof(app.types), "%s", offer ? app.introduced_types : "none");
    if (offer && offer != app.introduced)
    {
        report("selection=unknown-offer");
    }
    report("selection=%s", app.types);
}

static void device_enter(
    void* d,
    struct wl_data_device* v,
    uint32_t s,
    struct wl_surface* u,
    wl_fixed_t x,
    wl_fixed_t y,
    struct wl_data_offer* o
)
{
    (void)d, (void)v, (void)s, (void)u, (void)x, (void)y, (void)o;
}

static void device_leave(void* d, struct wl_data_device* v)
{
    (void)d, (void)v;
}

static void device_motion(void* d, struct wl_data_device* v, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
    (void)d, (void)v, (void)t, (void)x, (void)y;
}

static const struct wl_data_device_listener device_listener = {
    .data_offer = device_offer,
    .enter = device_enter,
    .leave = device_leave,
    .motion = device_motion,
    .drop = device_leave,
    .selection = device_selection
};

static void block_paste(void)
{
    int fds[2];
    if (!app.offer || app.blocked_count == sizeof(app.blocked) / sizeof(app.blocked[0])
        || pipe2(fds, O_CLOEXEC | O_NONBLOCK))
    {
        _exit(3);
    }
    char fill[4096] = {0};
    while (write(fds[1], fill, sizeof(fill)) > 0)
    {
    }
    if (errno != EAGAIN)
    {
        _exit(3);
    }
    wl_data_offer_receive(app.offer, UTF8, fds[1]);
    close(fds[1]);
    app.blocked[app.blocked_count++].fd = fds[0];
}

static void paste(struct wl_data_offer* offer, const char* type)
{
    if (!offer)
    {
        report("paste=no-offer");
        return;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC))
    {
        _exit(3);
    }
    wl_data_offer_receive(offer, type, fds[1]);
    close(fds[1]);
    wl_display_flush(app.display);
    char text[256];
    size_t used = 0;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;)
    {
        clock_gettime(CLOCK_MONOTONIC, &now);
        int left = 2000 - (int)((now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000);
        struct pollfd wait = {.fd = fds[0], .events = POLLIN};
        if (left <= 0 || poll(&wait, 1, left) == 0)
        {
            report("paste=timeout");
            break;
        }
        ssize_t got = read(fds[0], text + used, sizeof(text) - 1 - used);
        if (got <= 0)
        {
            text[used] = 0;
            report("paste=%s", used ? text : "empty");
            break;
        }
        used += (size_t)got;
    }
    close(fds[0]);
}

/* the window */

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
    app.surface = wl_compositor_create_surface(app.compositor);
    struct xdg_surface* xdg = xdg_wm_base_get_xdg_surface(app.wm_base, app.surface);
    xdg_surface_add_listener(xdg, &surface_listener, NULL);
    struct xdg_toplevel* toplevel = xdg_surface_get_toplevel(xdg);
    xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
    xdg_toplevel_set_title(toplevel, app.name);
    xdg_toplevel_set_app_id(toplevel, app.name);
    wl_surface_commit(app.surface);
    while (!app.configured && wl_display_dispatch(app.display) >= 0)
        ;
    int size = app.width * app.height * 4, fd = memfd_create("clip", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, size))
    {
        _exit(3);
    }
    struct wl_shm_pool* pool = wl_shm_create_pool(app.shm, fd, size);
    struct wl_buffer* buffer =
        wl_shm_pool_create_buffer(pool, 0, app.width, app.height, app.width * 4, WL_SHM_FORMAT_XRGB8888);
    wl_surface_attach(app.surface, buffer, 0, 0);
    wl_surface_damage_buffer(app.surface, 0, 0, app.width, app.height);
    wl_surface_commit(app.surface);
    close(fd);
}

/* the seat: serials and focus */

static void key_keymap(void* d, struct wl_keyboard* k, uint32_t f, int32_t fd, uint32_t s)
{
    (void)d, (void)k, (void)f, (void)s;
    close(fd);
}

static void key_enter(void* d, struct wl_keyboard* k, uint32_t serial, struct wl_surface* u, struct wl_array* a)
{
    (void)d, (void)k, (void)u, (void)a;
    app.serial = serial;
    if (!app.enter_serial)
    {
        app.enter_serial = serial;
    }
    report("focus=1");
}

static void key_leave(void* d, struct wl_keyboard* k, uint32_t serial, struct wl_surface* u)
{
    (void)d, (void)k, (void)serial, (void)u;
    report("focus=0");
}

static void key_key(void* d, struct wl_keyboard* k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state)
{
    (void)d, (void)k, (void)t;
    app.serial = serial;
    report("key=%u state=%u", key, state);
}

static void key_mods(void* d, struct wl_keyboard* k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g)
{
    (void)d, (void)k, (void)s, (void)a, (void)b, (void)c, (void)g;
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

static void registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t id,
    const char* interface,
    uint32_t version
)
{
    (void)data;
    if (!strcmp(interface, "wl_compositor"))
    {
        app.compositor = wl_registry_bind(registry, id, &wl_compositor_interface, 4);
    }
    else if (!strcmp(interface, "wl_shm"))
    {
        app.shm = wl_registry_bind(registry, id, &wl_shm_interface, 1);
    }
    else if (!strcmp(interface, "wl_seat"))
    {
        app.seat = wl_registry_bind(registry, id, &wl_seat_interface, 5);
    }
    else if (!strcmp(interface, "xdg_wm_base"))
    {
        app.wm_base = wl_registry_bind(registry, id, &xdg_wm_base_interface, 1);
    }
    else if (!strcmp(interface, "wl_data_device_manager"))
    {
        report("manager=%u", version);
        app.manager = wl_registry_bind(registry, id, &wl_data_device_manager_interface, version);
    }
}

static void registry_remove(void* d, struct wl_registry* r, uint32_t id)
{
    (void)d, (void)r, (void)id;
}
static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove
};

static int command(char* line)
{
    char* rest = strchr(line, ' ');
    if (rest)
    {
        *rest++ = 0;
    }
    const char* text = rest ? rest : "";
    if (!strcmp(line, "copy") || !strcmp(line, "copy-serial"))
    {
        uint32_t serial = app.serial;
        if (line[4])
        {
            char* after = strchr(rest, ' ');
            *after++ = 0;
            serial = !strcmp(rest, "enter") ? app.enter_serial : (uint32_t)strtoul(rest, NULL, 0);
            text = after;
        }
        struct source* source = new_source(text);
        wl_data_device_set_selection(app.device, source->proxy, serial);
        app.source = source;
        report("copied=%s", text);
    }
    else if (!strcmp(line, "clear"))
    {
        wl_data_device_set_selection(app.device, NULL, app.serial);
    }
    else if (!strcmp(line, "forget") && app.source)
    {
        wl_data_source_destroy(app.source->proxy);
        free(app.source);
        app.source = NULL;
    }
    else if (!strcmp(line, "reuse") && app.source)
    {
        wl_data_device_set_selection(app.device, app.source->proxy, app.serial);
    }
    else if (!strcmp(line, "paste"))
    {
        paste(app.offer, *text ? text : UTF8);
    }
    else if (!strcmp(line, "paste-kept"))
    {
        paste(app.kept, UTF8);
    }
    else if (!strcmp(line, "block-paste"))
    {
        block_paste();
    }
    else if (!strcmp(line, "check-blocked"))
    {
        report("blocked=%d", (int)app.blocked_count - poll(app.blocked, app.blocked_count, 0));
    }
    else if (!strcmp(line, "check-closed"))
    {
        if (poll(app.blocked, app.blocked_count, 0) != (int)app.blocked_count)
        {
            _exit(3);
        }
        while (app.blocked_count)
        {
            close(app.blocked[--app.blocked_count].fd);
        }
        report("closed");
    }
    else if (!strcmp(line, "finish") && app.offer)
    {
        wl_data_offer_finish(app.offer);
    }
    else if (!strcmp(line, "actions") && app.offer)
    {
        wl_data_offer_set_actions(app.offer, 1, 1);
    }
    else if (!strcmp(line, "drag"))
    {
        struct source* source = new_source("drag");
        wl_data_source_set_actions(source->proxy, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        wl_data_device_start_drag(app.device, source->proxy, app.surface, NULL, app.serial);
    }
    else if (!strcmp(line, "stall"))
    {
        app.stall = 1;
    }
    else if (!strcmp(line, "partial"))
    {
        app.partial = 1;
    }
    else if (!strcmp(line, "die-on-send"))
    {
        app.die_on_send = 1;
    }
    else if (!strcmp(line, "hang"))
    {
        for (;;)
        {
            pause();
        }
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
    if (argc != 4)
    {
        return 2;
    }
    app.name = argv[1];
    app.width = atoi(argv[2]);
    app.height = atoi(argv[3]);
    signal(SIGPIPE, SIG_IGN);
    app.display = wl_display_connect(NULL);
    if (!app.display)
    {
        return 1;
    }
    struct wl_registry* registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(app.display);
    if (!app.manager || !app.compositor || !app.shm || !app.seat || !app.wm_base)
    {
        return 1;
    }
    xdg_wm_base_add_listener(app.wm_base, &wm_listener, NULL);
    wl_keyboard_add_listener(wl_seat_get_keyboard(app.seat), &keyboard_listener, NULL);
    app.device = wl_data_device_manager_get_data_device(app.manager, app.seat);
    wl_data_device_add_listener(app.device, &device_listener, NULL);
    map_window();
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
