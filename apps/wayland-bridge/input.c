/* The kernel has already chosen a window. Only its children need a hit test. */
#include "../../lib/gui/native/desktop_keys.h"
#include "bridge.h"
#include "text_input.h"
#include "xdg-shell-server-protocol.h"

#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon.h>

struct bridge_hit
{
    struct wl_list link;
    struct comp_surface* target;
    gui_rect box;
    int count;
    pixman_box32_t input[];
};

static size_t hit_size(int count)
{
    return sizeof(struct bridge_hit) + count * sizeof(pixman_box32_t);
}

void bridge_clear_hits(struct bridge_window* window)
{
    struct bridge_hit *hit, *next;
    wl_list_for_each_safe(hit, next, &window->hits, link)
    {
        if (hit->target)
        {
            hit->target->hit = NULL;
        }
        wl_list_remove(&hit->link);
        bridge_refund(peer_of(window->root->server), hit_size(hit->count));
        free(hit);
    }
}

struct comp_surface* comp_surface_at(struct comp_server* server, int x, int y, int* sx, int* sy)
{
    struct comp_surface* root = peer_of(server)->pointer_root;
    if (!root || !root->xdg || !root->xdg->native.window)
    {
        return NULL;
    }
    struct bridge_window* window = root->xdg->native.window;
    int px = x - window->accepted_x, py = y - window->accepted_y;
    if (px < 0 || py < 0 || px >= window->picture.native.displayed_width
        || py >= window->picture.native.displayed_height)
    {
        return NULL;
    }
    struct bridge_hit* hit;
    wl_list_for_each_reverse(hit, &window->hits, link)
    {
        *sx = x - hit->box.x;
        *sy = y - hit->box.y;
        if (*sx < 0 || *sy < 0 || *sx >= hit->box.width || *sy >= hit->box.height)
        {
            continue;
        }
        for (int i = 0; i < hit->count; ++i)
        {
            const pixman_box32_t* r = &hit->input[i];
            if (*sx >= r->x1 && *sy >= r->y1 && *sx < r->x2 && *sy < r->y2)
            {
                /* A vanished target still occludes the parent. */
                return hit->target;
            }
        }
    }
    return NULL;
}

static void capture(struct bridge_window* window, struct comp_surface* surface)
{
    struct comp_subsurface* sub;
    wl_list_for_each(sub, &surface->children, link) if (!sub->above && sub->surface->mapped)
        capture(window, sub->surface);
    int count;
    const pixman_box32_t* boxes = pixman_region32_rectangles(&surface->input, &count);
    struct bridge_peer* peer = peer_of(surface->server);
    if (!bridge_reserve(peer, hit_size(count)))
    {
        wl_client_post_implementation_error(peer->client, "too much input region storage");
        bridge_fail(peer);
        return;
    }
    struct bridge_hit* hit = malloc(hit_size(count));
    if (!hit)
    {
        bridge_refund(peer, hit_size(count));
        wl_resource_post_no_memory(surface->resource);
        bridge_fail(peer);
        return;
    }
    hit->target = surface;
    hit->box = (gui_rect){surface->x, surface->y, surface->width, surface->height};
    hit->count = count;
    memcpy(hit->input, boxes, count * sizeof(*boxes));
    surface->hit = hit;
    surface->hit_x = surface->x;
    surface->hit_y = surface->y;
    wl_list_insert(window->hits.prev, &hit->link);
    wl_list_for_each(sub, &surface->children, link) if (sub->above && sub->surface->mapped)
        capture(window, sub->surface);
}

void bridge_accepted(struct bridge_window* window, uint32_t now)
{
    struct comp_surface* root = window->root;
    struct bridge_peer* peer = peer_of(root->server);
    bridge_clear_hits(window);
    capture(window, root);
    int dx = window->picture.x - window->accepted_x, dy = window->picture.y - window->accepted_y;
    window->accepted_x = window->picture.x;
    window->accepted_y = window->picture.y;
    if (peer->pointer_root == root)
    {
        peer->server.seat.pointer_x += wl_fixed_from_int(dx);
        peer->server.seat.pointer_y += wl_fixed_from_int(dy);
        comp_seat_pointer_update(&peer->server, now);
    }
}

