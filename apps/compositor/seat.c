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
 * starts at the output's centre and is clamped to it. A click
 * focuses and raises a toplevel and dismisses popups it misses. A server-side
 * frame's title bar moves its window, its bottom-right corner resizes it and
 * its close box sends xdg_toplevel.close. The cursor is the client's
 * wl_pointer.set_cursor surface over its windows, else the built-in arrow.
 * Touch is not routed.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

#include "compositor.h"
#include "xdg-shell-server-protocol.h"

/* The keymap: explicit components, no rules file (xkeyboard-config's rules
 * are generated at its install and not staged). */
static const char keymap_source[] = "xkb_keymap {\n"
                                    "  xkb_keycodes { include \"evdev+aliases(qwerty)\" };\n"
                                    "  xkb_types { include \"complete\" };\n"
                                    "  xkb_compat { include \"complete\" };\n"
                                    "  xkb_symbols { include \"pc+us+inet(evdev)\" };\n"
                                    "};\n";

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

static uint32_t bytes_digest(const char *data, size_t size)
{
    uint32_t hash = FRAME_DIGEST_INIT;
    for (size_t i = 0; i < size; ++i) {
        hash ^= (uint8_t)data[i];
        hash *= 0x01000193u;
    }
    return hash;
}

/* XKB */

int comp_seat_keymap_init(struct comp_server *server)
{
    struct comp_seat *seat = &server->seat;
    seat->xkb_context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES | XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    if (!seat->xkb_context) {
        comp_log("OK_COMPOSITOR fail=xkb-context errno=%d\n", errno);
        return -1;
    }
    if (!xkb_context_include_path_append(seat->xkb_context, server->xkb_root)) {
        struct stat info;
        int stat_errno = stat(server->xkb_root, &info) == 0 ? 0 : errno;
        int access_errno = eaccess(server->xkb_root, R_OK | X_OK) == 0 ? 0 : errno;
        comp_log("OK_COMPOSITOR fail=xkb-include-path errno=%d root=%s stat_errno=%d mode=0%o access_errno=%d\n",
                 errno, server->xkb_root, stat_errno, stat_errno ? 0 : (unsigned)info.st_mode, access_errno);
        return -1;
    }
    seat->xkb_keymap = xkb_keymap_new_from_string(seat->xkb_context, keymap_source, XKB_KEYMAP_FORMAT_TEXT_V1,
                                                  XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!seat->xkb_keymap) {
        comp_log("OK_COMPOSITOR fail=xkb-keymap root=%s\n", server->xkb_root);
        return -1;
    }
    seat->xkb_state = xkb_state_new(seat->xkb_keymap);
    seat->keymap_text = xkb_keymap_get_as_string(seat->xkb_keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!seat->xkb_state || !seat->keymap_text) {
        comp_log("OK_COMPOSITOR fail=xkb-state\n");
        return -1;
    }
    seat->keymap_size = strlen(seat->keymap_text) + 1;
    seat->keymap_digest = bytes_digest(seat->keymap_text, seat->keymap_size);
    comp_log("OK_COMPOSITOR keymap=xkb_v1 size=%lu digest=0x%08x keys=%u root=%s layout=%s\n",
             (unsigned long)seat->keymap_size, seat->keymap_digest,
             xkb_keymap_max_keycode(seat->xkb_keymap) - xkb_keymap_min_keycode(seat->xkb_keymap) + 1,
             server->xkb_root, xkb_keymap_layout_get_name(seat->xkb_keymap, 0));
    return 0;
}

void comp_seat_keymap_fini(struct comp_server *server)
{
    struct comp_seat *seat = &server->seat;
    free(seat->keymap_text);
    xkb_state_unref(seat->xkb_state);
    xkb_keymap_unref(seat->xkb_keymap);
    xkb_context_unref(seat->xkb_context);
}

