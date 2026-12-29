/*
 * okgui shell client (shell.h): ok_shell_v1 layer surfaces and the toplevel
 * list on one Wayland connection. Input events find their layer through the
 * wl_surface's user data. A layer draws only after its configure, when a
 * redraw was asked for and the last frame's callback came.
 */
#define _GNU_SOURCE
#include "shell.h"

#include "ok-shell-v1-client-protocol.h"
#include "seat_options.h"
#include "wayland.h"

#include <errno.h>
#include <poll.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

#define MAX_WATCHED 24

_Static_assert(
    GUI_LAYER_BACKGROUND == (int)OK_SHELL_V1_LAYER_BACKGROUND && GUI_LAYER_PANEL == (int)OK_SHELL_V1_LAYER_PANEL
        && GUI_LAYER_OVERLAY == (int)OK_SHELL_V1_LAYER_OVERLAY && GUI_LAYER_LOCK == (int)OK_SHELL_V1_LAYER_LOCK,
    "layers"
);
_Static_assert(
    GUI_ANCHOR_TOP == (int)OK_LAYER_SURFACE_V1_ANCHOR_TOP && GUI_ANCHOR_BOTTOM == (int)OK_LAYER_SURFACE_V1_ANCHOR_BOTTOM
        && GUI_ANCHOR_LEFT == (int)OK_LAYER_SURFACE_V1_ANCHOR_LEFT
        && GUI_ANCHOR_RIGHT == (int)OK_LAYER_SURFACE_V1_ANCHOR_RIGHT,
    "anchors"
);
_Static_assert(
    GUI_KEYBOARD_NONE == (int)OK_LAYER_SURFACE_V1_KEYBOARD_NONE
        && GUI_KEYBOARD_ON_DEMAND == (int)OK_LAYER_SURFACE_V1_KEYBOARD_ON_DEMAND
        && GUI_KEYBOARD_EXCLUSIVE == (int)OK_LAYER_SURFACE_V1_KEYBOARD_EXCLUSIVE,
    "keyboard modes"
);
_Static_assert(
    GUI_TOPLEVEL_ACTIVATED == (int)OK_TOPLEVEL_LIST_V1_STATE_ACTIVATED
        && GUI_TOPLEVEL_MINIMIZED == (int)OK_TOPLEVEL_LIST_V1_STATE_MINIMIZED,
    "toplevel states"
);

struct gui_layer
{
    gui_shell* shell;
    gui_layer* next;
    struct wl_surface* surface;
    struct ok_layer_surface_v1* role;
    struct wl_callback* frame_callback;
    struct gui_shm pool;
    int width, height; /* of the pool; 0: not configured */
    int retry_width, retry_height;
    uint64_t retry_due;
    int transparent, buffers;
    int redraw, closing, left_down;
    gui_damage damage;
    gui_buffer_age age[2];
    unsigned frames;
    uint32_t pending_digest;
    gui_layer_handlers handlers;
    void* user;
};

struct gui_shell
{
    struct wl_display* display;
    struct wl_registry* registry;
    struct wl_compositor* compositor;
    struct wl_shm* shm;
    struct wl_seat* seat;
    struct wl_output* output;
    struct wl_keyboard* keyboard;
    struct wl_pointer* pointer;
    struct ok_shell_v1* shell;
    struct ok_toplevel_list_v1* toplevels;
    uint32_t seat_version;
    int output_width, output_height;
    gui_layer* layers;
    gui_layer *key_focus, *pointer_focus;
    uint32_t mods;
    gui_repeat repeat;
    struct gui_pace pace;
    int pointer_x, pointer_y;
    struct pollfd watched[MAX_WATCHED];
    int watched_count;
    int timer_ms;
    uint64_t timer_due;
    int quit, status;
    gui_shell_handlers handlers;
    void* user;
};

/* ---- frames ------------------------------------------------------------------ */

static void frame_done(void* data, struct wl_callback* callback, uint32_t time)
{
    (void)time;
    gui_layer* layer = data;
    wl_callback_destroy(callback);
    layer->frame_callback = NULL;
    ++layer->frames;
    if (layer->handlers.presented && !layer->closing)
    {
        layer->handlers.presented(layer->user, layer->frames, layer->pending_digest);
    }
}