void comp_cursor_changed(struct comp_server* server)
{
    struct bridge_peer* peer = peer_of(server);
    struct comp_surface* root = peer->pointer_root;
    if (!root || !root->xdg || !root->xdg->native.window)
    {
        return;
    }
    struct ok_window_set set = {
        .size = sizeof(set),
        .fields = OK_WINDOW_SET_CURSOR,
        .window = root->xdg->native.window->picture.native.window,
        .cursor =
            server->seat.pointer_focus && server->seat.cursor_hidden ? OK_WINDOW_CURSOR_HIDDEN : OK_WINDOW_CURSOR_ARROW
    };
    ioctl(peer->fd, OK_WINDOW_IOC_SET_WINDOW, &set);
}

static void release_pointer(struct bridge_peer* peer)
{
    comp_seat_release_pointer(&peer->server);
    peer->server.seat.buttons_down = 0;
    peer->server.seat.last_button_serial = 0;
    memset(peer->buttons, 0, sizeof(peer->buttons));
    comp_cursor_changed(&peer->server);
    peer->pointer_root = NULL;
}

void bridge_forget(struct comp_surface* surface)
{
    if (surface->hit)
    {
        surface->hit->target = NULL;
        surface->hit = NULL;
    }
    struct bridge_peer* peer = peer_of(surface->server);
    struct comp_seat* seat = &peer->server.seat;
    if (peer->pointer_root == surface || seat->pointer_focus == surface)
    {
        if (surface->destroying && seat->pointer_focus == surface)
        {
            seat->pointer_focus = NULL;
        }
        if (peer->button)
        {
            peer->press = 0;
        }
        release_pointer(peer);
    }
    if (peer->server.seat.keyboard_focus == surface && !surface->destroying)
    {
        comp_seat_focus_keyboard(surface->server, NULL);
    }
}

void comp_window_grab_begin(
    struct comp_server* server,
    struct comp_surface* surface,
    enum comp_grab grab,
    uint32_t edges
)
{
    struct bridge_peer* peer = peer_of(server);
    if (peer->pointer_root != surface || !peer->button || peer->serial != server->seat.last_button_serial)
    {
        return;
    }
    struct ok_window_action act = {
        .size = sizeof(act),
        .window = surface->xdg->native.window->picture.native.window,
        .serial = peer->press,
        .action = grab == COMP_GRAB_MOVE ? OK_WINDOW_ACTION_MOVE : OK_WINDOW_ACTION_RESIZE
    };
    if (edges & XDG_TOPLEVEL_RESIZE_EDGE_LEFT)
    {
        act.edges |= OK_WINDOW_EDGE_LEFT;
    }
    if (edges & XDG_TOPLEVEL_RESIZE_EDGE_RIGHT)
    {
        act.edges |= OK_WINDOW_EDGE_RIGHT;
    }
    if (edges & XDG_TOPLEVEL_RESIZE_EDGE_TOP)
    {
        act.edges |= OK_WINDOW_EDGE_TOP;
    }
    if (edges & XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM)
    {
        act.edges |= OK_WINDOW_EDGE_BOTTOM;
    }
    if (!ioctl(peer->fd, OK_WINDOW_IOC_ACT, &act))
    {
        release_pointer(peer);
    }
}

static int modifiers(struct comp_seat* seat, uint32_t mask)
{
    static const char* const names[] = {
        XKB_MOD_NAME_SHIFT,
        XKB_MOD_NAME_CTRL,
        XKB_MOD_NAME_ALT,
        XKB_MOD_NAME_LOGO,
        XKB_MOD_NAME_CAPS,
        XKB_MOD_NAME_NUM,
        XKB_MOD_NAME_ALT
    };
    uint32_t down = 0, locked = 0;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
    {
        unsigned flag = 1u << i;
        if (mask & flag)
        {
            unsigned index = xkb_keymap_mod_get_index(seat->xkb_keymap, names[i]);
            if (index < 32)
            {
                if (flag & (OK_WINDOW_MODIFIER_CAPS_LOCK | OK_WINDOW_MODIFIER_NUM_LOCK))
                {
                    locked |= 1u << index;
                }
                else
                {
                    down |= 1u << index;
                }
            }
        }
    }
    int changed = seat->depressed != down || seat->locked != locked;
    seat->depressed = down;
    seat->locked = locked;
    return changed;
}

static void point(struct bridge_peer* peer, struct comp_surface* root, int x, int y, uint32_t ms)
{
    if (peer->pointer_root != root)
    {
        if (peer->pointer_root)
        {
            release_pointer(peer);
        }
        peer->pointer_root = root;
    }
    struct bridge_window* window = root->xdg->native.window;
    struct comp_seat* seat = &peer->server.seat;
    seat->pointer_x = wl_fixed_from_int(x + window->accepted_x);
    seat->pointer_y = wl_fixed_from_int(y + window->accepted_y);
    comp_seat_pointer_update(&peer->server, ms);
}

