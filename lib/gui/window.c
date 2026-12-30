/*
 * okgui window: one xdg_toplevel on wl_shm with two buffers, wl_seat
 * keyboard and pointer, frame callbacks, and a poll loop that also watches
 * application descriptors (a PTY master, a file). A frame is drawn only
 * when a redraw was requested and the previous frame's callback completed,
 * so the client draws at most one frame per compositor vblank. The clipboard's
 * transfers (clipboard.c) run in the same loop.
 */
#define _GNU_SOURCE
#include "clipboard.h"
#include "gui.h"
#include "notify.h"
#include "ok-shell-v1-client-protocol.h"
#include "seat_options.h"
#include "textinput.h"
#include "wayland.h"
#include "xdg-shell-client-protocol.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#define MAX_WATCHED 8
#define BTN_LEFT 0x110u
/* A press this soon after the last and this near it counts further. */
#define CLICK_MS 400
#define CLICK_DISTANCE 4

struct gui_window
{
    struct wl_display* display;
    struct wl_registry* registry;
    struct ok_display_v1* output;
    gui_display modes;
    struct wl_compositor* compositor;
    struct wl_shm* shm;
    struct xdg_wm_base* wm_base;
    struct wl_seat* seat;
    struct wl_keyboard* keyboard;
    struct wl_pointer* pointer;
    uint32_t seat_version;
    struct wl_surface* surface;
    struct wl_callback* frame_callback; /* the frame callback not yet done */
    struct xdg_surface* xdg_surface;
    struct xdg_toplevel* toplevel;
    struct gui_shm pool;
    int width, height, proposed_width, proposed_height;
    int configured, frame_due, quit, status;
    gui_damage damage;
    gui_buffer_age age[2];
    int timer_ms;
    struct timespec timer_due;
    unsigned frames;
    uint32_t pending_digest;
    uint32_t mods;
    gui_repeat repeat;
    struct gui_pace pace;
    int pointer_x, pointer_y;
    int left_down;
    int clicks, click_x, click_y;
    uint32_t click_time, click_button;
    struct gui_clip* clip;
    struct gui_paste paste;
    struct gui_text_input* text;
    struct pollfd watched[MAX_WATCHED];
    int watched_count;
    gui_window_handlers handlers;
    void* user;
};

static void resolve_paste(gui_window* window)
{
    gui_clip_wait(window->clip, window->display);
}

static int before_input(gui_window* window)
{
    gui_paste_before_input(window, &window->paste, resolve_paste);
    return !window->quit;
}

/* frames */

static void frame_done(void* data, struct wl_callback* callback, uint32_t time)
{
    (void)time;
    gui_window* window = data;
    wl_callback_destroy(callback);
    window->frame_callback = NULL;
    window->frame_due = 0;
    ++window->frames;
    if (window->handlers.presented)
    {
        window->handlers.presented(window->user, window->frames, window->pending_digest);
    }
}

static const struct wl_callback_listener frame_listener = {.done = frame_done};

static void draw_frame(gui_window* window)
{
    struct gui_shm_buffer* buffer = gui_shm_idle(&window->pool);
    if (!buffer)
    {
        return; /* a release will arrive; the redraw stays pending */
    }
    gui_canvas canvas;
    gui_canvas_init(&canvas, buffer->pixels, window->width, window->height, window->width);
    gui_damage changed = window->damage;
    window->damage.count = 0;
    if (window->handlers.draw)
    {
        gui_paint(
            &canvas,
            window->age,
            (int)(buffer - window->pool.buffers),
            &changed,
            window->handlers.draw,
            window->user
        );
    }
    window->pending_digest = gui_frame_digest(&canvas, 0);
    buffer->busy = 1;
    wl_surface_attach(window->surface, buffer->buffer, 0, 0);
    for (int i = 0; i < changed.count; ++i)
    {
        gui_rect rect = changed.rects[i];
        wl_surface_damage_buffer(window->surface, rect.x, rect.y, rect.width, rect.height);
    }
    window->frame_callback = wl_surface_frame(window->surface);
    wl_callback_add_listener(window->frame_callback, &frame_listener, window);
    window->frame_due = 1;
    wl_surface_commit(window->surface);
    if (window->handlers.widgets)
    {
        window->handlers.widgets->menu_pending = 0;
    }
}

