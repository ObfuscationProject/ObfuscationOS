/*
 * wl_seat (version 5) with a keyboard and a pointer fed by the backend's evdev
 * events (every seat0 input device, merged).
 *
 * Keyboard: an XKB keymap compiled by libxkbcommon from the staged
 * xkeyboard-config subset (evdev keycodes, the complete types and compat,
 * pc+us+inet symbols) is sent to every wl_keyboard as a memfd; the seat's
 * xkb_state follows every key and wl_keyboard.modifiers carries its
 * serialized masks. Keys go to the focused toplevel; clients repeat them
 * themselves from wl_keyboard.repeat_info.
 * Pointer: relative and absolute motion (a tablet's position scaled from its
 * axes' ranges to the output), the wheel and buttons, applied per device at
 * SYN_REPORT (pointer_frame.h); every device moves the one pointer, which
 * starts at the output's centre and is clamped to it. A click focuses and raises a toplevel and dismisses popups and
 * overlays it misses; while a button is down the surface it was pressed on keeps the pointer. A server-side frame's
 * title bar moves its window, its border resizes it and its boxes minimize it and send xdg_toplevel.close. The cursor
 * is the client's wl_pointer.set_cursor surface over its windows, else the built-in arrow. Touch is not routed.
 *
 * The keyboard focus is window.c's policy (comp_focus_update). A client only
 * gets the release of a key whose press it got: a key pressed at the lock
 * screen and released after the unlock reaches nobody.
 */
#define _GNU_SOURCE
#include "compositor.h"
#include "text_input.h"
#include "xdg-shell-server-protocol.h"

#include <errno.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon.h>

/* The keymap: explicit components, no rules file (xkeyboard-config's rules
 * are generated at its install and not staged). */
static const char keymap_source[] = "xkb_keymap {\n"
                                    "  xkb_keycodes { include \"evdev+aliases(qwerty)\" };\n"
                                    "  xkb_types { include \"complete\" };\n"
                                    "  xkb_compat { include \"complete\" };\n"
                                    "  xkb_symbols { include \"pc+us+inet(evdev)\" };\n"
                                    "};\n";