static const struct wl_callback_listener frame_listener = {.done = frame_done};

static void draw_layer(gui_layer* layer)
{
    struct gui_shm_buffer* buffer = gui_shm_idle(&layer->pool);
    if (!buffer)
    {
        return; /* a release will arrive; the redraw stays pending */
    }
    gui_canvas canvas;
    gui_canvas_init(&canvas, buffer->pixels, layer->width, layer->height, layer->width);
    layer->redraw = 0;
    gui_damage changed = layer->damage;
    layer->damage.count = 0;
    gui_paint(&canvas, layer->age, (int)(buffer - layer->pool.buffers), &changed, layer->handlers.draw, layer->user);
    if (layer->transparent)
    {
        size_t count = (size_t)layer->width * (size_t)layer->height;
        for (size_t index = 0; index < count; ++index)
        {
            buffer->pixels[index] = buffer->pixels[index] == GUI_TRANSPARENT ? 0 : buffer->pixels[index] | 0xff000000u;
        }
    }
    layer->pending_digest = gui_frame_digest(&canvas, layer->handlers.secret && layer->handlers.secret(layer->user));
    buffer->busy = 1;
    wl_surface_attach(layer->surface, buffer->buffer, 0, 0);
    for (int i = 0; i < changed.count; ++i)
    {
        gui_rect rect = changed.rects[i];
        wl_surface_damage_buffer(layer->surface, rect.x, rect.y, rect.width, rect.height);
    }
    layer->frame_callback = wl_surface_frame(layer->surface);
    wl_callback_add_listener(layer->frame_callback, &frame_listener, layer);
    wl_surface_commit(layer->surface);
}

void gui_layer_damage(gui_layer* layer, int x, int y, int width, int height)
{
    /* Transparent layers replace their colour key after painting. */
    gui_rect rect =
        layer->transparent ? (gui_rect){0, 0, layer->width, layer->height} : (gui_rect){x, y, width, height};
    gui_damage_add(&layer->damage, layer->width, layer->height, rect);
    layer->redraw = layer->damage.count != 0;
}

void gui_layer_redraw(gui_layer* layer)
{
    gui_layer_damage(layer, 0, 0, layer->width, layer->height);
}

/* ---- layer surfaces ---------------------------------------------------------- */

static void resize_layer(gui_layer* layer, int width, int height)
{
    layer->retry_due = 0;
    if (width != layer->width || height != layer->height)
    {
        gui_shm_destroy(&layer->pool);
        memset(layer->age, 0, sizeof(layer->age));
        layer->damage.count = 0;
        layer->width = layer->height = 0;
        if (gui_shm_create(
                &layer->pool,
                layer->shell->shm,
                width,
                height,
                layer->buffers,
                layer->transparent ? WL_SHM_FORMAT_ARGB8888 : WL_SHM_FORMAT_XRGB8888
            ))
        {
            layer->redraw = 0;
            if (!layer->frames)
            {
                /* Let the session service restart a blank greeter or desktop. */
                gui_shell_quit(layer->shell, 1);
                return;
            }
            layer->retry_width = width;
            layer->retry_height = height;
            layer->retry_due = gui_now_ms() + 1000;
            return;
        }
        layer->width = width;
        layer->height = height;
    }
    gui_layer_redraw(layer);
}

static void layer_configure(
    void* data,
    struct ok_layer_surface_v1* role,
    uint32_t serial,
    uint32_t width,
    uint32_t height
)
{
    gui_layer* layer = data;
    ok_layer_surface_v1_ack_configure(role, serial);
    if (layer->closing || !width || !height || width > 8192 || height > 8192)
    {
        return;
    }
    resize_layer(layer, (int)width, (int)height);
}

static void retry_layer(gui_layer* layer, uint64_t now)
{
    if (layer->retry_due && now >= layer->retry_due && !layer->closing)
    {
        resize_layer(layer, layer->retry_width, layer->retry_height);
    }
}

static void layer_dismissed(void* data, struct ok_layer_surface_v1* role)
{
    (void)role;
    gui_layer* layer = data;
    if (!layer->closing && layer->handlers.dismissed)
    {
        layer->handlers.dismissed(layer->user);
    }
}