/* xdg-shell */

static void wm_base_ping(void* data, struct xdg_wm_base* wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {.ping = wm_base_ping};

static void xdg_surface_configure(void* data, struct xdg_surface* xdg_surface, uint32_t serial)
{
    gui_window* window = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    if (window->proposed_width && window->proposed_height)
    {
        int w = window->proposed_width, h = window->proposed_height;
        if (w != window->width || h != window->height)
        {
            gui_shm_destroy(&window->pool);
            if (window->configured && gui_shm_create(&window->pool, window->shm, w, h, 2, WL_SHM_FORMAT_XRGB8888))
            {
                gui_window_quit(window, 1);
                return;
            }
            window->width = w;
            window->height = h;
            memset(window->age, 0, sizeof(window->age));
            window->damage.count = 0;
        }
        window->proposed_width = window->proposed_height = 0;
    }
    window->configured = 1;
    gui_window_redraw(window);
}

static const struct xdg_surface_listener xdg_surface_listener = {.configure = xdg_surface_configure};

static void toplevel_configure(
    void* data,
    struct xdg_toplevel* toplevel,
    int32_t width,
    int32_t height,
    struct wl_array* states
)
{
    (void)toplevel, (void)states;
    gui_window* window = data;
    if (window->handlers.resizable && width > 0 && height > 0 && width <= 4096 && height <= 4096)
    {
        window->proposed_width = width;
        window->proposed_height = height;
    }
}

static void toplevel_close(void* data, struct xdg_toplevel* toplevel)
{
    (void)toplevel;
    gui_window* window = data;
    if (!before_input(window))
    {
        return;
    }
    if (window->handlers.close)
    {
        window->handlers.close(window->user);
    }
    else
    {
        gui_window_quit(window, 0);
    }
}

static void toplevel_configure_bounds(void* data, struct xdg_toplevel* toplevel, int32_t width, int32_t height)
{
    (void)data, (void)toplevel, (void)width, (void)height;
}

static void toplevel_wm_capabilities(void* data, struct xdg_toplevel* toplevel, struct wl_array* capabilities)
{
    (void)data, (void)toplevel, (void)capabilities;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
    .configure_bounds = toplevel_configure_bounds,
    .wm_capabilities = toplevel_wm_capabilities,
};

/* keyboard */

static void keyboard_keymap(void* data, struct wl_keyboard* keyboard, uint32_t format, int32_t fd, uint32_t size)
{
    /* keymap.c: the built-in US layout; an XKB keymap is not interpreted. */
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
    (void)keyboard, (void)surface, (void)keys;
    gui_window* window = data;
    if (!before_input(window))
    {
        return;
    }
    gui_seat_refresh(&window->repeat);
    gui_clip_serial(window->clip, serial);
    if (window->handlers.focus)
    {
        window->handlers.focus(window->user, 1);
    }
}

static void cancel_pointer(gui_window* window)
{
    if (window->left_down)
    {
        window->left_down = 0;
        window->clicks = 0;
        if (window->handlers.pointer_cancel)
        {
            window->handlers.pointer_cancel(window->user);
        }
    }
}

static void keyboard_leave(void* data, struct wl_keyboard* keyboard, uint32_t serial, struct wl_surface* surface)
{
    (void)keyboard, (void)serial, (void)surface;
    gui_window* window = data;
    if (!before_input(window))
    {
        return;
    }
    window->mods = 0;
    cancel_pointer(window);
    gui_repeat_stop(&window->repeat);
    if (window->handlers.focus)
    {
        window->handlers.focus(window->user, 0);
    }
}

static void keyboard_key(
    void* data,
    struct wl_keyboard* keyboard,
    uint32_t serial,
    uint32_t time,
    uint32_t key,
    uint32_t state
)
{
    (void)keyboard, (void)time;
    gui_window* window = data;
    if (!before_input(window))
    {
        return;
    }
    gui_clip_serial(window->clip, serial);
    gui_key translated;
    gui_key_translate(
        gui_seat_code(&window->repeat, key),
        window->mods,
        state == WL_KEYBOARD_KEY_STATE_PRESSED,
        &translated
    );
    gui_repeat_input(&window->repeat, window->handlers.widgets, &translated, gui_now_ms());
    if (!gui_notify_key(&translated) && window->handlers.key)
    {
        window->handlers.key(window->user, &translated);
        gui_repeat_sync(&window->repeat, window->handlers.widgets);
    }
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
    (void)keyboard, (void)serial, (void)group;
    /* XKB's default masks: shift 1, lock 2, control 4, mod1 (alt) 8. */
    ((gui_window*)data)->mods =
        (depressed | latched | locked) & (GUI_MOD_SHIFT | GUI_MOD_CAPS | GUI_MOD_CTRL | GUI_MOD_ALT);
}

static void keyboard_repeat_info(void* data, struct wl_keyboard* keyboard, int32_t rate, int32_t delay)
{
    (void)keyboard;
    gui_repeat_configure(&((gui_window*)data)->repeat, rate, delay);
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat_info,
};

/* pointer */

static void pointer_enter(
    void* data,
    struct wl_pointer* pointer,
    uint32_t serial,
    struct wl_surface* surface,
    wl_fixed_t x,
    wl_fixed_t y
)
{
    (void)pointer, (void)serial, (void)surface;
    gui_window* window = data;
    window->pointer_x = wl_fixed_to_int(x);
    window->pointer_y = wl_fixed_to_int(y);
}

static void pointer_leave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface)
{
    (void)pointer, (void)serial, (void)surface;
    if (before_input(data))
    {
        cancel_pointer(data);
    }
}