/* One memfd per keyboard with the keymap text: ftruncate, map, copy. */
static void send_keymap(struct comp_server *server, struct wl_resource *keyboard)
{
    struct comp_seat *seat = &server->seat;
    int fd = memfd_create("wl-keymap", MFD_CLOEXEC);
    if (fd < 0)
        return;
    if (!seat->keymap_text) {
        wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, fd, 0);
        close(fd);
        return;
    }
    void *map = MAP_FAILED;
    if (ftruncate(fd, (off_t)seat->keymap_size) == 0)
        map = mmap(NULL, seat->keymap_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        comp_log("OK_COMPOSITOR fail=keymap-memfd errno=%d\n", errno);
        close(fd);
        return;
    }
    memcpy(map, seat->keymap_text, seat->keymap_size);
    munmap(map, seat->keymap_size);
    wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)seat->keymap_size);
    close(fd);
}

static void send_modifiers(struct comp_server *server, struct wl_resource *keyboard, uint32_t serial)
{
    struct comp_seat *seat = &server->seat;
    wl_keyboard_send_modifiers(keyboard, serial, seat->depressed, seat->latched, seat->locked, seat->group);
}

static void keyboard_send_enter(struct wl_resource *keyboard, struct comp_server *server, struct comp_surface *surface)
{
    struct wl_array keys;
    wl_array_init(&keys);
    uint32_t serial = next_serial(server);
    wl_keyboard_send_enter(keyboard, serial, surface->resource, &keys);
    wl_array_release(&keys);
    send_modifiers(server, keyboard, serial);
}

void comp_seat_focus_keyboard(struct comp_server *server, struct comp_surface *surface)
{
    struct comp_seat *seat = &server->seat;
    if (seat->keyboard_focus == surface)
        return;
    struct wl_resource *keyboard;
    struct comp_surface *previous = seat->keyboard_focus;
    if (previous) {
        uint32_t serial = next_serial(server);
        wl_resource_for_each(keyboard, &seat->keyboards)
        {
            if (same_client(keyboard, previous))
                wl_keyboard_send_leave(keyboard, serial, previous->resource);
        }
    }
    seat->keyboard_focus = surface;
    if (previous)
        comp_xdg_set_activated(previous, 0);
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

/* Pointer */

static void pointer_send_frame(struct wl_resource *pointer)
{
    if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION)
        wl_pointer_send_frame(pointer);
}

static void cursor_reset(struct comp_server *server)
{
    struct comp_seat *seat = &server->seat;
    if (!seat->cursor_surface && !seat->cursor_hidden)
        return;
    seat->cursor_surface = NULL;
    seat->cursor_hidden = 0;
    comp_cursor_changed(server);
}