static void layer_closed(void* data, struct ok_layer_surface_v1* role)
{
    (void)role;
    gui_layer* layer = data;
    if (layer->closing)
    {
        return;
    }
    if (layer->handlers.closed)
    {
        layer->handlers.closed(layer->user);
    }
    else
    {
        gui_layer_close(layer);
    }
}

static const struct ok_layer_surface_v1_listener layer_listener =
    {.configure = layer_configure, .dismissed = layer_dismissed, .closed = layer_closed};

gui_layer* gui_layer_open(
    gui_shell* shell,
    const gui_layer_options* options,
    const gui_layer_handlers* handlers,
    void* user
)
{
    gui_layer* layer = calloc(1, sizeof(*layer));
    if (!layer)
    {
        return NULL;
    }
    layer->shell = shell;
    layer->handlers = *handlers;
    layer->user = user;
    layer->transparent = options->transparent;
    layer->buffers = options->buffers == 1 ? 1 : 2;
    layer->surface = wl_compositor_create_surface(shell->compositor);
    wl_surface_set_user_data(layer->surface, layer);
    layer->role = ok_shell_v1_get_layer_surface(shell->shell, layer->surface, (uint32_t)options->layer);
    ok_layer_surface_v1_add_listener(layer->role, &layer_listener, layer);
    ok_layer_surface_v1_set_anchor(layer->role, options->anchor);
    ok_layer_surface_v1_set_size(layer->role, (uint32_t)options->width, (uint32_t)options->height);
    ok_layer_surface_v1_set_margin(layer->role, options->top, options->right, options->bottom, options->left);
    ok_layer_surface_v1_set_exclusive_zone(layer->role, (uint32_t)options->exclusive);
    ok_layer_surface_v1_set_keyboard(layer->role, (uint32_t)options->keyboard);
    wl_surface_commit(layer->surface);
    layer->next = shell->layers;
    shell->layers = layer;
    return layer;
}

void gui_layer_close(gui_layer* layer)
{
    if (!layer || layer->closing)
    {
        return;
    }
    /* The memory goes at the end of the round: a handler may be running on it. */
    layer->closing = 1;
    gui_shell* shell = layer->shell;
    if (shell->key_focus == layer)
    {
        shell->key_focus = NULL;
        gui_repeat_stop(&shell->repeat);
    }
    if (shell->pointer_focus == layer)
    {
        shell->pointer_focus = NULL;
    }
}

static void destroy_layer(gui_layer* layer)
{
    if (layer->frame_callback)
    {
        wl_callback_destroy(layer->frame_callback);
    }
    ok_layer_surface_v1_destroy(layer->role);
    wl_surface_destroy(layer->surface);
    gui_shm_destroy(&layer->pool);
    free(layer);
}

static void sweep(gui_shell* shell, int all)
{
    for (gui_layer** at = &shell->layers; *at;)
    {
        gui_layer* layer = *at;
        if (all || layer->closing)
        {
            *at = layer->next;
            destroy_layer(layer);
        }
        else
        {
            at = &layer->next;
        }
    }
}

/* ---- keyboard ------------------------------------------------------------------ */

static gui_layer* layer_of(struct wl_surface* surface)
{
    gui_layer* layer = surface ? wl_surface_get_user_data(surface) : NULL;
    return layer && !layer->closing ? layer : NULL;
}

static void keyboard_keymap(void* data, struct wl_keyboard* keyboard, uint32_t format, int32_t fd, uint32_t size)
{
    (void)data, (void)keyboard, (void)format, (void)size;
    close(fd); /* keymap.c: the built-in US layout */
}

static void keyboard_enter(
    void* data,
    struct wl_keyboard* keyboard,
    uint32_t serial,
    struct wl_surface* surface,
    struct wl_array* keys
)
{
    (void)keyboard, (void)serial, (void)keys;
    gui_shell* shell = data;
    gui_seat_refresh(&shell->repeat);
    shell->key_focus = layer_of(surface);
    if (shell->key_focus && shell->key_focus->handlers.focus)
    {
        shell->key_focus->handlers.focus(shell->key_focus->user, 1);
    }
}