static int near(int a, int b)
{
    return a - b <= CLICK_DISTANCE && b - a <= CLICK_DISTANCE;
}

/* 1, then 2 and 3 for presses that follow at once in the same place. */
static int count_click(gui_window* window, uint32_t button, uint32_t time)
{
    int again = window->clicks && button == window->click_button && time - window->click_time <= CLICK_MS
                && near(window->pointer_x, window->click_x) && near(window->pointer_y, window->click_y);
    window->clicks = again && window->clicks < 3 ? window->clicks + 1 : 1;
    window->click_button = button;
    window->click_time = time;
    window->click_x = window->pointer_x;
    window->click_y = window->pointer_y;
    return window->clicks;
}

static void pointer_motion(void* data, struct wl_pointer* pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)pointer, (void)time;
    gui_window* window = data;
    if (!before_input(window))
    {
        return;
    }
    window->pointer_x = wl_fixed_to_int(x);
    window->pointer_y = wl_fixed_to_int(y);
    if (window->handlers.pointer_motion)
    {
        if (window->handlers.pointer_mods)
        {
            *window->handlers.pointer_mods = window->mods;
        }
        window->handlers.pointer_motion(window->user, window->pointer_x, window->pointer_y);
    }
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
    (void)pointer;
    gui_window* window = data;
    if (!before_input(window))
    {
        return;
    }
    gui_clip_serial(window->clip, serial);
    int pressed = state == WL_POINTER_BUTTON_STATE_PRESSED ? count_click(window, button, time) : 0;
    /* The title bar moves the window: the compositor takes the pointer until
     * the release, so the application sees nothing of it. */
    if (button == BTN_LEFT && pressed && window->toplevel
        && gui_chrome_hit(window->width, window->pointer_x, window->pointer_y) == GUI_CHROME_TITLE)
    {
        xdg_toplevel_move(window->toplevel, window->seat, serial);
        return;
    }
    if (button == BTN_LEFT)
    {
        if (!pressed && !window->left_down)
        {
            return;
        }
        window->left_down = pressed != 0;
    }
    if (window->handlers.pointer_button)
    {
        if (window->handlers.pointer_mods)
        {
            *window->handlers.pointer_mods = window->mods;
        }
        window->handlers.pointer_button(window->user, window->pointer_x, window->pointer_y, button, pressed);
        gui_repeat_sync(&window->repeat, window->handlers.widgets);
    }
}