static void button(struct bridge_peer* peer, const struct ok_window_event* event)
{
    struct comp_seat* seat = &peer->server.seat;
    unsigned code = event->values[0];
    int pressed = event->values[1];
    if (wl_list_empty(&seat->pointers))
    {
        if (pressed)
        {
            peer->press = 0;
        }
        release_pointer(peer);
        return;
    }
    if (!seat->pointer_focus || !!peer->buttons[code] == pressed)
    {
        return;
    }
    uint32_t serial = wl_display_next_serial(peer->server.display);
    if (pressed)
    {
        peer->buttons[code] = event->serial;
        seat->last_button_serial = serial;
        ++seat->buttons_down;
        peer->press = event->serial;
        peer->serial = serial;
        peer->button = 1;
    }
    else
    {
        peer->buttons[code] = 0;
        --seat->buttons_down;
    }
    seat->button_grab = seat->buttons_down != 0;
    comp_seat_send_button(&peer->server, serial, event->milliseconds, code, pressed);
    if (!seat->button_grab)
    {
        comp_seat_pointer_update(&peer->server, event->milliseconds);
    }
}

static wl_fixed_t wheel(int64_t steps)
{
    return wl_fixed_from_int((int)(steps > 800000 ? 800000 : steps < -800000 ? -800000 : steps) * 10);
}

static int modifier_key(int code)
{
    switch (code)
    {
        case 29:
        case 97:
        case 42:
        case 54:
        case 56:
        case 100:
        case 125:
        case 126:
        case 58:
        case 69:
            return 1;
        default:
            return 0;
    }
}

static void tile(struct bridge_peer* peer, struct comp_surface* root, int action)
{
    struct bridge_window* window = root->xdg->native.window;
    if (action == GUI_SC_MAXIMIZE || (action == GUI_SC_RESTORE && (!window->saved_width || root->xdg->maximized)))
    {
        comp_window_set_maximized(root, action == GUI_SC_MAXIMIZE);
        return;
    }
    struct ok_window_set original = window->attributes;
    original.fields = OK_WINDOW_SET_LIMITS;
    struct ok_window_set set = original;
    int width = window->saved_width, height = window->saved_height;
    if (action != GUI_SC_RESTORE)
    {
        struct ok_window_output output = {.size = sizeof(output)};
        if (ioctl(peer->fd, OK_WINDOW_IOC_GET_OUTPUT, &output) || !gui_tile_size(&output, action, &width, &height))
        {
            return;
        }
        if (width < (int)set.minimum_width || height < (int)set.minimum_height
            || (set.maximum_width && width > (int)set.maximum_width)
            || (set.maximum_height && height > (int)set.maximum_height))
        {
            return;
        }
    }
    set.fields |= OK_WINDOW_SET_STATE;
    set.state = 0;
    set.minimum_width = set.maximum_width = width;
    set.minimum_height = set.maximum_height = height;
    if (!ioctl(peer->fd, OK_WINDOW_IOC_SET_WINDOW, &set))
    {
        if (action == GUI_SC_RESTORE)
        {
            window->saved_width = 0;
        }
        else if (!window->saved_width)
        {
            window->saved_width = window->picture.native.width;
            window->saved_height = window->picture.native.height;
        }
        ioctl(peer->fd, OK_WINDOW_IOC_SET_WINDOW, &original);
    }
}

static int desktop_key(struct bridge_peer* peer, struct comp_surface* root, const struct ok_window_event* event)
{
    if (!root->xdg || !root->xdg->toplevel || !root->xdg->native.window)
    {
        return 0;
    }
    if (event->flags & OK_WINDOW_RELEASE_CANCELLED)
    {
        gui_cancel_shortcuts(&peer->shortcuts, &peer->switch_key);
        return 0;
    }
    gui_key key =
        {.code = event->values[0], .pressed = event->values[1], .mods = gui_window_modifiers(event->modifiers)};
    int action = gui_desktop_key(&peer->shortcuts, &peer->switch_key, &key);
    if (action < 0)
    {
        return 0;
    }
    if (action == GUI_SC_CLOSE)
    {
        comp_xdg_close(root);
    }
    else
    {
        if (action >= GUI_SC_LEFT_HALF && action <= GUI_SC_BOTTOM_RIGHT)
        {
            tile(peer, root, action);
        }
        gui_forward_key(action, peer->switch_key);
    }
    /* Always pair any modifier already passed to the Wayland seat. */
    return key.pressed;
}