static void cancel_pointer(gui_layer* layer)
{
    if (layer && layer->left_down)
    {
        layer->left_down = 0;
        if (layer->handlers.pointer_cancel)
        {
            layer->handlers.pointer_cancel(layer->user);
        }
    }
}

static void keyboard_leave(void* data, struct wl_keyboard* keyboard, uint32_t serial, struct wl_surface* surface)
{
    (void)keyboard, (void)serial, (void)surface;
    gui_shell* shell = data;
    gui_layer* layer = shell->key_focus;
    shell->key_focus = NULL;
    cancel_pointer(layer);
    gui_repeat_stop(&shell->repeat);
    if (layer && layer->handlers.focus)
    {
        layer->handlers.focus(layer->user, 0);
    }
}

static void send_key(gui_shell* shell, const gui_key* key)
{
    if (shell->key_focus && shell->key_focus->handlers.key)
    {
        shell->key_focus->handlers.key(shell->key_focus->user, key);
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
    (void)keyboard, (void)serial, (void)time;
    gui_shell* shell = data;
    gui_key translated;
    gui_key_translate(
        gui_seat_code(&shell->repeat, key),
        shell->mods,
        state == WL_KEYBOARD_KEY_STATE_PRESSED,
        &translated
    );
    gui_repeat_input(
        &shell->repeat,
        shell->key_focus ? shell->key_focus->handlers.widgets : NULL,
        &translated,
        gui_now_ms()
    );
    send_key(shell, &translated);
    gui_wipe(&translated, sizeof(translated)); /* it may be a password's */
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
    gui_shell* shell = data;
    uint32_t mods = (depressed | latched | locked) & (GUI_MOD_SHIFT | GUI_MOD_CAPS | GUI_MOD_CTRL | GUI_MOD_ALT);
    if (mods == shell->mods)
    {
        return;
    }
    shell->mods = mods;
    /* A modifier-only event, so a view can show Caps Lock. */
    gui_key change = {.mods = mods, .sym = GUI_KEY_MODIFIER};
    send_key(shell, &change);
}

static void keyboard_repeat_info(void* data, struct wl_keyboard* keyboard, int32_t rate, int32_t delay)
{
    (void)keyboard;
    gui_repeat_configure(&((gui_shell*)data)->repeat, rate, delay);
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat_info,
};

/* ---- pointer ------------------------------------------------------------------- */

static void pointer_motion_to(gui_shell* shell, wl_fixed_t x, wl_fixed_t y)
{
    shell->pointer_x = wl_fixed_to_int(x);
    shell->pointer_y = wl_fixed_to_int(y);
    gui_layer* layer = shell->pointer_focus;
    if (layer && layer->handlers.pointer_motion)
    {
        layer->handlers.pointer_motion(layer->user, shell->pointer_x, shell->pointer_y);
    }
}

static void pointer_enter(
    void* data,
    struct wl_pointer* pointer,
    uint32_t serial,
    struct wl_surface* surface,
    wl_fixed_t x,
    wl_fixed_t y
)
{
    (void)pointer, (void)serial;
    gui_shell* shell = data;
    shell->pointer_focus = layer_of(surface);
    pointer_motion_to(shell, x, y);
}

static void pointer_leave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface)
{
    (void)pointer, (void)serial, (void)surface;
    gui_shell* shell = data;
    cancel_pointer(shell->pointer_focus);
    shell->pointer_focus = NULL;
}

static void pointer_motion(void* data, struct wl_pointer* pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)pointer, (void)time;
    pointer_motion_to(data, x, y);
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
    (void)pointer, (void)serial, (void)time;
    gui_shell* shell = data;
    gui_layer* layer = shell->pointer_focus;
    if (layer && layer->handlers.pointer_button)
    {
        int pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
        if (button == 0x110u)
        {
            if (!pressed && !layer->left_down)
            {
                return;
            }
            layer->left_down = pressed;
        }
        layer->handlers.pointer_button(layer->user, shell->pointer_x, shell->pointer_y, button, pressed);
    }
}