static void pointer_axis(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    (void)pointer, (void)time;
    gui_window* window = data;
    if (!before_input(window))
    {
        return;
    }
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL && value && window->handlers.wheel)
    {
        if (window->handlers.pointer_mods)
        {
            *window->handlers.pointer_mods = window->mods;
        }
        window->handlers.wheel(
            window->user,
            window->pointer_x,
            window->pointer_y,
            gui_seat_scroll(&window->repeat, value > 0 ? 1 : -1)
        );
    }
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

static void pointer_axis_discrete(void* data, struct wl_pointer* pointer, uint32_t axis, int32_t discrete)
{
    (void)data, (void)pointer, (void)axis, (void)discrete;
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
    .axis_discrete = pointer_axis_discrete,
};

/* seat and registry */

static void seat_capabilities(void* data, struct wl_seat* seat, uint32_t capabilities)
{
    gui_window* window = data;
    if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !window->keyboard)
    {
        window->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(window->keyboard, &keyboard_listener, window);
    }
    if ((capabilities & WL_SEAT_CAPABILITY_POINTER) && !window->pointer)
    {
        window->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(window->pointer, &pointer_listener, window);
    }
}

static void seat_name(void* data, struct wl_seat* seat, const char* name)
{
    (void)data, (void)seat, (void)name;
}

static const struct wl_seat_listener seat_listener = {.capabilities = seat_capabilities, .name = seat_name};

static uint32_t at_most(uint32_t offered, uint32_t wanted)
{
    return offered < wanted ? offered : wanted;
}

static void try_size(void* context, unsigned index)
{
    ok_display_v1_try_mode(context, index);
}

static void finish_size(void* context, int keep)
{
    if (keep)
    {
        ok_display_v1_keep(context);
    }
    else
    {
        ok_display_v1_revert(context);
    }
}

static void mode_added(void* data, struct ok_display_v1* output, uint32_t width, uint32_t height)
{
    (void)output;
    gui_display* modes = &((gui_window*)data)->modes;
    if (modes->count < sizeof(modes->modes) / sizeof(modes->modes[0]))
    {
        modes->modes[modes->count].width = width;
        modes->modes[modes->count++].height = height;
    }
}

static void mode_state(
    void* data,
    struct ok_display_v1* output,
    uint32_t active,
    int32_t hint,
    uint32_t status,
    uint32_t seconds
)
{
    gui_window* window = data;
    gui_display* modes = &window->modes;

    static const enum gui_display_status states[] = {
        [OK_DISPLAY_V1_STATUS_IDLE] = GUI_DISPLAY_IDLE,
        [OK_DISPLAY_V1_STATUS_TRIAL] = GUI_DISPLAY_TRIAL,
        [OK_DISPLAY_V1_STATUS_BUSY] = GUI_DISPLAY_BUSY,
        [OK_DISPLAY_V1_STATUS_FAILED] = GUI_DISPLAY_FAILED,
        [OK_DISPLAY_V1_STATUS_SAVED] = GUI_DISPLAY_SAVED,
        [OK_DISPLAY_V1_STATUS_REVERTED] = GUI_DISPLAY_REVERTED,
        [OK_DISPLAY_V1_STATUS_UNSAVED] = GUI_DISPLAY_UNSAVED,
    };

    if (active >= modes->count || status >= sizeof(states) / sizeof(states[0]))
    {
        return;
    }
    modes->active = active;
    modes->suggested = hint;
    modes->status = states[status];
    modes->seconds = seconds;
    modes->context = output;
    modes->try_mode = try_size;
    modes->finish = finish_size;
    window->handlers.display(window->user, modes);
}

static const struct ok_display_v1_listener display_listener = {.mode = mode_added, .state = mode_state};