void comp_seat_pointer_update(struct comp_server *server, uint32_t time_ms)
{
    struct comp_seat *seat = &server->seat;
    if (seat->grab != COMP_GRAB_NONE)
        return;
    int sx = 0, sy = 0;
    struct comp_surface *under = comp_surface_at(server, wl_fixed_to_int(seat->pointer_x),
                                                 wl_fixed_to_int(seat->pointer_y), &sx, &sy);
    /* A server-side frame is the compositor's: no client focus there. */
    if (under && (sx < 0 || sy < 0 || sx >= under->width || sy >= under->height))
        under = NULL;
    wl_fixed_t lx = seat->pointer_x - wl_fixed_from_int(under ? under->x : 0);
    wl_fixed_t ly = seat->pointer_y - wl_fixed_from_int(under ? under->y : 0);
    struct wl_resource *pointer;
    if (under != seat->pointer_focus) {
        struct comp_surface *previous = seat->pointer_focus;
        if (previous) {
            uint32_t serial = next_serial(server);
            wl_resource_for_each(pointer, &seat->pointers)
            {
                if (same_client(pointer, previous)) {
                    wl_pointer_send_leave(pointer, serial, previous->resource);
                    pointer_send_frame(pointer);
                }
            }
        }
        seat->pointer_focus = under;
        if (!under || !previous ||
            wl_resource_get_client(under->resource) != wl_resource_get_client(previous->resource))
            cursor_reset(server);
        if (under) {
            uint32_t serial = next_serial(server);
            wl_resource_for_each(pointer, &seat->pointers)
            {
                if (same_client(pointer, under)) {
                    wl_pointer_send_enter(pointer, serial, under->resource, lx, ly);
                    pointer_send_frame(pointer);
                }
            }
            comp_log("OK_COMPOSITOR focus=pointer surface=%u x=%d y=%d\n", under->id, wl_fixed_to_int(lx),
                     wl_fixed_to_int(ly));
        }
        return;
    }
    if (!under)
        return;
    wl_resource_for_each(pointer, &seat->pointers)
    {
        if (same_client(pointer, under)) {
            wl_pointer_send_motion(pointer, time_ms, lx, ly);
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
    if (seat->grab_surface == surface) {
        seat->grab = COMP_GRAB_NONE;
        seat->grab_surface = NULL;
    }
    if (seat->cursor_surface == surface) {
        seat->cursor_surface = NULL;
        comp_cursor_changed(server);
    }
}

void comp_seat_begin_grab(struct comp_server *server, struct comp_surface *surface, enum comp_grab grab)
{
    struct comp_seat *seat = &server->seat;
    if (!surface || surface->role != COMP_ROLE_TOPLEVEL || !surface->mapped)
        return;
    seat->grab = grab;
    seat->grab_surface = surface;
    seat->grab_pointer_x = seat->pointer_x;
    seat->grab_pointer_y = seat->pointer_y;
    seat->grab_x = surface->x;
    seat->grab_y = surface->y;
    seat->grab_width = surface->width;
    seat->grab_height = surface->height;
    comp_log("OK_COMPOSITOR grab=%s surface=%u x=%d y=%d\n", grab == COMP_GRAB_MOVE ? "move" : "resize", surface->id,
             wl_fixed_to_int(seat->pointer_x), wl_fixed_to_int(seat->pointer_y));
    /* The client loses the pointer while the compositor drives the window. */
    if (seat->pointer_focus) {
        struct wl_resource *pointer;
        uint32_t serial = next_serial(server);
        wl_resource_for_each(pointer, &seat->pointers)
        {
            if (same_client(pointer, seat->pointer_focus)) {
                wl_pointer_send_leave(pointer, serial, seat->pointer_focus->resource);
                pointer_send_frame(pointer);
            }
        }
        seat->pointer_focus = NULL;
    }
    cursor_reset(server);
}

static void move_window(struct comp_surface *surface, int x, int y);

static void grab_motion(struct comp_server *server)
{
    struct comp_seat *seat = &server->seat;
    struct comp_surface *surface = seat->grab_surface;
    int dx = wl_fixed_to_int(seat->pointer_x - seat->grab_pointer_x);
    int dy = wl_fixed_to_int(seat->pointer_y - seat->grab_pointer_y);
    if (seat->grab == COMP_GRAB_MOVE) {
        move_window(surface, seat->grab_x + dx, seat->grab_y + dy);
    } else if (seat->grab == COMP_GRAB_RESIZE) {
        int width = seat->grab_width + dx, height = seat->grab_height + dy;
        if (width < 64)
            width = 64;
        if (height < 48)
            height = 48;
        if (surface->xdg && (width != surface->xdg->configure_width || height != surface->xdg->configure_height))
            comp_xdg_request_size(surface, width, height, 1);
    }
}

static void end_grab(struct comp_server *server, uint32_t time_ms)
{
    struct comp_seat *seat = &server->seat;
    struct comp_surface *surface = seat->grab_surface;
    enum comp_grab grab = seat->grab;
    seat->grab = COMP_GRAB_NONE;
    seat->grab_surface = NULL;
    if (surface && grab == COMP_GRAB_MOVE)
        comp_log("OK_COMPOSITOR toplevel=moved surface=%u x=%d y=%d\n", surface->id, surface->x, surface->y);
    if (surface && grab == COMP_GRAB_RESIZE && surface->xdg) {
        int width = surface->xdg->configure_width ? surface->xdg->configure_width : surface->width;
        int height = surface->xdg->configure_height ? surface->xdg->configure_height : surface->height;
        comp_xdg_request_size(surface, width, height, 0);
        comp_log("OK_COMPOSITOR toplevel=resize-requested surface=%u width=%d height=%d\n", surface->id, width,
                 height);
    }
    comp_seat_pointer_update(server, time_ms);
}

/* Moves a toplevel, its subsurfaces and its popups. */
static void move_window(struct comp_surface *surface, int x, int y)
{
    struct comp_server *server = surface->server;
    if (x == surface->x && y == surface->y)
        return;
    int dx = x - surface->x, dy = y - surface->y;
    comp_damage_window(surface);
    surface->x = x;
    surface->y = y;
    struct comp_surface *popup;
    wl_list_for_each(popup, &server->stack, stack_link)
    {
        if (popup->role == COMP_ROLE_POPUP && popup->xdg && popup->xdg->parent == surface) {
            comp_damage_window(popup);
            popup->x += dx;
            popup->y += dy;
        }
    }
    comp_surface_reposition(surface);
    comp_damage_window(surface);
    wl_list_for_each(popup, &server->stack, stack_link)
    {
        if (popup->role == COMP_ROLE_POPUP && popup->xdg && popup->xdg->parent == surface)
            comp_damage_window(popup);
    }
}

static void keyboard_key(struct comp_server *server, uint32_t time_ms, uint32_t code, int32_t value)
{
    struct comp_seat *seat = &server->seat;
    if (value == 2)
        return; /* clients repeat keys themselves (wl_keyboard.repeat_info) */
    uint32_t state = value ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
    int modifiers_changed = 0;
    if (seat->xkb_state) {
        xkb_state_update_key(seat->xkb_state, code + 8, value ? XKB_KEY_DOWN : XKB_KEY_UP);
        uint32_t depressed = xkb_state_serialize_mods(seat->xkb_state, XKB_STATE_MODS_DEPRESSED);
        uint32_t latched = xkb_state_serialize_mods(seat->xkb_state, XKB_STATE_MODS_LATCHED);
        uint32_t locked = xkb_state_serialize_mods(seat->xkb_state, XKB_STATE_MODS_LOCKED);
        uint32_t group = xkb_state_serialize_layout(seat->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
        modifiers_changed = depressed != seat->depressed || latched != seat->latched || locked != seat->locked ||
                            group != seat->group;
        seat->depressed = depressed;
        seat->latched = latched;
        seat->locked = locked;
        seat->group = group;
    }
    xkb_keysym_t sym = seat->xkb_state ? xkb_state_key_get_one_sym(seat->xkb_state, code + 8) : 0;
    comp_log("OK_COMPOSITOR input=key code=%u state=%u focus=%u sym=0x%x mods=0x%x\n", code, state,
             seat->keyboard_focus ? seat->keyboard_focus->id : 0, (unsigned)sym, seat->depressed);
    if (!seat->keyboard_focus)
        return;
    uint32_t serial = next_serial(server);
    struct wl_resource *keyboard;
    wl_resource_for_each(keyboard, &seat->keyboards)
    {
        if (!same_client(keyboard, seat->keyboard_focus))
            continue;
        wl_keyboard_send_key(keyboard, serial, time_ms, code, state);
        if (modifiers_changed)
            send_modifiers(server, keyboard, serial);
    }
}

/* What a press on a server-side frame does at local (sx, sy) of its content. */
enum frame_part { FRAME_NONE, FRAME_TITLE, FRAME_CLOSE, FRAME_RESIZE };

static enum frame_part frame_part(struct comp_surface *root, int sx, int sy)
{
    if (!root->xdg || !root->xdg->ssd || root->role != COMP_ROLE_TOPLEVEL)
        return FRAME_NONE;
    if (sx >= 0 && sy >= 0 && sx < root->width && sy < root->height)
        return FRAME_NONE;
    if (sy < 0 && sy >= -COMP_TITLE_HEIGHT && sx >= 0 && sx < root->width) {
        if (sx >= root->width - 18 && sx < root->width - 6 && sy >= -COMP_TITLE_HEIGHT + 6 &&
            sy < -COMP_TITLE_HEIGHT + 18)
            return FRAME_CLOSE;
        return FRAME_TITLE;
    }
    if (sx >= root->width - 16 && sy >= root->height - 16)
        return FRAME_RESIZE;
    return FRAME_NONE;
}

static void pointer_button(struct comp_server *server, uint32_t time_ms, uint32_t code, int32_t value)
{
    struct comp_seat *seat = &server->seat;
    if (value == 2)
        return;
    uint32_t state = value ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED;
    int px = wl_fixed_to_int(seat->pointer_x), py = wl_fixed_to_int(seat->pointer_y);
    if (state == WL_POINTER_BUTTON_STATE_PRESSED)
        ++seat->buttons_down;
    else if (seat->buttons_down)
        --seat->buttons_down;
    if (seat->grab != COMP_GRAB_NONE) {
        comp_log("OK_COMPOSITOR input=button code=%u state=%u focus=0 x=%d y=%d grab=1\n", code, state, px, py);
        if (state == WL_POINTER_BUTTON_STATE_RELEASED && !seat->buttons_down)
            end_grab(server, time_ms);
        return;
    }
    struct comp_surface *focus = seat->pointer_focus;
    comp_log("OK_COMPOSITOR input=button code=%u state=%u focus=%u x=%d y=%d\n", code, state, focus ? focus->id : 0,
             px, py);
    uint32_t serial = next_serial(server);
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        seat->last_button_serial = serial;
        int sx = 0, sy = 0;
        struct comp_surface *hit = comp_surface_at(server, px, py, &sx, &sy);
        struct comp_surface *root = comp_surface_root(hit);
        if (!root || root->role != COMP_ROLE_POPUP)
            comp_xdg_dismiss_popups(server, NULL);
        if (root && root->role == COMP_ROLE_TOPLEVEL) {
            comp_raise(root);
            comp_seat_focus_keyboard(server, root);
            if (hit == root) {
                enum frame_part part = frame_part(root, sx, sy);
                if (part == FRAME_CLOSE && root->xdg && root->xdg->toplevel) {
                    xdg_toplevel_send_close(root->xdg->toplevel);
                    return;
                }
                if (part == FRAME_TITLE) {
                    comp_seat_begin_grab(server, root, COMP_GRAB_MOVE);
                    return;
                }
                if (part == FRAME_RESIZE) {
                    comp_seat_begin_grab(server, root, COMP_GRAB_RESIZE);
                    return;
                }
            }
        }
        focus = seat->pointer_focus;
    }
    if (!focus)
        return;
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

/* Moves the pointer to an output position. */
static void pointer_move(struct comp_server *server, wl_fixed_t x, wl_fixed_t y, uint32_t time_ms)
{
    struct comp_seat *seat = &server->seat;
    x = clamp_fixed(x, server->width);
    y = clamp_fixed(y, server->height);
    if (x == seat->pointer_x && y == seat->pointer_y)
        return;
    seat->pointer_x = x;
    seat->pointer_y = y;
    server->cursor_changed = 1;
    comp_schedule_repaint(server);
    if (seat->grab != COMP_GRAB_NONE)
        grab_motion(server);
    else
        comp_seat_pointer_update(server, time_ms);
}

static void pointer_wheel(struct comp_server *server, uint32_t time_ms, int32_t detents)
{
    struct comp_seat *seat = &server->seat;
    if (!seat->pointer_focus || seat->grab != COMP_GRAB_NONE)
        return;
    struct wl_resource *pointer;
    wl_resource_for_each(pointer, &seat->pointers)
    {
        if (same_client(pointer, seat->pointer_focus)) {
            /* One wheel detent scrolls ten units, as libinput's default. */
            wl_pointer_send_axis(pointer, time_ms, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(-10 * detents));
            pointer_send_frame(pointer);
        }
    }
}

/* Applies a device's frame: position, relative motion, buttons, wheel. */
static void pointer_frame(struct comp_server *server, struct comp_pointer_frame *pending, uint32_t time_ms)
{
    struct comp_seat *seat = &server->seat;
    const struct comp_pointer_frame frame = *pending;
    memset(pending, 0, sizeof(*pending));
    if (frame.has_abs[0] || frame.has_abs[1] || frame.dx || frame.dy)
        pointer_move(server, (frame.has_abs[0] ? frame.abs[0] : seat->pointer_x) + wl_fixed_from_int(frame.dx),
                     (frame.has_abs[1] ? frame.abs[1] : seat->pointer_y) + wl_fixed_from_int(frame.dy), time_ms);
    for (unsigned index = 0; index < frame.buttons; ++index)
        pointer_button(server, time_ms, frame.button[index].code, frame.button[index].value);
    if (frame.wheel)
        pointer_wheel(server, time_ms, frame.wheel);
}

void comp_seat_input(struct comp_server *server, unsigned device, uint32_t type, uint32_t code, int32_t value,
                     uint64_t timestamp_ns)
{
    if (device >= COMP_MAX_DEVICES)
        return;
    struct comp_pointer_frame *pending = &server->seat.pending[device];
    uint32_t time_ms = (uint32_t)(timestamp_ns / 1000000u);
    if (type == COMP_EV_KEY) {
        if (code < COMP_BTN_MISC || code >= 0x160u) {
            keyboard_key(server, time_ms, code, value);
            return;
        }
        /* A digitizer's contact is the primary button; its tool codes (pen,
         * finger) say what is near and press nothing. */
        if (code == COMP_BTN_TOUCH)
            code = COMP_BTN_LEFT;
        else if (code >= COMP_BTN_DIGI && code < COMP_BTN_WHEEL)
            return;
        if (!comp_frame_button(pending, code, value)) {
            pointer_frame(server, pending, time_ms);
            comp_frame_button(pending, code, value);
        }
    } else if (type == COMP_EV_REL) {
        if (code == COMP_REL_X)
            pending->dx += value;
        else if (code == COMP_REL_Y)
            pending->dy += value;
        else if (code == COMP_REL_WHEEL)
            pending->wheel += value;
    } else if (type == COMP_EV_ABS && code <= COMP_ABS_Y) {
        const struct comp_abs_axis *axis = &server->device_axes[device][code];
        if (axis->minimum >= axis->maximum)
            return; /* no known range: the position means nothing */
        pending->abs[code] = comp_abs_scale(axis, value, code == COMP_ABS_X ? server->width : server->height);
        pending->has_abs[code] = 1;
    } else if (type == COMP_EV_SYN && code == COMP_SYN_REPORT) {
        pointer_frame(server, pending, time_ms);
    }
}

/* Objects */

static void pointer_set_cursor(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
                               struct wl_resource *surface_resource, int32_t hotspot_x, int32_t hotspot_y)
{
    (void)serial;
    struct comp_server *server = wl_resource_get_user_data(resource);
    struct comp_seat *seat = &server->seat;
    /* Only the client with the pointer focus sets the cursor. */
    if (!seat->pointer_focus || wl_resource_get_client(seat->pointer_focus->resource) != client)
        return;
    struct comp_surface *surface = surface_resource ? comp_surface_from_resource(surface_resource) : NULL;
    if (surface && comp_surface_set_role(surface, COMP_ROLE_CURSOR, resource, WL_POINTER_ERROR_ROLE) != 0)
        return;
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
                              seat->pointer_x - wl_fixed_from_int(seat->pointer_focus->x),
                              seat->pointer_y - wl_fixed_from_int(seat->pointer_focus->y));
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
    send_keymap(server, keyboard);
    if (wl_resource_get_version(keyboard) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
        wl_keyboard_send_repeat_info(keyboard, server->seat.repeat_rate, server->seat.repeat_delay);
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