static void pointer_axis(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    (void)pointer, (void)time;
    gui_shell* shell = data;
    gui_layer* layer = shell->pointer_focus;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL && value && layer && layer->handlers.wheel)
    {
        layer->handlers.wheel(
            layer->user,
            shell->pointer_x,
            shell->pointer_y,
            gui_seat_scroll(&shell->repeat, value > 0 ? 1 : -1)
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

/* ---- seat, output, registry ------------------------------------------------------ */

static void seat_capabilities(void* data, struct wl_seat* seat, uint32_t capabilities)
{
    gui_shell* shell = data;
    if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !shell->keyboard)
    {
        shell->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(shell->keyboard, &keyboard_listener, shell);
    }
    if ((capabilities & WL_SEAT_CAPABILITY_POINTER) && !shell->pointer)
    {
        shell->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(shell->pointer, &pointer_listener, shell);
    }
}

static void seat_name(void* data, struct wl_seat* seat, const char* name)
{
    (void)data, (void)seat, (void)name;
}

static const struct wl_seat_listener seat_listener = {.capabilities = seat_capabilities, .name = seat_name};

static void output_geometry(
    void* data,
    struct wl_output* output,
    int32_t x,
    int32_t y,
    int32_t width,
    int32_t height,
    int32_t subpixel,
    const char* make,
    const char* model,
    int32_t transform
)
{
    (void)data, (void)output, (void)x, (void)y, (void)width, (void)height, (void)subpixel, (void)make, (void)model,
        (void)transform;
}

static void output_mode(
    void* data,
    struct wl_output* output,
    uint32_t flags,
    int32_t width,
    int32_t height,
    int32_t refresh
)
{
    (void)output, (void)refresh;
    gui_shell* shell = data;
    if (flags & WL_OUTPUT_MODE_CURRENT)
    {
        shell->output_width = width;
        shell->output_height = height;
    }
}

static void output_done(void* data, struct wl_output* output)
{
    (void)data, (void)output;
}

static void output_scale(void* data, struct wl_output* output, int32_t scale)
{
    (void)data, (void)output, (void)scale;
}

static const struct wl_output_listener output_listener =
    {.geometry = output_geometry, .mode = output_mode, .done = output_done, .scale = output_scale};

static uint32_t at_most(uint32_t offered, uint32_t wanted)
{
    return offered < wanted ? offered : wanted;
}

static void registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface,
    uint32_t version
)
{
    gui_shell* shell = data;
    if (!strcmp(interface, wl_compositor_interface.name))
    {
        shell->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, at_most(version, 4));
    }
    else if (!strcmp(interface, wl_shm_interface.name))
    {
        shell->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    }
    else if (!strcmp(interface, ok_shell_v1_interface.name))
    {
        shell->shell = wl_registry_bind(registry, name, &ok_shell_v1_interface, 1);
    }
    else if (!strcmp(interface, wl_output_interface.name) && !shell->output)
    {
        shell->output = wl_registry_bind(registry, name, &wl_output_interface, at_most(version, 2));
        wl_output_add_listener(shell->output, &output_listener, shell);
    }
    else if (!strcmp(interface, wl_seat_interface.name) && !shell->seat)
    {
        shell->seat_version = at_most(version, 5);
        shell->seat = wl_registry_bind(registry, name, &wl_seat_interface, shell->seat_version);
        wl_seat_add_listener(shell->seat, &seat_listener, shell);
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

gui_shell* gui_shell_open(const gui_shell_handlers* handlers, void* user)
{
    gui_shell* shell = calloc(1, sizeof(*shell));
    if (!shell)
    {
        return NULL;
    }
    shell->handlers = *handlers;
    shell->user = user;
    shell->display = wl_display_connect(NULL);
    if (!shell->display)
    {
        goto fail;
    }
    shell->registry = wl_display_get_registry(shell->display);
    wl_registry_add_listener(shell->registry, &registry_listener, shell);
    /* The globals, then the output's mode and the seat's capabilities. */
    if (wl_display_roundtrip(shell->display) < 0 || wl_display_roundtrip(shell->display) < 0)
    {
        goto fail;
    }
    if (!shell->compositor || !shell->shm || !shell->seat || !shell->output || !shell->shell)
    {
        errno = ENOENT;
        goto fail;
    }
    return shell;
fail:
{
    int saved = errno;
    gui_shell_close(shell);
    errno = saved ? saved : EPROTO;
    return NULL;
}
}

void gui_shell_close(gui_shell* shell)
{
    if (!shell)
    {
        return;
    }
    sweep(shell, 1);
    gui_pace_drop(&shell->pace);
    int release = shell->seat_version >= 5;
    if (shell->toplevels)
    {
        ok_toplevel_list_v1_destroy(shell->toplevels);
    }
    if (shell->shell)
    {
        ok_shell_v1_destroy(shell->shell);
    }
    if (shell->keyboard)
    {
        release ? wl_keyboard_release(shell->keyboard) : wl_keyboard_destroy(shell->keyboard);
    }
    if (shell->pointer)
    {
        release ? wl_pointer_release(shell->pointer) : wl_pointer_destroy(shell->pointer);
    }
    if (shell->seat)
    {
        release ? wl_seat_release(shell->seat) : wl_seat_destroy(shell->seat);
    }
    if (shell->output)
    {
        wl_output_destroy(shell->output);
    }
    if (shell->shm)
    {
        wl_shm_destroy(shell->shm);
    }
    if (shell->compositor)
    {
        wl_compositor_destroy(shell->compositor);
    }
    if (shell->registry)
    {
        wl_registry_destroy(shell->registry);
    }
    if (shell->display)
    {
        wl_display_flush(shell->display);
        wl_display_disconnect(shell->display);
    }
    free(shell);
}

void gui_shell_output(const gui_shell* shell, int* width, int* height)
{
    *width = shell->output_width;
    *height = shell->output_height;
}

/* ---- toplevels --------------------------------------------------------------------- */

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
    (void)list;
    gui_shell* shell = data;
    if (shell->handlers.toplevel)
    {
        shell->handlers.toplevel(shell->user, id, pid, state, app_id, title);
    }
}

