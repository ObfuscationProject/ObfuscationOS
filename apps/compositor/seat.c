/*
 * wl_seat (version 5) with a keyboard and a pointer fed by the bridge's INPUT
 * records (evdev events from every seat0 input device, merged).
 *
 * Keyboard: keys go to the focused toplevel (focus follows mapping and
 * clicks). No XKB keymap is generated yet: wl_keyboard.keymap announces
 * no_keymap, so clients see raw evdev key codes; modifiers carry the XKB
 * default masks for Shift, Control, Alt (Mod1) and Super (Mod4).
 * Pointer: relative motion (REL_X/REL_Y), the wheel and buttons, applied at
 * SYN_REPORT; the pointer starts at the output's centre and is clamped to it.
 * Absolute devices (tablets) and touch are not routed yet. No cursor image is
 * drawn yet (wl_pointer.set_cursor is accepted and ignored).
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "compositor.h"

#define MOD_SHIFT 0x01u
#define MOD_CONTROL 0x04u
#define MOD_ALT 0x08u
#define MOD_SUPER 0x40u

static void release_resource(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void unlink_resource(struct wl_resource *resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

static int same_client(struct wl_resource *resource, struct comp_surface *surface)
{
    return surface && wl_resource_get_client(resource) == wl_resource_get_client(surface->resource);
}

static uint32_t next_serial(struct comp_server *server)
{
    return wl_display_next_serial(server->display);
}

static void keyboard_send_enter(struct wl_resource *keyboard, struct comp_server *server, struct comp_surface *surface)
{
    struct wl_array keys;
    wl_array_init(&keys);
    uint32_t serial = next_serial(server);
    wl_keyboard_send_enter(keyboard, serial, surface->resource, &keys);
    wl_array_release(&keys);
    wl_keyboard_send_modifiers(keyboard, serial, server->seat.modifiers, 0, 0, 0);
}

void comp_seat_focus_keyboard(struct comp_server *server, struct comp_surface *surface)
{
    struct comp_seat *seat = &server->seat;
    if (seat->keyboard_focus == surface)
        return;
    struct wl_resource *keyboard;
    if (seat->keyboard_focus) {
        uint32_t serial = next_serial(server);
        wl_resource_for_each(keyboard, &seat->keyboards)
        {
            if (same_client(keyboard, seat->keyboard_focus))
                wl_keyboard_send_leave(keyboard, serial, seat->keyboard_focus->resource);
        }
        comp_xdg_set_activated(seat->keyboard_focus, 0);
    }
    seat->keyboard_focus = surface;
    if (surface) {
        wl_resource_for_each(keyboard, &seat->keyboards)
        {
            if (same_client(keyboard, surface))
                keyboard_send_enter(keyboard, server, surface);
        }
        comp_xdg_set_activated(surface, 1);
        comp_log("OK_COMPOSITOR focus=keyboard surface=%u\n", surface->id);
    }
}

static void pointer_send_frame(struct wl_resource *pointer)
{
    if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION)
        wl_pointer_send_frame(pointer);
}

static wl_fixed_t local_x(struct comp_seat *seat, struct comp_surface *surface)
{
    return seat->pointer_x - wl_fixed_from_int(surface->x);
}

static wl_fixed_t local_y(struct comp_seat *seat, struct comp_surface *surface)
{
    return seat->pointer_y - wl_fixed_from_int(surface->y);
}

void comp_seat_pointer_update(struct comp_server *server, uint32_t time_ms)
{
    struct comp_seat *seat = &server->seat;
    struct comp_surface *under = comp_surface_at(server, seat->pointer_x, seat->pointer_y);
    struct wl_resource *pointer;
    if (under != seat->pointer_focus) {
        if (seat->pointer_focus) {
            uint32_t serial = next_serial(server);
            wl_resource_for_each(pointer, &seat->pointers)
            {
                if (same_client(pointer, seat->pointer_focus)) {
                    wl_pointer_send_leave(pointer, serial, seat->pointer_focus->resource);
                    pointer_send_frame(pointer);
                }
            }
        }
        seat->pointer_focus = under;
        if (under) {
            uint32_t serial = next_serial(server);
            wl_resource_for_each(pointer, &seat->pointers)
            {
                if (same_client(pointer, under)) {
                    wl_pointer_send_enter(pointer, serial, under->resource, local_x(seat, under), local_y(seat, under));
                    pointer_send_frame(pointer);
                }
            }
            comp_log("OK_COMPOSITOR focus=pointer surface=%u x=%d y=%d\n", under->id,
                     wl_fixed_to_int(local_x(seat, under)), wl_fixed_to_int(local_y(seat, under)));
        }
        return;
    }
    if (!under)
        return;
    wl_resource_for_each(pointer, &seat->pointers)
    {
        if (same_client(pointer, under)) {
            wl_pointer_send_motion(pointer, time_ms, local_x(seat, under), local_y(seat, under));
            pointer_send_frame(pointer);
        }
    }
}

void comp_seat_surface_gone(struct comp_server *server, struct comp_surface *surface)
{
    struct comp_seat *seat = &server->seat;
    if (seat->keyboard_focus == surface)
        seat->keyboard_focus = NULL;
    if (seat->pointer_focus == surface)
        seat->pointer_focus = NULL;
}

static uint32_t modifier_bit(uint32_t code)
{
    switch (code) {
    case 42: /* KEY_LEFTSHIFT */
    case 54: /* KEY_RIGHTSHIFT */
        return MOD_SHIFT;
    case 29: /* KEY_LEFTCTRL */
    case 97: /* KEY_RIGHTCTRL */
        return MOD_CONTROL;
    case 56:  /* KEY_LEFTALT */
    case 100: /* KEY_RIGHTALT */
        return MOD_ALT;
    case 125: /* KEY_LEFTMETA */
    case 126: /* KEY_RIGHTMETA */
        return MOD_SUPER;
    default:
        return 0;
    }
}