static void registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface,
    uint32_t version
)
{
    gui_window* window = data;
    if (!strcmp(interface, wl_compositor_interface.name))
    {
        window->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, at_most(version, 4));
    }
    else if (window->handlers.display && !strcmp(interface, ok_display_v1_interface.name))
    {
        window->output = wl_registry_bind(registry, name, &ok_display_v1_interface, 1);
        ok_display_v1_add_listener(window->output, &display_listener, window);
    }
    else if (!strcmp(interface, wl_shm_interface.name))
    {
        window->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    }
    else if (!strcmp(interface, xdg_wm_base_interface.name))
    {
        window->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(window->wm_base, &wm_base_listener, window);
    }
    else if (!strcmp(interface, wl_seat_interface.name))
    {
        window->seat_version = at_most(version, 5);
        window->seat = wl_registry_bind(registry, name, &wl_seat_interface, window->seat_version);
        wl_seat_add_listener(window->seat, &seat_listener, window);
    }
    else if (!strcmp(interface, wl_data_device_manager_interface.name))
    {
        gui_clip_bind(window->clip, registry, name, version);
    }
    else
    {
        gui_text_input_bind(window->text, registry, name, interface);
    }
}

static void registry_global_remove(void* data, struct wl_registry* registry, uint32_t name)
{
    (void)data, (void)registry, (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static void clip_paste(void* context, const char* text, size_t length, int error)
{
    gui_window* window = context;
    int cancelled = gui_paste_error(&window->paste, window->handlers.widgets);
    if (cancelled)
    {
        error = cancelled;
        text = "";
        length = 0;
    }
    window->paste.pending = 0;
    if (window->handlers.paste)
    {
        window->handlers.paste(window->user, text, length, error);
    }
}

int gui_window_copy(gui_window* window, const char* text, size_t length)
{
    return gui_clip_copy(window->clip, text, length);
}

void gui_window_paste(gui_window* window)
{
    gui_paste_begin(&window->paste, window->handlers.widgets, 0);
    gui_clip_paste(window->clip);
}

static int widget_copy(void* context, const char* text, size_t length)
{
    return gui_window_copy(context, text, length);
}

static void widget_paste(void* context)
{
    gui_window_paste(context);
}

gui_clipboard gui_window_clipboard(gui_window* window)
{
    return (gui_clipboard){.copy = widget_copy, .paste = widget_paste, .context = window};
}

gui_window* gui_window_open(
    const char* title,
    const char* app_id,
    int width,
    int height,
    const gui_window_handlers* handlers,
    void* user
)
{
    if (width < 16 || height < 16 || width > 4096 || height > 4096)
    {
        errno = EINVAL;
        return NULL;
    }
    gui_window* window = calloc(1, sizeof(*window));
    if (!window)
    {
        return NULL;
    }
    window->width = width;
    window->height = height;
    window->handlers = *handlers;
    if (handlers->widgets)
    {
        handlers->widgets->menu_managed = 1;
    }
    window->user = user;
    window->clip = gui_clip_new(clip_paste, window);
    window->text = gui_text_input_new(handlers->text_state, handlers->text_edit, user);
    if (!window->clip || !window->text)
    {
        goto fail;
    }
    /* A client may close its pipe before we wrote all of a paste. */
    struct sigaction pipe_action;
    if (sigaction(SIGPIPE, NULL, &pipe_action) == 0 && pipe_action.sa_handler == SIG_DFL)
    {
        signal(SIGPIPE, SIG_IGN);
    }
    window->display = wl_display_connect(NULL);
    if (!window->display)
    {
        goto fail;
    }
    window->registry = wl_display_get_registry(window->display);
    wl_registry_add_listener(window->registry, &registry_listener, window);
    if (wl_display_roundtrip(window->display) < 0)
    {
        goto fail;
    }
    if (!window->compositor || !window->shm || !window->wm_base || !window->seat)
    {
        errno = ENOENT;
        goto fail;
    }
    gui_clip_seat(window->clip, window->seat);
    gui_text_input_seat(window->text, window->seat);
    window->surface = wl_compositor_create_surface(window->compositor);
    window->xdg_surface = xdg_wm_base_get_xdg_surface(window->wm_base, window->surface);
    xdg_surface_add_listener(window->xdg_surface, &xdg_surface_listener, window);
    window->toplevel = xdg_surface_get_toplevel(window->xdg_surface);
    xdg_toplevel_add_listener(window->toplevel, &toplevel_listener, window);
    xdg_toplevel_set_title(window->toplevel, title);
    xdg_toplevel_set_app_id(window->toplevel, app_id);
    wl_surface_commit(window->surface);
    while (!window->configured)
    {
        if (wl_display_dispatch(window->display) < 0)
        {
            goto fail;
        }
    }
    if (gui_shm_create(&window->pool, window->shm, window->width, window->height, 2, WL_SHM_FORMAT_XRGB8888))
    {
        goto fail;
    }
    return window;
fail:
{
    int saved = errno;
    gui_window_close(window);
    errno = saved ? saved : EPROTO;
    return NULL;
}
}

int gui_window_watch(gui_window* window, int fd, short events)
{
    if (window->watched_count >= MAX_WATCHED)
    {
        errno = ENOSPC;
        return -1;
    }
    window->watched[window->watched_count].fd = fd;
    window->watched[window->watched_count].events = events;
    window->watched[window->watched_count].revents = 0;
    ++window->watched_count;
    return 0;
}

void gui_window_unwatch(gui_window* window, int fd)
{
    for (int index = 0; index < window->watched_count; ++index)
    {
        if (window->watched[index].fd == fd)
        {
            window->watched[index] = window->watched[--window->watched_count];
            return;
        }
    }
}

void gui_window_redraw(gui_window* window)
{
    gui_damage_add(&window->damage, window->width, window->height, (gui_rect){0, 0, window->width, window->height});
}

void gui_window_damage(gui_window* window, const gui_damage* changed)
{
    for (int i = 0; i < changed->count; ++i)
    {
        gui_damage_add(&window->damage, window->width, window->height, changed->rects[i]);
    }
}

void gui_window_set_timer(gui_window* window, int interval_ms)
{
    window->timer_ms = interval_ms;
    if (interval_ms <= 0)
    {
        return;
    }
    clock_gettime(CLOCK_MONOTONIC, &window->timer_due);
    window->timer_due.tv_sec += interval_ms / 1000;
    window->timer_due.tv_nsec += (long)(interval_ms % 1000) * 1000000L;
    if (window->timer_due.tv_nsec >= 1000000000L)
    {
        window->timer_due.tv_nsec -= 1000000000L;
        ++window->timer_due.tv_sec;
    }
}

void gui_window_minimize(gui_window* window)
{
    xdg_toplevel_set_minimized(window->toplevel);
    wl_display_flush(window->display);
}

void gui_window_set_title(gui_window* window, const char* title)
{
    xdg_toplevel_set_title(window->toplevel, title);
}

void gui_window_quit(gui_window* window, int status)
{
    window->quit = 1;
    window->status = status;
}

int gui_window_run(gui_window* window)
{
    while (!window->quit)
    {
        if (window->damage.count && !window->frame_due && window->configured)
        {
            draw_frame(window);
        }
        gui_text_input_sync(window->text);
        while (wl_display_prepare_read(window->display) != 0)
        {
            if (wl_display_dispatch_pending(window->display) < 0)
            {
                return 1;
            }
        }
        struct pollfd fds[1 + MAX_WATCHED + GUI_CLIP_POLLS];
        fds[0].fd = wl_display_get_fd(window->display);
        fds[0].events = POLLIN;
        gui_pace_ask(&window->pace, window->display, &window->repeat);
        if (wl_display_flush(window->display) < 0)
        {
            if (errno != EAGAIN)
            {
                wl_display_cancel_read(window->display);
                return 1;
            }
            fds[0].events |= POLLOUT;
        }
        int count = window->watched_count;
        for (int index = 0; index < count; ++index)
        {
            fds[1 + index] = window->watched[index];
            fds[1 + index].revents = 0;
        }
        int timeout = -1;
        if (window->timer_ms > 0)
        {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            long long left = (window->timer_due.tv_sec - now.tv_sec) * 1000LL
                             + (window->timer_due.tv_nsec - now.tv_nsec) / 1000000LL;
            timeout = left < 0 ? 0 : left > 60000 ? 60000 : (int)left;
        }
        int repeat = gui_pace_timeout(&window->pace, &window->repeat);
        if (repeat >= 0 && (timeout < 0 || repeat < timeout))
        {
            timeout = repeat;
        }
        int clip_count = gui_clip_prepare(window->clip, fds + 1 + count, &timeout);
        int ready = poll(fds, (nfds_t)(1 + count + clip_count), timeout);
        if (ready < 0)
        {
            wl_display_cancel_read(window->display);
            if (errno == EINTR)
            {
                continue;
            }
            return 1;
        }
        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP))
        {
            if (wl_display_read_events(window->display) < 0)
            {
                return 1;
            }
        }
        else
        {
            wl_display_cancel_read(window->display);
        }
        if (wl_display_dispatch_pending(window->display) < 0)
        {
            return 1;
        }
        gui_repeat_sync(&window->repeat, window->handlers.widgets);
        gui_key repeated;
        if (!window->quit && !window->paste.pending && gui_pace_answered(&window->pace)
            && gui_repeat_fire(&window->repeat, window->mods, gui_now_ms(), &repeated) && window->handlers.key)
        {
            window->handlers.key(window->user, &repeated);
            gui_repeat_sync(&window->repeat, window->handlers.widgets);
        }
        if (!window->quit)
        {
            gui_clip_dispatch(window->clip, fds + 1 + count, clip_count);
        }
        for (int index = 0; index < count && !window->quit; ++index)
        {
            if (fds[1 + index].revents && window->handlers.ready)
            {
                window->handlers.ready(window->user, fds[1 + index].fd, fds[1 + index].revents);
            }
        }
        if (window->timer_ms > 0 && !window->quit)
        {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec > window->timer_due.tv_sec
                || (now.tv_sec == window->timer_due.tv_sec && now.tv_nsec >= window->timer_due.tv_nsec))
            {
                gui_window_set_timer(window, window->timer_ms);
                if (window->handlers.timer)
                {
                    window->handlers.timer(window->user);
                }
            }
        }
    }
    return window->status;
}