static void list_removed(void* data, struct ok_toplevel_list_v1* list, uint32_t id)
{
    (void)list;
    gui_shell* shell = data;
    if (shell->handlers.toplevel_removed)
    {
        shell->handlers.toplevel_removed(shell->user, id);
    }
}

static void list_done(void* data, struct ok_toplevel_list_v1* list)
{
    (void)list;
    gui_shell* shell = data;
    if (shell->handlers.toplevel_done)
    {
        shell->handlers.toplevel_done(shell->user);
    }
}

static const struct ok_toplevel_list_v1_listener list_listener =
    {.toplevel = list_toplevel, .removed = list_removed, .done = list_done};

int gui_shell_list_toplevels(gui_shell* shell)
{
    if (!shell->toplevels)
    {
        shell->toplevels = ok_shell_v1_get_toplevel_list(shell->shell);
        if (!shell->toplevels)
        {
            return -1;
        }
        ok_toplevel_list_v1_add_listener(shell->toplevels, &list_listener, shell);
    }
    return 0;
}

void gui_shell_activate(gui_shell* shell, uint32_t id)
{
    ok_toplevel_list_v1_activate(shell->toplevels, id);
}

void gui_shell_minimize(gui_shell* shell, uint32_t id)
{
    ok_toplevel_list_v1_minimize(shell->toplevels, id);
}

void gui_shell_close_toplevel(gui_shell* shell, uint32_t id)
{
    ok_toplevel_list_v1_close(shell->toplevels, id);
}

/* ---- loop ---------------------------------------------------------------------------- */

int gui_shell_watch(gui_shell* shell, int fd, short events)
{
    if (shell->watched_count >= MAX_WATCHED)
    {
        errno = ENOSPC;
        return -1;
    }
    shell->watched[shell->watched_count++] = (struct pollfd){.fd = fd, .events = events};
    return 0;
}

void gui_shell_unwatch(gui_shell* shell, int fd)
{
    for (int index = 0; index < shell->watched_count; ++index)
    {
        if (shell->watched[index].fd == fd)
        {
            shell->watched[index] = shell->watched[--shell->watched_count];
            return;
        }
    }
}