static void keyboard_key(struct comp_server *server, uint32_t time_ms, uint32_t code, int32_t value)
{
    struct comp_seat *seat = &server->seat;
    if (value == 2)
        return; /* clients repeat keys themselves (wl_keyboard.repeat_info) */
    uint32_t state = value ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
    uint32_t bit = modifier_bit(code);
    uint32_t before = seat->modifiers;
    if (bit)
        seat->modifiers = value ? seat->modifiers | bit : seat->modifiers & ~bit;
    comp_log("OK_COMPOSITOR input=key code=%u state=%u focus=%u\n", code, state,
             seat->keyboard_focus ? seat->keyboard_focus->id : 0);
    if (!seat->keyboard_focus)
        return;
    uint32_t serial = next_serial(server);
    struct wl_resource *keyboard;
    wl_resource_for_each(keyboard, &seat->keyboards)
    {
        if (!same_client(keyboard, seat->keyboard_focus))
            continue;
        wl_keyboard_send_key(keyboard, serial, time_ms, code, state);
        if (seat->modifiers != before)
            wl_keyboard_send_modifiers(keyboard, serial, seat->modifiers, 0, 0, 0);
    }
}

static void pointer_button(struct comp_server *server, uint32_t time_ms, uint32_t code, int32_t value)
{
    struct comp_seat *seat = &server->seat;
    if (value == 2)
        return;
    uint32_t state = value ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED;
    struct comp_surface *focus = seat->pointer_focus;
    comp_log("OK_COMPOSITOR input=button code=%u state=%u focus=%u x=%d y=%d\n", code, state, focus ? focus->id : 0,
             wl_fixed_to_int(seat->pointer_x), wl_fixed_to_int(seat->pointer_y));
    if (!focus)
        return;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        /* Click to focus and raise. */
        comp_raise(focus);
        comp_seat_focus_keyboard(server, focus);
    }
    uint32_t serial = next_serial(server);
    struct wl_resource *pointer;
    wl_resource_for_each(pointer, &seat->pointers)
    {
        if (same_client(pointer, focus)) {
            wl_pointer_send_button(pointer, serial, time_ms, code, state);
            pointer_send_frame(pointer);
        }
    }
}

static wl_fixed_t clamp_fixed(wl_fixed_t value, uint32_t limit)
{
    if (value < 0)
        return 0;
    wl_fixed_t maximum = wl_fixed_from_int((int)limit - 1);
    return value > maximum ? maximum : value;
}

static void pointer_frame(struct comp_server *server, uint32_t time_ms)
{
    struct comp_seat *seat = &server->seat;
    if (seat->pending_dx || seat->pending_dy) {
        seat->pointer_x = clamp_fixed(seat->pointer_x + wl_fixed_from_int(seat->pending_dx), server->width);
        seat->pointer_y = clamp_fixed(seat->pointer_y + wl_fixed_from_int(seat->pending_dy), server->height);
        seat->pending_dx = seat->pending_dy = 0;
        comp_seat_pointer_update(server, time_ms);
    }
    if (seat->pending_wheel && seat->pointer_focus) {
        struct wl_resource *pointer;
        wl_resource_for_each(pointer, &seat->pointers)
        {
            if (same_client(pointer, seat->pointer_focus)) {
                /* One wheel detent scrolls ten units, as libinput's default. */
                wl_pointer_send_axis(pointer, time_ms, WL_POINTER_AXIS_VERTICAL_SCROLL,
                                     wl_fixed_from_int(-10 * seat->pending_wheel));
                pointer_send_frame(pointer);
            }
        }
    }
    seat->pending_wheel = 0;
}