void gui_window_close(gui_window* window)
{
    if (!window)
    {
        return;
    }
    /* A frame still pending when the window closes never gets its done
     * event: the callback proxy is destroyed here, not in frame_done. */
    if (window->frame_callback)
    {
        wl_callback_destroy(window->frame_callback);
    }
    gui_pace_drop(&window->pace);
    if (window->output)
    {
        ok_display_v1_destroy(window->output);
    }
    if (window->toplevel)
    {
        xdg_toplevel_destroy(window->toplevel);
    }
    if (window->xdg_surface)
    {
        xdg_surface_destroy(window->xdg_surface);
    }
    if (window->surface)
    {
        wl_surface_destroy(window->surface);
    }
    gui_shm_destroy(&window->pool);
    gui_text_input_free(window->text);
    int release = window->seat_version >= 5;
    if (window->keyboard)
    {
        release ? wl_keyboard_release(window->keyboard) : wl_keyboard_destroy(window->keyboard);
    }
    if (window->pointer)
    {
        release ? wl_pointer_release(window->pointer) : wl_pointer_destroy(window->pointer);
    }
    if (window->seat)
    {
        release ? wl_seat_release(window->seat) : wl_seat_destroy(window->seat);
    }
    if (window->wm_base)
    {
        xdg_wm_base_destroy(window->wm_base);
    }
    if (window->shm)
    {
        wl_shm_destroy(window->shm);
    }
    if (window->compositor)
    {
        wl_compositor_destroy(window->compositor);
    }
    if (window->registry)
    {
        wl_registry_destroy(window->registry);
    }
    gui_clip_finish_copy(window->clip, window->display);
    gui_clip_free(window->clip);
    if (window->display)
    {
        wl_display_roundtrip(window->display);
        wl_display_disconnect(window->display);
    }
    free(window);
}