static int is_watched(const gui_shell* shell, int fd)
{
    for (int index = 0; index < shell->watched_count; ++index)
    {
        if (shell->watched[index].fd == fd)
        {
            return 1;
        }
    }
    return 0;
}

void gui_shell_set_timer(gui_shell* shell, int interval_ms)
{
    shell->timer_ms = interval_ms > 0 ? interval_ms : 0;
    shell->timer_due = gui_now_ms() + (uint64_t)shell->timer_ms;
}

void gui_shell_quit(gui_shell* shell, int status)
{
    shell->quit = 1;
    shell->status = status;
}

static int wait_ms(const gui_shell* shell)
{
    uint64_t now = gui_now_ms();
    int timeout = gui_pace_timeout(&shell->pace, &shell->repeat);
    uint64_t due = shell->timer_ms ? shell->timer_due : 0;
    for (const gui_layer* layer = shell->layers; layer; layer = layer->next)
    {
        if (layer->retry_due && (!due || layer->retry_due < due))
        {
            due = layer->retry_due;
        }
    }
    if (due)
    {
        uint64_t left = due > now ? due - now : 0;
        int timer = left > 60000 ? 60000 : (int)left;
        if (timeout < 0 || timer < timeout)
        {
            timeout = timer;
        }
    }
    return timeout;
}

int gui_shell_run(gui_shell* shell)
{
    while (!shell->quit)
    {
        sweep(shell, 0);
        uint64_t now = gui_now_ms();
        for (gui_layer* layer = shell->layers; layer; layer = layer->next)
        {
            retry_layer(layer, now);
            if (layer->redraw && layer->width && !layer->frame_callback && !layer->closing)
            {
                draw_layer(layer);
            }
        }
        while (wl_display_prepare_read(shell->display) != 0)
        {
            if (wl_display_dispatch_pending(shell->display) < 0)
            {
                return 1;
            }
        }
        struct pollfd fds[1 + MAX_WATCHED];
        int count = shell->watched_count;
        fds[0] = (struct pollfd){.fd = wl_display_get_fd(shell->display), .events = POLLIN};
        gui_pace_ask(&shell->pace, shell->display, &shell->repeat);
        if (wl_display_flush(shell->display) < 0)
        {
            if (errno != EAGAIN)
            {
                wl_display_cancel_read(shell->display);
                return 1;
            }
            fds[0].events |= POLLOUT;
        }
        for (int index = 0; index < count; ++index)
        {
            fds[1 + index] = (struct pollfd){.fd = shell->watched[index].fd, .events = shell->watched[index].events};
        }
        int ready = poll(fds, (nfds_t)(1 + count), wait_ms(shell));
        if (ready < 0)
        {
            wl_display_cancel_read(shell->display);
            if (errno == EINTR)
            {
                continue;
            }
            return 1;
        }
        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP))
        {
            if (wl_display_read_events(shell->display) < 0)
            {
                return 1;
            }
        }
        else
        {
            wl_display_cancel_read(shell->display);
        }
        if (wl_display_dispatch_pending(shell->display) < 0)
        {
            return 1;
        }
        gui_repeat_sync(&shell->repeat, shell->key_focus ? shell->key_focus->handlers.widgets : NULL);
        gui_key repeated;
        if (!shell->quit && gui_pace_answered(&shell->pace)
            && gui_repeat_fire(&shell->repeat, shell->mods, gui_now_ms(), &repeated))
        {
            send_key(shell, &repeated);
            gui_wipe(&repeated, sizeof(repeated));
        }
        for (int index = 0; index < count && !shell->quit; ++index)
        {
            /* An earlier handler may have dropped or closed the descriptor. */
            if (fds[1 + index].revents && is_watched(shell, fds[1 + index].fd) && shell->handlers.ready)
            {
                shell->handlers.ready(shell->user, fds[1 + index].fd, fds[1 + index].revents);
            }
        }
        if (shell->timer_ms && !shell->quit && gui_now_ms() >= shell->timer_due)
        {
            gui_shell_set_timer(shell, shell->timer_ms);
            if (shell->handlers.timer)
            {
                shell->handlers.timer(shell->user);
            }
        }
    }
    return shell->status;
}