void comp_seat_input(struct comp_server *server, unsigned device, uint32_t type, uint32_t code, int32_t value,
                     uint64_t timestamp_ns)
{
    (void)device;
    struct comp_seat *seat = &server->seat;
    uint32_t time_ms = (uint32_t)(timestamp_ns / 1000000u);
    if (type == OKSB_EV_KEY) {
        if (code >= OKSB_BTN_MISC && code < 0x160u)
            pointer_button(server, time_ms, code, value);
        else
            keyboard_key(server, time_ms, code, value);
    } else if (type == OKSB_EV_REL) {
        if (code == OKSB_REL_X)
            seat->pending_dx += value;
        else if (code == OKSB_REL_Y)
            seat->pending_dy += value;
        else if (code == OKSB_REL_WHEEL)
            seat->pending_wheel += value;
    } else if (type == OKSB_EV_SYN && code == OKSB_SYN_REPORT) {
        pointer_frame(server, time_ms);
    }
}

/* Objects */

static void pointer_set_cursor(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
                               struct wl_resource *surface, int32_t hotspot_x, int32_t hotspot_y)
{
    (void)client, (void)resource, (void)serial, (void)surface, (void)hotspot_x, (void)hotspot_y;
}

static const struct wl_pointer_interface pointer_implementation = {
    .set_cursor = pointer_set_cursor,
    .release = release_resource,
};

static const struct wl_keyboard_interface keyboard_implementation = {
    .release = release_resource,
};

static const struct wl_touch_interface touch_implementation = {
    .release = release_resource,
};

static void seat_get_pointer(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct comp_server *server = wl_resource_get_user_data(resource);
    struct wl_resource *pointer = wl_resource_create(client, &wl_pointer_interface, wl_resource_get_version(resource), id);
    if (!pointer) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(pointer, &pointer_implementation, server, unlink_resource);
    wl_list_insert(&server->seat.pointers, wl_resource_get_link(pointer));
    struct comp_seat *seat = &server->seat;
    if (seat->pointer_focus && same_client(pointer, seat->pointer_focus)) {
        wl_pointer_send_enter(pointer, next_serial(server), seat->pointer_focus->resource,
                              local_x(seat, seat->pointer_focus), local_y(seat, seat->pointer_focus));
        pointer_send_frame(pointer);
    }
}

static void seat_get_keyboard(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct comp_server *server = wl_resource_get_user_data(resource);
    struct wl_resource *keyboard =
        wl_resource_create(client, &wl_keyboard_interface, wl_resource_get_version(resource), id);
    if (!keyboard) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(keyboard, &keyboard_implementation, server, unlink_resource);
    wl_list_insert(&server->seat.keyboards, wl_resource_get_link(keyboard));
    int fd = memfd_create("wl-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd >= 0) {
        wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, fd, 0);
        close(fd);
    }
    if (wl_resource_get_version(keyboard) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
        wl_keyboard_send_repeat_info(keyboard, 25, 600);
    if (server->seat.keyboard_focus && same_client(keyboard, server->seat.keyboard_focus))
        keyboard_send_enter(keyboard, server, server->seat.keyboard_focus);
}

static void seat_get_touch(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct wl_resource *touch = wl_resource_create(client, &wl_touch_interface, wl_resource_get_version(resource), id);
    if (!touch) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(touch, &touch_implementation, NULL, NULL);
}

static const struct wl_seat_interface seat_implementation = {
    .get_pointer = seat_get_pointer,
    .get_keyboard = seat_get_keyboard,
    .get_touch = seat_get_touch,
    .release = release_resource,
};

static void bind_seat(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    struct wl_resource *resource = wl_resource_create(client, &wl_seat_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &seat_implementation, data, NULL);
    wl_seat_send_capabilities(resource, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    if (version >= WL_SEAT_NAME_SINCE_VERSION)
        wl_seat_send_name(resource, "seat0");
}

int comp_seat_init(struct comp_server *server)
{
    struct comp_seat *seat = &server->seat;
    wl_list_init(&seat->keyboards);
    wl_list_init(&seat->pointers);
    seat->pointer_x = wl_fixed_from_int((int)server->width / 2);
    seat->pointer_y = wl_fixed_from_int((int)server->height / 2);
    return wl_global_create(server->display, &wl_seat_interface, 5, server, bind_seat) ? 0 : -1;
}