void bridge_input(struct bridge_peer* peer, struct comp_surface* root, const struct ok_window_event* event)
{
    struct comp_server* server = &peer->server;
    struct comp_seat* seat = &server->seat;
    const int32_t* v = event->values;
    uint32_t ms = event->milliseconds;
    if (event->type == OK_WINDOW_EVENT_FOCUS || event->type == OK_WINDOW_EVENT_SYNC_LOST)
    {
        gui_cancel_shortcuts(&peer->shortcuts, &peer->switch_key);
        if (root && (event->type == OK_WINDOW_EVENT_SYNC_LOST || v[0]))
        {
            gui_shortcuts_load(&peer->shortcuts);
        }
    }
    if (event->type == OK_WINDOW_EVENT_KEY || event->type == OK_WINDOW_EVENT_BUTTON)
    {
        unsigned code = v[0];
        uint32_t* serials = event->type == OK_WINDOW_EVENT_KEY ? peer->keys : peer->buttons;
        if (code >= 768 || !event->serial || (!v[1] && serials[code] != event->serial))
        {
            return;
        }
    }
    if ((event->type == OK_WINDOW_EVENT_BUTTON || event->type == OK_WINDOW_EVENT_WHEEL
         || (event->type == OK_WINDOW_EVENT_KEY && !modifier_key(v[0]) && peer->keyboard_root == root))
        && modifiers(seat, event->modifiers))
    {
        comp_seat_sync_modifiers(server);
    }
    switch (event->type)
    {
        case OK_WINDOW_EVENT_SYNC_LOST:
            memset(peer->keys, 0, sizeof(peer->keys));
            release_pointer(peer);
            peer->press = 0;
            comp_seat_focus_keyboard(server, NULL);
            modifiers(seat, event->modifiers);
            peer->keyboard_root = root;
            comp_seat_focus_keyboard(server, root && peer->grab ? peer->grab : root);
            break;
        case OK_WINDOW_EVENT_FOCUS:
            memset(peer->keys, 0, sizeof(peer->keys));
            modifiers(seat, event->modifiers);
            peer->keyboard_root = v[0] ? root : NULL;
            comp_seat_focus_keyboard(server, v[0] ? (peer->grab ? peer->grab : root) : NULL);
            break;
        case OK_WINDOW_EVENT_KEY:
            if (root && peer->keyboard_root == root && seat->keyboard_focus
                && (unsigned)v[0] < sizeof(seat->keys_sent) * 8)
            {
                if (desktop_key(peer, root, event))
                {
                    break;
                }
                peer->keys[v[0]] = v[1] ? event->serial : 0;
                comp_seat_virtual_key(server, ms, v[0], v[1]);
                if (v[1])
                {
                    peer->press = wl_list_empty(&seat->keyboards) ? 0 : event->serial;
                    peer->serial = wl_display_get_serial(server->display);
                    peer->button = 0;
                }
                if (modifiers(seat, event->modifiers))
                {
                    comp_seat_sync_modifiers(server);
                }
            }
            break;
        case OK_WINDOW_EVENT_POINTER:
            if (v[2] || (peer->pointer_root == root && seat->button_grab))
            {
                point(peer, root, v[0], v[1], ms);
            }
            else if (peer->pointer_root == root)
            {
                release_pointer(peer);
            }
            break;
        case OK_WINDOW_EVENT_BUTTON:
            if (!root)
            {
                break;
            }
            if (!v[1] && (event->flags & OK_WINDOW_RELEASE_CANCELLED))
            {
                /* A leave ends the client's grab without a click. */
                if (peer->pointer_root == root)
                {
                    if (peer->button)
                    {
                        peer->press = 0;
                    }
                    release_pointer(peer);
                }
                break;
            }
            point(peer, root, v[2], v[3], ms);
            button(peer, event);
            if (!seat->button_grab && gui_native_cancelled_release(&root->xdg->native.window->picture.native, event))
            {
                if (peer->button)
                {
                    peer->press = 0;
                }
                release_pointer(peer);
            }
            break;
        case OK_WINDOW_EVENT_WHEEL:
            point(peer, root, v[2], v[3], ms);
            if (v[0])
            {
                comp_seat_send_axis(server, ms, WL_POINTER_AXIS_VERTICAL_SCROLL, wheel(-(int64_t)v[0]));
            }
            if (v[1])
            {
                comp_seat_send_axis(server, ms, WL_POINTER_AXIS_HORIZONTAL_SCROLL, wheel(v[1]));
            }
            break;
    }
}