static void release_resource(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void unlink_resource(struct wl_resource* resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

static int same_client(struct wl_resource* resource, struct comp_surface* surface)
{
    return surface && wl_resource_get_client(resource) == wl_resource_get_client(surface->resource);
}

static uint32_t next_serial(struct comp_server* server)
{
    return wl_display_next_serial(server->display);
}

/* The serial of an input event sent to the surface's client, which may set
 * the clipboard with it (data_device.c). */
static uint32_t input_serial(struct comp_server* server, struct comp_surface* surface)
{
    uint32_t serial = next_serial(server);
    comp_selection_input_serial(&surface->session->selection, wl_resource_get_client(surface->resource), serial);
    return serial;
}

static uint32_t bytes_digest(const char* data, size_t size)
{
    uint32_t hash = FRAME_DIGEST_INIT;
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= (uint8_t)data[i];
        hash *= 0x01000193u;
    }
    return hash;
}

/* XKB */

int comp_seat_keymap_init(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    seat->xkb_context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES | XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    if (!seat->xkb_context)
    {
        comp_log("OK_COMPOSITOR fail=xkb-context errno=%d\n", errno);
        return -1;
    }
    if (!xkb_context_include_path_append(seat->xkb_context, server->xkb_root))
    {
        struct stat info;
        int stat_errno = stat(server->xkb_root, &info) == 0 ? 0 : errno;
        int access_errno = eaccess(server->xkb_root, R_OK | X_OK) == 0 ? 0 : errno;
        comp_log(
            "OK_COMPOSITOR fail=xkb-include-path errno=%d root=%s stat_errno=%d mode=0%o access_errno=%d\n",
            errno,
            server->xkb_root,
            stat_errno,
            stat_errno ? 0 : (unsigned)info.st_mode,
            access_errno
        );
        return -1;
    }
    seat->xkb_keymap = xkb_keymap_new_from_string(
        seat->xkb_context,
        keymap_source,
        XKB_KEYMAP_FORMAT_TEXT_V1,
        XKB_KEYMAP_COMPILE_NO_FLAGS
    );
    if (!seat->xkb_keymap)
    {
        comp_log("OK_COMPOSITOR fail=xkb-keymap root=%s\n", server->xkb_root);
        return -1;
    }
    seat->xkb_state = xkb_state_new(seat->xkb_keymap);
    seat->keymap_text = xkb_keymap_get_as_string(seat->xkb_keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!seat->xkb_state || !seat->keymap_text)
    {
        comp_log("OK_COMPOSITOR fail=xkb-state\n");
        return -1;
    }
    seat->keymap_size = strlen(seat->keymap_text) + 1;
    seat->keymap_digest = bytes_digest(seat->keymap_text, seat->keymap_size);
    comp_log(
        "OK_COMPOSITOR keymap=xkb_v1 size=%lu digest=0x%08x keys=%u root=%s layout=%s\n",
        (unsigned long)seat->keymap_size,
        seat->keymap_digest,
        xkb_keymap_max_keycode(seat->xkb_keymap) - xkb_keymap_min_keycode(seat->xkb_keymap) + 1,
        server->xkb_root,
        xkb_keymap_layout_get_name(seat->xkb_keymap, 0)
    );
    return 0;
}

void comp_seat_keymap_fini(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    free(seat->keymap_text);
    xkb_state_unref(seat->xkb_state);
    xkb_keymap_unref(seat->xkb_keymap);
    xkb_context_unref(seat->xkb_context);
}

/* One memfd per keyboard with the keymap text: ftruncate, map, copy. */
int comp_seat_keymap_fd(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    int fd = memfd_create("wl-keymap", MFD_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    void* map = MAP_FAILED;
    if (ftruncate(fd, (off_t)seat->keymap_size) == 0)
    {
        map = mmap(NULL, seat->keymap_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    }
    if (map == MAP_FAILED)
    {
        comp_log("OK_COMPOSITOR fail=keymap-memfd errno=%d\n", errno);
        close(fd);
        return -1;
    }
    memcpy(map, seat->keymap_text, seat->keymap_size);
    munmap(map, seat->keymap_size);
    return fd;
}

static void send_keymap(struct comp_server* server, struct wl_resource* keyboard)
{
    int fd = comp_seat_keymap_fd(server);
    if (fd < 0)
    {
#ifdef OK_WAYLAND_BRIDGE
        wl_client_post_no_memory(wl_resource_get_client(keyboard));
#endif
        return;
    }
    wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)server->seat.keymap_size);
    close(fd);
}

static void send_modifiers(struct comp_server* server, struct wl_resource* keyboard, uint32_t serial)
{
    struct comp_seat* seat = &server->seat;
    wl_keyboard_send_modifiers(keyboard, serial, seat->depressed, seat->latched, seat->locked, seat->group);
}

static void keyboard_send_enter(struct wl_resource* keyboard, struct comp_server* server, struct comp_surface* surface)
{
    struct wl_array keys;
    wl_array_init(&keys);
    for (unsigned code = 0; code < sizeof(server->seat.keys_sent) * 8; ++code)
    {
        if (server->seat.keys_sent[code / 8] & (1u << (code % 8)))
        {
            uint32_t* held = wl_array_add(&keys, sizeof(*held));
            if (!held)
            {
                wl_array_release(&keys);
                wl_resource_post_no_memory(keyboard);
                return;
            }
            *held = code;
        }
    }
    uint32_t serial = input_serial(server, surface);
    wl_keyboard_send_enter(keyboard, serial, surface->resource, &keys);
    wl_array_release(&keys);
    send_modifiers(server, keyboard, serial);
}

void comp_seat_focus_keyboard(struct comp_server* server, struct comp_surface* surface)
{
    struct comp_seat* seat = &server->seat;
    if (seat->keyboard_focus == surface)
    {
        return;
    }
    struct wl_resource* keyboard;
    struct comp_surface* previous = seat->keyboard_focus;
    if (previous)
    {
        uint32_t serial = next_serial(server);
        wl_resource_for_each(keyboard, &seat->keyboards)
        {
            if (same_client(keyboard, previous))
            {
                wl_keyboard_send_leave(keyboard, serial, previous->resource);
            }
        }
    }
    seat->keyboard_focus = surface;
    memset(seat->keys_sent, 0, sizeof(seat->keys_sent));
    if (previous)
    {
        comp_xdg_set_activated(previous, 0);
    }
    if (previous && (!surface || surface->session != previous->session))
    {
        comp_selection_focus(&previous->session->selection, NULL);
    }
    if (surface)
    {
        comp_selection_focus(&surface->session->selection, wl_resource_get_client(surface->resource));
    }
    if (surface)
    {
        wl_resource_for_each(keyboard, &seat->keyboards)
        {
            if (same_client(keyboard, surface))
            {
                keyboard_send_enter(keyboard, server, surface);
            }
        }
        comp_xdg_set_activated(surface, 1);
        /* The frame shows the focus. The state may say so already: the first
         * configure announces it, and a layer surface can have the keyboard then. */
        if (surface->xdg && surface->xdg->ssd)
        {
            comp_damage_window(surface);
        }
        comp_trace("OK_COMPOSITOR focus=keyboard surface=%u\n", surface->id);
    }
    comp_text_input_focus(server, surface);
}

/* The masks clients get, from the seat's state; nonzero when they changed. */
static int update_modifiers(struct comp_seat* seat)
{
    uint32_t depressed = xkb_state_serialize_mods(seat->xkb_state, XKB_STATE_MODS_DEPRESSED);
    uint32_t latched = xkb_state_serialize_mods(seat->xkb_state, XKB_STATE_MODS_LATCHED);
    uint32_t locked = xkb_state_serialize_mods(seat->xkb_state, XKB_STATE_MODS_LOCKED);
    uint32_t group = xkb_state_serialize_layout(seat->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    int changed =
        depressed != seat->depressed || latched != seat->latched || locked != seat->locked || group != seat->group;
    seat->depressed = depressed;
    seat->latched = latched;
    seat->locked = locked;
    seat->group = group;
    return changed;
}

/* Pointer */

static void pointer_send_frame(struct wl_resource* pointer)
{
    if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION)
    {
        wl_pointer_send_frame(pointer);
    }
}

static void cursor_reset(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    if (!seat->cursor_surface && !seat->cursor_hidden)
    {
        return;
    }
    seat->cursor_surface = NULL;
    seat->cursor_hidden = 0;
    comp_cursor_changed(server);
}

static void cancel_buttons(struct comp_seat* seat)
{
    seat->button_grab = 0;
    seat->last_button_serial = 0;
    memset(seat->buttons_sent, 0, sizeof(seat->buttons_sent));
}

void comp_seat_pointer_update(struct comp_server* server, uint32_t time_ms)
{
    struct comp_seat* seat = &server->seat;
    if (seat->grab != COMP_GRAB_NONE)
    {
        return;
    }
    int sx = 0, sy = 0;
    struct comp_surface* under =
        comp_surface_at(server, wl_fixed_to_int(seat->pointer_x), wl_fixed_to_int(seat->pointer_y), &sx, &sy);
    /* The implicit grab: a drag (a selection, a slider) stays with its surface. */
    if (seat->button_grab && seat->pointer_focus && seat->pointer_focus->mapped
        && comp_surface_visible(seat->pointer_focus))
    {
        under = seat->pointer_focus;
    }
#ifndef OK_WAYLAND_BRIDGE
    else
        /* A server-side frame is the compositor's: no client focus there. */
        if (under && (sx < 0 || sy < 0 || sx >= under->width || sy >= under->height))
        {
            under = NULL;
        }
#endif
#ifdef OK_WAYLAND_BRIDGE
    wl_fixed_t lx = seat->pointer_x - wl_fixed_from_int(under ? under->hit_x : 0);
    wl_fixed_t ly = seat->pointer_y - wl_fixed_from_int(under ? under->hit_y : 0);
#else
    wl_fixed_t lx = seat->pointer_x - wl_fixed_from_int(under ? under->x : 0);
    wl_fixed_t ly = seat->pointer_y - wl_fixed_from_int(under ? under->y : 0);
#endif
    struct wl_resource* pointer;
    if (under != seat->pointer_focus)
    {
        struct comp_surface* previous = seat->pointer_focus;
        if (previous)
        {
            uint32_t serial = next_serial(server);
            wl_resource_for_each(pointer, &seat->pointers)
            {
                if (same_client(pointer, previous))
                {
                    wl_pointer_send_leave(pointer, serial, previous->resource);
                    pointer_send_frame(pointer);
                }
            }
        }
        seat->pointer_focus = under;
        cancel_buttons(seat);
        if (!under || !previous
            || wl_resource_get_client(under->resource) != wl_resource_get_client(previous->resource))
        {
            cursor_reset(server);
        }
        if (under)
        {
            uint32_t serial = input_serial(server, under);
#ifdef OK_WAYLAND_BRIDGE
            seat->enter_serial = serial;
#endif
            wl_resource_for_each(pointer, &seat->pointers)
            {
                if (same_client(pointer, under))
                {
                    wl_pointer_send_enter(pointer, serial, under->resource, lx, ly);
                    pointer_send_frame(pointer);
                }
            }
            comp_trace(
                "OK_COMPOSITOR focus=pointer surface=%u x=%d y=%d\n",
                under->id,
                wl_fixed_to_int(lx),
                wl_fixed_to_int(ly)
            );
        }
        return;
    }
    if (!under)
    {
        return;
    }
    wl_resource_for_each(pointer, &seat->pointers)
    {
        if (same_client(pointer, under))
        {
            wl_pointer_send_motion(pointer, time_ms, lx, ly);
            pointer_send_frame(pointer);
        }
    }
}

void comp_seat_release_pointer(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    if (seat->pointer_focus)
    {
        struct wl_resource* pointer;
        uint32_t serial = next_serial(server);
        wl_resource_for_each(pointer, &seat->pointers)
        {
            if (same_client(pointer, seat->pointer_focus))
            {
                wl_pointer_send_leave(pointer, serial, seat->pointer_focus->resource);
                pointer_send_frame(pointer);
            }
        }
        seat->pointer_focus = NULL;
    }
    cancel_buttons(seat);
    cursor_reset(server);
}

void comp_seat_discard_reports(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    seat->unsynced |= seat->partial;
    seat->partial = 0;
    memset(seat->pending, 0, sizeof(seat->pending));
}

void comp_seat_reset_input(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    comp_input_method_forget(server, -1);
    for (uint32_t code = 0; code < 8 * sizeof(seat->keys_down); ++code)
    {
        if (seat->keys_down[code / 8] & (1u << (code % 8)))
        {
            xkb_state_update_key(seat->xkb_state, code + 8, XKB_KEY_UP);
        }
    }
    memset(seat->keys_down, 0, sizeof(seat->keys_down));
    memset(seat->keys_sent, 0, sizeof(seat->keys_sent));
    update_modifiers(seat);
    seat->buttons_down = 0;
    cancel_buttons(seat);
    comp_seat_discard_reports(server);
    memset(seat->pressed.owners, 0, sizeof(seat->pressed.owners));
    seat->keyboards_seen = 0;
}

void comp_seat_input_lost(struct comp_server* server, unsigned device, uint32_t driver, uint32_t seat)
{
    comp_log(
        "OK_COMPOSITOR input=loss device=%s driver_dropped=%u seat_dropped=%u\n",
        server->device_names[device],
        driver,
        seat
    );
    struct comp_seat* input = &server->seat;
    const uint8_t mask = (uint8_t)(1u << device);
    input->pending[device] = (struct comp_input_frame){0};
    input->partial &= (uint8_t)~mask;
    input->unsynced |= mask;
    /* A shared button can outlast the device that began the drag. */
    int cancel_pointer = input->grab != COMP_GRAB_NONE && input->grab_device == device;
    if (input->press_device == device && comp_pressed_by(&input->pressed, device, input->press_code))
    {
        input->last_button_serial = 0;
    }
    for (uint32_t code = 0; code < sizeof(input->pressed.owners); ++code)
    {
        if (!(input->pressed.owners[code] & mask))
        {
            continue;
        }
        input->pressed.owners[code] &= (uint8_t)~mask;
        if (!input->pressed.owners[code] && code >= COMP_BTN_MISC && code < 0x160u)
        {
            --input->buttons_down;
            cancel_pointer |= input->buttons_sent[code - COMP_BTN_MISC] || !input->buttons_down;
        }
    }
    if (cancel_pointer)
    {
        comp_seat_release_pointer(server);
        comp_window_grab_end(server, comp_now_ms());
    }
    if (input->keyboards_seen & mask)
    {
        /* Leave cancels client repeat without synthesizing a keystroke. */
        struct comp_surface* focus = input->keyboard_focus;
        comp_seat_focus_keyboard(server, NULL);
        for (uint32_t code = 0; code < sizeof(input->pressed.owners); ++code)
        {
            uint8_t bit = (uint8_t)(1u << (code % 8));
            if (!input->pressed.owners[code] && (input->keys_down[code / 8] & bit))
            {
                xkb_state_update_key(input->xkb_state, code + 8, XKB_KEY_UP);
                input->keys_down[code / 8] &= (uint8_t)~bit;
            }
        }
        update_modifiers(input);
        comp_seat_focus_keyboard(server, focus);
        comp_input_method_forget(server, (int)device);
    }
}

void comp_seat_surface_gone(struct comp_server* server, struct comp_surface* surface)
{
    struct comp_seat* seat = &server->seat;
    if (seat->keyboard_focus == surface)
    {
        seat->keyboard_focus = NULL;
        comp_selection_focus(&surface->session->selection, NULL);
        comp_text_input_focus(server, NULL);
    }
    if (seat->pointer_focus == surface)
    {
        seat->pointer_focus = NULL;
        cancel_buttons(seat);
    }
    if (seat->grab_surface == surface)
    {
        seat->grab = COMP_GRAB_NONE;
        seat->grab_surface = NULL;
    }
    if (seat->cursor_surface == surface)
    {
        seat->cursor_surface = NULL;
        comp_cursor_changed(server);
    }
}

/* A key for the focused client: every press, and the release of a press it got. */
static void deliver_key(struct comp_server* server, uint32_t time_ms, uint32_t code, uint32_t state)
{
    struct comp_seat* seat = &server->seat;
    const uint8_t bit = (uint8_t)(1u << (code % 8));
    const int pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    if (!pressed && !(seat->keys_sent[code / 8] & bit))
    {
        return;
    }
    seat->keys_sent[code / 8] =
        (uint8_t)(pressed && seat->keyboard_focus ? seat->keys_sent[code / 8] | bit : seat->keys_sent[code / 8] & ~bit);
    if (!seat->keyboard_focus || wl_list_empty(&seat->keyboards))
    {
        return;
    }
    uint32_t serial = input_serial(server, seat->keyboard_focus);
    struct wl_resource* keyboard;
    wl_resource_for_each(keyboard, &seat->keyboards)
    {
        if (same_client(keyboard, seat->keyboard_focus))
        {
            wl_keyboard_send_key(keyboard, serial, time_ms, code, state);
        }
    }
}

void comp_seat_key(struct comp_server* server, unsigned device, uint32_t time_ms, uint32_t code, int32_t value)
{
    struct comp_seat* seat = &server->seat;
    if (value == 2)
    {
        return; /* clients repeat keys themselves (wl_keyboard.repeat_info) */
    }
    /* Ownership and XKB advance together when a held key is consumed. */
    if (comp_input_method_hold(server, device, time_ms, code, value)
        || !comp_pressed_change(&seat->pressed, device, code, value))
    {
        return;
    }
    uint32_t state = value ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
    if (code >= 8 * sizeof(seat->keys_down))
    {
        return;
    }
    const uint8_t bit = (uint8_t)(1u << (code % 8));
    xkb_state_update_key(seat->xkb_state, code + 8, value ? XKB_KEY_DOWN : XKB_KEY_UP);
    int modifiers_changed = update_modifiers(seat);
    seat->keys_down[code / 8] = (uint8_t)(value ? seat->keys_down[code / 8] | bit : seat->keys_down[code / 8] & ~bit);
    struct comp_surface* focus = seat->keyboard_focus;
    /* These clients can start a hidden line without telling the compositor.
     * A release can arrive after the focus moved. */
    const char* app = focus && focus->xdg ? focus->xdg->app_id : "";
    const int hidden = (server->shown && server->shown->kind == COMP_SESSION_GREETER)
                       || !strcmp(app, "org.obfuscationos.settings") || !strcmp(app, "org.obfuscationos.terminal");
    uint8_t* held = &seat->keys_hidden[code / 8];
    if (hidden || (!value && (*held & bit)))
    {
        comp_trace("OK_COMPOSITOR input=key code=hidden focus=%u\n", focus ? focus->id : 0);
    }
    else
    {
        comp_trace(
            "OK_COMPOSITOR input=key code=%u state=%u focus=%u sym=0x%x mods=0x%x\n",
            code,
            state,
            focus ? focus->id : 0,
            (unsigned)xkb_state_key_get_one_sym(seat->xkb_state, code + 8),
            seat->depressed
        );
    }
    *held = (uint8_t)(value && hidden ? *held | bit : *held & ~bit);
    if (comp_input_method_key(server, time_ms, code, state, modifiers_changed))
    {
        return;
    }
    deliver_key(server, time_ms, code, state);
    if (modifiers_changed)
    {
        comp_seat_sync_modifiers(server);
    }
}

void comp_seat_virtual_key(struct comp_server* server, uint32_t time_ms, uint32_t code, uint32_t state)
{
    if (code < 8 * sizeof(server->seat.keys_sent))
    {
        deliver_key(server, time_ms, code, state ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
    }
}

void comp_seat_virtual_modifiers(
    struct comp_server* server,
    uint32_t depressed,
    uint32_t latched,
    uint32_t locked,
    uint32_t group
)
{
    struct comp_seat* seat = &server->seat;
    uint32_t serial = next_serial(server);
    struct wl_resource* keyboard;
    wl_resource_for_each(keyboard, &seat->keyboards)
    {
        if (same_client(keyboard, seat->keyboard_focus))
        {
            wl_keyboard_send_modifiers(keyboard, serial, depressed, latched, locked, group);
        }
    }
}

void comp_seat_sync_modifiers(struct comp_server* server)
{
    const struct comp_seat* seat = &server->seat;
    comp_seat_virtual_modifiers(server, seat->depressed, seat->latched, seat->locked, seat->group);
}

void comp_seat_send_button(struct comp_server* server, uint32_t serial, uint32_t time_ms, uint32_t code, uint32_t state)
{
    struct comp_seat* seat = &server->seat;
    struct comp_surface* focus = seat->pointer_focus;
    if (focus)
    {
        comp_selection_input_serial(&focus->session->selection, wl_resource_get_client(focus->resource), serial);
        struct wl_resource* pointer;
        wl_resource_for_each(pointer, &seat->pointers)
        {
            if (same_client(pointer, focus))
            {
                wl_pointer_send_button(pointer, serial, time_ms, code, state);
                pointer_send_frame(pointer);
            }
        }
    }
}

static void pointer_button(struct comp_server* server, unsigned device, uint32_t time_ms, uint32_t code, int32_t value)
{
    struct comp_seat* seat = &server->seat;
    if (value == 2)
    {
        return;
    }
    uint32_t state = value ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED;
    int px = wl_fixed_to_int(seat->pointer_x), py = wl_fixed_to_int(seat->pointer_y);
    if (state == WL_POINTER_BUTTON_STATE_PRESSED)
    {
        ++seat->buttons_down;
    }
    else if (seat->buttons_down)
    {
        --seat->buttons_down;
    }
    if (seat->grab != COMP_GRAB_NONE)
    {
        comp_trace("OK_COMPOSITOR input=button code=%u state=%u focus=0 x=%d y=%d grab=1\n", code, state, px, py);
        if (state == WL_POINTER_BUTTON_STATE_RELEASED && !seat->buttons_down)
        {
            comp_window_grab_end(server, time_ms);
        }
        return;
    }
    if (state == WL_POINTER_BUTTON_STATE_PRESSED && !seat->button_grab)
    {
        comp_seat_pointer_update(server, time_ms);
    }
    struct comp_surface* focus = seat->pointer_focus;
    comp_trace(
        "OK_COMPOSITOR input=button code=%u state=%u focus=%u x=%d y=%d\n",
        code,
        state,
        focus ? focus->id : 0,
        px,
        py
    );
    uint32_t serial = next_serial(server);
    if (state == WL_POINTER_BUTTON_STATE_PRESSED)
    {
        seat->last_button_serial = serial;
        seat->press_device = device;
        seat->press_code = code;
        int sx = 0, sy = 0;
        struct comp_surface* hit = comp_surface_at(server, px, py, &sx, &sy);
        struct comp_surface* root = comp_surface_root(hit);
        if (!seat->button_grab)
        {
            comp_window_pressed(server, root);
        }
        if (root && hit == root && !seat->button_grab && root->role == COMP_ROLE_TOPLEVEL)
        {
            uint32_t edges = 0;
            switch (comp_window_frame_part(root, sx, sy, &edges))
            {
                case COMP_FRAME_CLOSE:
                    comp_xdg_close(root);
                    return;
                case COMP_FRAME_MINIMIZE:
                    comp_window_minimize(root);
                    return;
                case COMP_FRAME_TITLE:
                    comp_window_grab_begin(server, root, COMP_GRAB_MOVE, 0);
                    return;
                case COMP_FRAME_RESIZE:
                    comp_window_grab_begin(server, root, COMP_GRAB_RESIZE, edges);
                    return;
                case COMP_FRAME_NONE:
                    break;
            }
        }
        focus = seat->pointer_focus;
        if (focus)
        {
            seat->buttons_sent[code - COMP_BTN_MISC] = 1;
            ++seat->button_grab;
        }
    }
    else
    {
        if (!seat->buttons_sent[code - COMP_BTN_MISC])
        {
            return;
        }
        seat->buttons_sent[code - COMP_BTN_MISC] = 0;
        --seat->button_grab;
    }
    comp_seat_send_button(server, serial, time_ms, code, state);
    if (state == WL_POINTER_BUTTON_STATE_RELEASED && !seat->button_grab)
    {
        cancel_buttons(seat);
        comp_seat_pointer_update(server, time_ms); /* what the drag ended over */
    }
}

static wl_fixed_t clamp_fixed(int64_t value, uint32_t limit)
{
    if (value < 0)
    {
        return 0;
    }
    wl_fixed_t maximum = wl_fixed_from_int((int)limit - 1);
    return value > maximum ? maximum : value;
}

/* Moves the pointer to an output position. */
static void pointer_move(struct comp_server* server, wl_fixed_t x, wl_fixed_t y, uint32_t time_ms)
{
    struct comp_seat* seat = &server->seat;
    x = clamp_fixed(x, server->width);
    y = clamp_fixed(y, server->height);
    if (x == seat->pointer_x && y == seat->pointer_y)
    {
        return;
    }
    if (!seat->cursor_hidden
        && (wl_fixed_to_int(x) != wl_fixed_to_int(seat->pointer_x)
            || wl_fixed_to_int(y) != wl_fixed_to_int(seat->pointer_y)))
    {
        server->cursor_changed = 1;
        comp_schedule_repaint(server);
    }
    seat->pointer_x = x;
    seat->pointer_y = y;
    if (seat->grab != COMP_GRAB_NONE)
    {
        comp_window_grab_motion(server);
    }
    else
    {
        comp_seat_pointer_update(server, time_ms);
    }
}

void comp_seat_resize(struct comp_server* server, uint32_t old_width, uint32_t old_height)
{
    struct comp_seat* seat = &server->seat;
    seat->pointer_x = clamp_fixed((int64_t)seat->pointer_x * server->width / old_width, server->width);
    seat->pointer_y = clamp_fixed((int64_t)seat->pointer_y * server->height / old_height, server->height);
    comp_seat_pointer_update(server, comp_now_ms());
}

void comp_seat_send_axis(struct comp_server* server, uint32_t time_ms, uint32_t axis, wl_fixed_t value)
{
    struct comp_seat* seat = &server->seat;
    if (!seat->pointer_focus || seat->grab != COMP_GRAB_NONE)
    {
        return;
    }
    struct wl_resource* pointer;
    wl_resource_for_each(pointer, &seat->pointers)
    {
        if (same_client(pointer, seat->pointer_focus))
        {
            wl_pointer_send_axis(pointer, time_ms, axis, value);
            pointer_send_frame(pointer);
        }
    }
}

/* Apply keys and pointer state only after the whole report survived. */
static void input_frame(struct comp_server* server, unsigned device, uint32_t time_ms)
{
    struct comp_seat* seat = &server->seat;
    struct comp_input_frame* pending = &seat->pending[device];
    const struct comp_pointer_frame frame = pending->pointer;
    for (unsigned i = 0; i < pending->keys; ++i)
    {
        uint32_t code = pending->key[i].code;
        int32_t value = pending->key[i].value;
        if (value == 1)
        {
            seat->keyboards_seen |= (uint8_t)(1u << device);
        }
        comp_seat_key(server, device, time_ms, code, value);
    }
    memset(pending, 0, sizeof(*pending));
    if (frame.has_abs[0] || frame.has_abs[1] || frame.dx || frame.dy)
    {
        pointer_move(
            server,
            comp_relative(
                frame.has_abs[0] ? comp_abs_scale(&server->device_axes[device][0], frame.abs[0], server->width)
                                 : seat->pointer_x,
                frame.dx
            ),
            comp_relative(
                frame.has_abs[1] ? comp_abs_scale(&server->device_axes[device][1], frame.abs[1], server->height)
                                 : seat->pointer_y,
                frame.dy
            ),
            time_ms
        );
    }
    for (unsigned index = 0; index < frame.buttons; ++index)
    {
        if (comp_pressed_change(&seat->pressed, device, frame.button[index].code, frame.button[index].value))
        {
            pointer_button(server, device, time_ms, frame.button[index].code, frame.button[index].value);
        }
    }
    if (frame.wheel)
    {
        /* One wheel detent scrolls ten units. */
        comp_seat_send_axis(server, time_ms, WL_POINTER_AXIS_VERTICAL_SCROLL, comp_wheel(frame.wheel));
    }
}

void comp_seat_input(
    struct comp_server* server,
    unsigned device,
    uint32_t type,
    uint32_t code,
    int32_t value,
    uint64_t timestamp_ns
)
{
    if (device >= COMP_MAX_DEVICES)
    {
        return;
    }
    struct comp_seat* seat = &server->seat;
    struct comp_input_frame* report = &seat->pending[device];
    struct comp_pointer_frame* pending = &report->pointer;
    const uint8_t mask = (uint8_t)(1u << device);
    const int end = type == COMP_EV_SYN && code == COMP_SYN_REPORT;
    if (!server->lease_presented || timestamp_ns <= seat->input_after)
    {
        *report = (struct comp_input_frame){0};
        seat->unsynced |= mask;
    }
    if (end)
    {
        seat->partial &= (uint8_t)~mask;
    }
    if (seat->unsynced & mask)
    {
        if (end)
        {
            seat->unsynced &= (uint8_t)~mask;
        }
        return;
    }
    if (end)
    {
        input_frame(server, device, (uint32_t)(timestamp_ns / 1000000u));
        return;
    }
    seat->partial |= mask;
    if (type == COMP_EV_KEY && (code < COMP_BTN_MISC || code >= 0x160u))
    {
        if (report->keys == sizeof(report->key) / sizeof(report->key[0]))
        {
            comp_seat_input_lost(server, device, 0, 0);
            return;
        }
        report->key[report->keys].code = code;
        report->key[report->keys++].value = value;
        return;
    }
    if (type == COMP_EV_KEY)
    {
        /* A digitizer's contact is the primary button; its tool codes (pen,
         * finger) say what is near and press nothing. */
        if (code == COMP_BTN_TOUCH)
        {
            code = COMP_BTN_LEFT;
        }
        else if (code >= COMP_BTN_DIGI && code < COMP_BTN_WHEEL)
        {
            return;
        }
        if (!comp_frame_button(pending, code, value))
        {
            comp_seat_input_lost(server, device, 0, 0);
        }
    }
    else if (type == COMP_EV_REL)
    {
        if (code == COMP_REL_X)
        {
            pending->dx = comp_saturate((int64_t)pending->dx + value);
        }
        else if (code == COMP_REL_Y)
        {
            pending->dy = comp_saturate((int64_t)pending->dy + value);
        }
        else if (code == COMP_REL_WHEEL)
        {
            pending->wheel = comp_saturate((int64_t)pending->wheel + value);
        }
    }
    else if (type == COMP_EV_ABS && code <= COMP_ABS_Y)
    {
        const struct comp_abs_axis* axis = &server->device_axes[device][code];
        if (axis->minimum >= axis->maximum)
        {
            return; /* no known range: the position means nothing */
        }
        pending->abs[code] = value;
        pending->has_abs[code] = 1;
    }
}

/* Objects */

static void pointer_set_cursor(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t serial,
    struct wl_resource* surface_resource,
    int32_t hotspot_x,
    int32_t hotspot_y
)
{
    (void)serial;
    struct comp_server* server = wl_resource_get_user_data(resource);
    struct comp_seat* seat = &server->seat;
#ifdef OK_WAYLAND_BRIDGE
    if (serial != seat->enter_serial)
    {
        return;
    }
#endif
    /* Only the client with the pointer focus sets the cursor. */
    if (!seat->pointer_focus || wl_resource_get_client(seat->pointer_focus->resource) != client)
    {
        return;
    }
    struct comp_surface* surface = surface_resource ? comp_surface_from_resource(surface_resource) : NULL;
    if (surface && comp_surface_set_role(surface, COMP_ROLE_CURSOR, resource, WL_POINTER_ERROR_ROLE) != 0)
    {
        return;
    }
    seat->cursor_surface = surface;
    seat->cursor_hidden = surface == NULL;
    seat->cursor_hotspot_x = hotspot_x;
    seat->cursor_hotspot_y = hotspot_y;
    comp_cursor_changed(server);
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

static void seat_get_pointer(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_server* server = wl_resource_get_user_data(resource);
    struct wl_resource* pointer =
        wl_resource_create(client, &wl_pointer_interface, wl_resource_get_version(resource), id);
    if (!pointer)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(pointer, &pointer_implementation, server, unlink_resource);
    wl_list_insert(&server->seat.pointers, wl_resource_get_link(pointer));
    struct comp_seat* seat = &server->seat;
    if (seat->pointer_focus && same_client(pointer, seat->pointer_focus))
    {
        uint32_t serial = next_serial(server);
#ifdef OK_WAYLAND_BRIDGE
        seat->enter_serial = serial;
#endif
        wl_pointer_send_enter(
            pointer,
            serial,
            seat->pointer_focus->resource,
#ifdef OK_WAYLAND_BRIDGE
            seat->pointer_x - wl_fixed_from_int(seat->pointer_focus->hit_x),
            seat->pointer_y - wl_fixed_from_int(seat->pointer_focus->hit_y)
#else
            seat->pointer_x - wl_fixed_from_int(seat->pointer_focus->x),
            seat->pointer_y - wl_fixed_from_int(seat->pointer_focus->y)
#endif
        );
        pointer_send_frame(pointer);
    }
}

static void seat_get_keyboard(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_server* server = wl_resource_get_user_data(resource);
    struct wl_resource* keyboard =
        wl_resource_create(client, &wl_keyboard_interface, wl_resource_get_version(resource), id);
    if (!keyboard)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(keyboard, &keyboard_implementation, server, unlink_resource);
    wl_list_insert(&server->seat.keyboards, wl_resource_get_link(keyboard));
    send_keymap(server, keyboard);
    if (wl_resource_get_version(keyboard) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
    {
        wl_keyboard_send_repeat_info(keyboard, server->seat.repeat_rate, server->seat.repeat_delay);
    }
    if (server->seat.keyboard_focus && same_client(keyboard, server->seat.keyboard_focus))
    {
        keyboard_send_enter(keyboard, server, server->seat.keyboard_focus);
    }
}

static void seat_get_touch(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct wl_resource* touch = wl_resource_create(client, &wl_touch_interface, wl_resource_get_version(resource), id);
    if (!touch)
    {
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

static void bind_seat(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &wl_seat_interface, version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    data = comp_session_of(client)->server;
#endif
    wl_resource_set_implementation(resource, &seat_implementation, data, NULL);
    wl_seat_send_capabilities(resource, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    if (version >= WL_SEAT_NAME_SINCE_VERSION)
    {
        wl_seat_send_name(resource, "seat0");
    }
}

int comp_seat_init(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    wl_list_init(&seat->keyboards);
    wl_list_init(&seat->pointers);
    seat->pointer_x = wl_fixed_from_int((int)server->width / 2);
    seat->pointer_y = wl_fixed_from_int((int)server->height / 2);
    return wl_global_create(server->display, &wl_seat_interface, 5, server, bind_seat) ? 0 : -1;
}
