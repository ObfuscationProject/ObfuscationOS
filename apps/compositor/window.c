/*
 * Windows: mapping, placement, stacking and hit testing of toplevels, popups
 * and layer surfaces, the keyboard focus policy, the server-side frame's
 * geometry and parts, minimizing and maximizing, and interactive move and
 * resize.
 *
 * Every list here belongs to a session (comp_session): what one session's
 * windows do never touches another's, and only the shown session is hit by
 * the pointer or given the keyboard.
 */
#define _GNU_SOURCE
#include "compositor.h"
#include "ok-shell-v1-server-protocol.h"
#include "text_input.h"
#include "xdg-shell-server-protocol.h"

/* Geometry */

static int framed(const struct comp_surface* surface)
{
    return surface->role == COMP_ROLE_TOPLEVEL && surface->xdg && surface->xdg->ssd;
}

void comp_window_box(struct comp_surface* surface, int box[4])
{
    box[0] = surface->x;
    box[1] = surface->y;
    box[2] = surface->width;
    box[3] = surface->height;
    if (framed(surface))
    {
        box[0] -= COMP_BORDER;
        box[1] -= COMP_TITLE_HEIGHT;
        box[2] += 2 * COMP_BORDER;
        box[3] += COMP_TITLE_HEIGHT + COMP_BORDER;
    }
}

int comp_window_shadow(struct comp_surface* surface)
{
    return surface->role == COMP_ROLE_TOPLEVEL && surface->xdg && !surface->xdg->maximized
           && (surface->xdg->ssd || (surface->image && pixman_image_get_format(surface->image) == PIXMAN_x8r8g8b8));
}

void comp_damage_window(struct comp_surface* surface)
{
    if (!comp_surface_visible(surface))
    {
        return;
    }
    int box[4];
    comp_window_box(surface, box);
    /* A frame or a shadow may appear or go with this change: its room is always included. */
    int shadow = surface->role == COMP_ROLE_TOPLEVEL ? COMP_SHADOW : 0;
    comp_damage_rect(surface->server, box[0], box[1], box[2] + shadow, box[3] + shadow);
    comp_surface_damage_tree(surface);
}

/* The content rectangle a maximized toplevel gets. */
static void maximized_rect(struct comp_surface* surface, int rect[4])
{
    const int* usable = surface->session->usable;
    const int frame = framed(surface);
    rect[0] = usable[0] + (frame ? COMP_BORDER : 0);
    rect[1] = usable[1] + (frame ? COMP_TITLE_HEIGHT : 0);
    rect[2] = usable[2] - (frame ? 2 * COMP_BORDER : 0);
    rect[3] = usable[3] - (frame ? COMP_TITLE_HEIGHT + COMP_BORDER : 0);
}

/* A new toplevel opens with its content centred on the usable area, its
 * title bar inside it. In a user session one that would hide another exactly
 * goes a step down and right. */
static void place_toplevel(struct comp_surface* surface)
{
    struct comp_session* session = surface->session;
    const int* usable = session->usable;
    if (surface->xdg && surface->xdg->maximized)
    {
        int rect[4];
        maximized_rect(surface, rect);
        surface->x = rect[0];
        surface->y = rect[1];
        return;
    }
    surface->x = usable[0] + (usable[2] - surface->width) / 2;
    surface->y = usable[1] + (usable[3] - surface->height) / 2;
    const int top = usable[1] + (framed(surface) ? COMP_TITLE_HEIGHT : 0);
    if (session->kind == COMP_SESSION_USER)
    {
        struct comp_surface* other;
        for (int step = 0; step < 8; ++step)
        {
            int hidden = 0;
            wl_list_for_each(other, &session->stack, stack_link)
            {
                if (other->role == COMP_ROLE_TOPLEVEL && other != surface && other->x == surface->x
                    && other->y == surface->y)
                {
                    hidden = 1;
                }
            }
            if (!hidden || surface->x + surface->width + 24 > usable[0] + usable[2]
                || surface->y + surface->height + 24 > usable[1] + usable[3])
            {
                break;
            }
            surface->x += 24;
            surface->y += 24;
        }
    }
    if (surface->y < top)
    {
        surface->y = top;
    }
    if (surface->x < usable[0])
    {
        surface->x = usable[0];
    }
}

/* Moves a toplevel, its subsurfaces and its popups. */
void comp_window_move(struct comp_surface* surface, int x, int y)
{
    if (x == surface->x && y == surface->y)
    {
        return;
    }
    int dx = x - surface->x, dy = y - surface->y;
    struct comp_surface* popup;
    comp_damage_window(surface);
    surface->x = x;
    surface->y = y;
    comp_surface_reposition(surface);
    comp_damage_window(surface);
    wl_list_for_each(popup, &surface->session->stack, stack_link)
    {
        if (popup->role == COMP_ROLE_POPUP && popup->xdg && popup->xdg->parent == surface)
        {
            comp_damage_window(popup);
            popup->x += dx;
            popup->y += dy;
            comp_surface_reposition(popup);
            comp_damage_window(popup);
        }
    }
    comp_input_popup_place(surface->session);
}

static void reachable(struct comp_surface* surface, int rect[4])
{
    const int* usable = surface->session->usable;
    const int top = usable[1] + (framed(surface) ? COMP_TITLE_HEIGHT : 0);
    const int last_x = usable[0] + usable[2] - rect[2];
    const int last_y = usable[1] + usable[3] - rect[3];
    if (rect[0] > last_x)
    {
        rect[0] = last_x;
    }
    if (rect[1] > last_y)
    {
        rect[1] = last_y;
    }
    if (rect[0] < usable[0])
    {
        rect[0] = usable[0];
    }
    if (rect[1] < top)
    {
        rect[1] = top;
    }
}

void comp_session_layout(struct comp_session* session)
{
    struct comp_server* server = session->server;
    int left = 0, top = 0, right = 0, bottom = 0;
    for (int index = 0; index < COMP_LAYERS; ++index)
    {
        struct comp_surface* surface;
        wl_list_for_each(surface, &session->layers[index], stack_link)
        {
            int zone = (int)surface->layer->current.zone;
            switch (zone ? comp_layer_zone_edge(&surface->layer->current) : 0)
            {
                case OK_LAYER_SURFACE_V1_ANCHOR_TOP:
                    top = zone > top ? zone : top;
                    break;
                case OK_LAYER_SURFACE_V1_ANCHOR_BOTTOM:
                    bottom = zone > bottom ? zone : bottom;
                    break;
                case OK_LAYER_SURFACE_V1_ANCHOR_LEFT:
                    left = zone > left ? zone : left;
                    break;
                case OK_LAYER_SURFACE_V1_ANCHOR_RIGHT:
                    right = zone > right ? zone : right;
                    break;
                default:
                    break;
            }
        }
    }
    int usable[4] = {left, top, (int)server->width - left - right, (int)server->height - top - bottom};
    if (usable[2] < 64 || usable[3] < 64)
    {
        /* Zones that leave no room are not honoured. */
        usable[0] = usable[1] = 0;
        usable[2] = (int)server->width;
        usable[3] = (int)server->height;
    }
    int changed = 0;
    for (int i = 0; i < 4; ++i)
    {
        changed |= usable[i] != session->usable[i];
        session->usable[i] = usable[i];
    }
    if (!changed)
    {
        return;
    }
    comp_log("OK_COMPOSITOR usable=%d,%d,%dx%d session=%u\n", usable[0], usable[1], usable[2], usable[3], session->id);
    struct comp_surface* surface;
    wl_list_for_each(surface, &session->stack, stack_link)
    {
        if (surface->role != COMP_ROLE_TOPLEVEL)
        {
            continue;
        }
        if (surface->xdg->maximized)
        {
            int rect[4];
            maximized_rect(surface, rect);
            comp_xdg_place(surface, rect[2], rect[3], rect[0], rect[1]);
            continue;
        }
        int rect[4] = {surface->x, surface->y, surface->width, surface->height};
        reachable(surface, rect);
        if (surface->xdg->place_pending)
        {
            struct comp_xdg_surface* xdg = surface->xdg;
            int pending[4] = {xdg->place[0], xdg->place[1], xdg->configure_width, xdg->configure_height};
            reachable(surface, pending);
            xdg->place[0] = pending[0];
            xdg->place[1] = pending[1];
        }
        comp_window_move(surface, rect[0], rect[1]);
    }
}

/* Mapping and stacking */

static void focus_choose(struct comp_surface* surface)
{
    surface->session->focus = surface;
    comp_focus_update(surface->server);
}

void comp_surface_map(struct comp_surface* surface)
{
    struct comp_server* server = surface->server;
    struct comp_session* session = surface->session;
    if (surface->mapped)
    {
        return;
    }
    if (surface->role == COMP_ROLE_POPUP && surface->xdg->parent)
    {
        struct comp_surface* parent = surface->xdg->parent;
        surface->x = parent->x + surface->xdg->popup_x;
        surface->y = parent->y + surface->xdg->popup_y;
    }
    else if (surface->role == COMP_ROLE_LAYER)
    {
        comp_layer_place(surface);
    }
    else
    {
        place_toplevel(surface);
    }
    surface->mapped = 1;
    surface->content_changed = 1;
    struct wl_list* list = surface->role == COMP_ROLE_LAYER ? &session->layers[surface->layer->index] : &session->stack;
    wl_list_insert(list->prev, &surface->stack_link);
    comp_surface_reposition(surface);
    comp_surface_map_children(surface);
    comp_damage_window(surface);
    if (surface->role == COMP_ROLE_POPUP)
    {
        comp_trace(
            "OK_COMPOSITOR popup=mapped surface=%u parent=%u x=%d y=%d width=%d height=%d abs_x=%d abs_y=%d\n",
            surface->id,
            surface->xdg->parent ? surface->xdg->parent->id : 0,
            surface->xdg->popup_x,
            surface->xdg->popup_y,
            surface->width,
            surface->height,
            surface->x,
            surface->y
        );
    }
    else if (surface->role == COMP_ROLE_LAYER)
    {
        comp_session_layout(session);
        comp_focus_update(server);
    }
    else
    {
        /* A title may name a document: it goes to the log only when tracing. */
        char title[64], app_id[64];
        comp_log(
            "OK_COMPOSITOR toplevel=mapped surface=%u title=%s app_id=%s x=%d y=%d width=%d height=%d "
            "decoration=%s\n",
            surface->id,
            comp_tracing ? comp_token(surface->xdg->title, title, sizeof(title)) : "-",
            comp_reports ? comp_token(surface->xdg->app_id, app_id, sizeof(app_id)) : "-",
            surface->x,
            surface->y,
            surface->width,
            surface->height,
            surface->xdg->ssd ? "server" : "client"
        );
        comp_shell_toplevel_mapped(surface);
        focus_choose(surface);
    }
    comp_session_surface_mapped(session);
    comp_seat_pointer_update(server, comp_now_ms());
}

void comp_surface_unmap(struct comp_surface* surface)
{
    struct comp_server* server = surface->server;
    struct comp_session* session = surface->session;
    if (!surface->mapped
        || (surface->role != COMP_ROLE_TOPLEVEL && surface->role != COMP_ROLE_POPUP
            && surface->role != COMP_ROLE_LAYER))
    {
        return;
    }
    comp_damage_window(surface);
    surface->mapped = 0;
    comp_surface_map_children(surface);
    wl_list_remove(&surface->stack_link);
    wl_list_init(&surface->stack_link);
    if (surface->role == COMP_ROLE_POPUP)
    {
        comp_trace("OK_COMPOSITOR popup=unmapped surface=%u\n", surface->id);
    }
    else
    {
        comp_log(
            "OK_COMPOSITOR %s=unmapped surface=%u\n",
            surface->role == COMP_ROLE_LAYER ? "layer" : "toplevel",
            surface->id
        );
    }
    if (surface->role == COMP_ROLE_TOPLEVEL)
    {
        comp_shell_toplevel_unmapped(surface);
    }
    if (session->focus == surface)
    {
        session->focus = NULL;
    }
    if (server->seat.grab_surface == surface)
    {
        server->seat.grab = COMP_GRAB_NONE;
        server->seat.grab_surface = NULL;
    }
    if (surface->destroying)
    {
        comp_seat_surface_gone(server, surface);
    }
    if (surface->role == COMP_ROLE_LAYER)
    {
        comp_session_layout(session);
    }
    comp_focus_update(server);
    comp_seat_pointer_update(server, comp_now_ms());
    comp_session_surface_unmapped(session);
}

void comp_raise(struct comp_surface* surface)
{
    struct wl_list* stack = &surface->session->stack;
    if (!surface->mapped || surface->role != COMP_ROLE_TOPLEVEL || stack->prev == &surface->stack_link)
    {
        return;
    }
    wl_list_remove(&surface->stack_link);
    wl_list_insert(stack->prev, &surface->stack_link);
    comp_damage_window(surface);
    /* Its popups stay above it, in their order. */
    struct comp_surface *popup, *next, *last = surface;
    wl_list_for_each_safe(popup, next, stack, stack_link)
    {
        if (popup == surface)
        {
            break;
        }
        if (popup->role == COMP_ROLE_POPUP && popup->xdg && popup->xdg->parent == surface)
        {
            wl_list_remove(&popup->stack_link);
            wl_list_insert(&last->stack_link, &popup->stack_link);
            comp_damage_window(popup);
            last = popup;
        }
    }
}

void comp_window_minimize(struct comp_surface* surface)
{
    struct comp_server* server = surface->server;
    if (!surface->mapped || !surface->xdg || !surface->xdg->toplevel || surface->xdg->minimized)
    {
        return;
    }
    if (server->seat.grab_surface == surface)
    {
        comp_window_grab_end(server, comp_now_ms());
    }
    comp_xdg_dismiss_popups(surface->session, surface);
    comp_damage_window(surface);
    surface->xdg->minimized = 1;
    if (surface->session->focus == surface)
    {
        surface->session->focus = NULL;
    }
    comp_log("OK_COMPOSITOR toplevel=minimized surface=%u\n", surface->id);
    comp_focus_update(server); /* first: the list never shows it active and minimized */
    comp_shell_toplevel_changed(surface);
    comp_seat_pointer_update(server, comp_now_ms());
}

void comp_window_activate(struct comp_surface* surface)
{
    if (!surface->mapped || !surface->xdg || !surface->xdg->toplevel)
    {
        return;
    }
    if (surface->xdg->minimized)
    {
        surface->xdg->minimized = 0;
        comp_damage_window(surface);
        comp_log("OK_COMPOSITOR toplevel=restored surface=%u\n", surface->id);
        comp_shell_toplevel_changed(surface);
    }
    comp_raise(surface);
    focus_choose(surface);
    comp_seat_pointer_update(surface->server, comp_now_ms());
}

void comp_window_set_maximized(struct comp_surface* surface, int maximized)
{
    struct comp_xdg_surface* xdg = surface->xdg;
    int rect[4];
    if (maximized)
    {
        if (!xdg->maximized && surface->mapped)
        {
            comp_damage_window(surface); /* the shadow goes before the resize arrives */
            xdg->restore[0] = surface->x;
            xdg->restore[1] = surface->y;
            xdg->restore[2] = surface->width;
            xdg->restore[3] = surface->height;
        }
        xdg->maximized = 1;
        maximized_rect(surface, rect);
    }
    else
    {
        if (!xdg->maximized)
        {
            comp_xdg_request_size(surface, xdg->configure_width, xdg->configure_height, 0);
            return;
        }
        if (surface->mapped)
        {
            comp_damage_window(surface);
        }
        xdg->maximized = 0;
        /* Without a size from before, the client chooses one. */
        rect[2] = xdg->restore[2];
        rect[3] = xdg->restore[3];
        rect[0] = rect[2] ? xdg->restore[0] : surface->x;
        rect[1] = rect[2] ? xdg->restore[1] : surface->y;
        if (rect[2])
        {
            reachable(surface, rect);
        }
    }
    comp_log(
        "OK_COMPOSITOR toplevel=%s surface=%u width=%d height=%d\n",
        maximized ? "maximized" : "unmaximized",
        surface->id,
        rect[2],
        rect[3]
    );
    comp_xdg_place(surface, rect[2], rect[3], rect[0], rect[1]);
}

/* Focus */

static struct comp_surface* focus_target(struct comp_session* session)
{
    struct comp_surface* surface;
    for (int index = COMP_LAYERS - 1; index >= 0; --index)
    {
        wl_list_for_each_reverse(surface, &session->layers[index], stack_link)
        {
            if (surface->layer->current.keyboard == OK_LAYER_SURFACE_V1_KEYBOARD_EXCLUSIVE)
            {
                return surface;
            }
        }
    }
    if (session->focus && session->focus->layer
        && session->focus->layer->current.keyboard == OK_LAYER_SURFACE_V1_KEYBOARD_NONE)
    {
        session->focus = NULL;
    }
    if (session->focus)
    {
        return session->focus;
    }
    wl_list_for_each_reverse(surface, &session->stack, stack_link)
    {
        if (surface->role == COMP_ROLE_TOPLEVEL && surface->xdg && !surface->xdg->minimized)
        {
            return surface;
        }
    }
    return NULL;
}

void comp_focus_update(struct comp_server* server)
{
    comp_seat_focus_keyboard(server, server->shown ? focus_target(server->shown) : NULL);
}

void comp_window_pressed(struct comp_server* server, struct comp_surface* root)
{
    if (!server->shown || (root && root->role == COMP_ROLE_INPUT_POPUP))
    {
        return; /* choosing a candidate changes nothing for the windows */
    }
    if (!root || root->role != COMP_ROLE_POPUP)
    {
        comp_xdg_dismiss_popups(server->shown, NULL);
    }
    comp_layer_dismiss(server, root);
    if (!root)
    {
        return;
    }
    if (root->role == COMP_ROLE_TOPLEVEL)
    {
        comp_raise(root);
        focus_choose(root);
    }
    else if (root->role == COMP_ROLE_LAYER && root->layer->current.keyboard != OK_LAYER_SURFACE_V1_KEYBOARD_NONE)
    {
        focus_choose(root);
    }
}

/* Hit testing */

static int contains(struct comp_surface* surface, int x, int y)
{
    return surface->mapped && surface->image && x >= surface->x && y >= surface->y && x < surface->x + surface->width
           && y < surface->y + surface->height;
}

/* Hit test of one tree: children above, the surface, children below. */
static struct comp_surface* tree_at(struct comp_surface* surface, int x, int y)
{
    struct comp_subsurface* sub;
    wl_list_for_each_reverse(sub, &surface->children, link)
    {
        if (!sub->above)
        {
            continue;
        }
        struct comp_surface* hit = tree_at(sub->surface, x, y);
        if (hit)
        {
            return hit;
        }
    }
    if (contains(surface, x, y))
    {
        return surface;
    }
    wl_list_for_each_reverse(sub, &surface->children, link)
    {
        if (sub->above)
        {
            continue;
        }
        struct comp_surface* hit = tree_at(sub->surface, x, y);
        if (hit)
        {
            return hit;
        }
    }
    return NULL;
}

static struct comp_surface* list_at(struct wl_list* list, int x, int y)
{
    struct comp_surface* root;
    wl_list_for_each_reverse(root, list, stack_link)
    {
        if (!comp_surface_visible(root))
        {
            continue;
        }
        struct comp_surface* hit = tree_at(root, x, y);
        if (hit)
        {
            return hit;
        }
        if (framed(root))
        {
            /* Its frame, and the room outside the border that resizes. */
            int box[4], margin = root->xdg->maximized ? 0 : COMP_RESIZE_MARGIN;
            comp_window_box(root, box);
            if (x >= box[0] - margin && y >= box[1] - margin && x < box[0] + box[2] + margin
                && y < box[1] + box[3] + margin)
            {
                return root;
            }
        }
    }
    return NULL;
}

struct comp_surface* comp_surface_at(struct comp_server* server, int x, int y, int* sx, int* sy)
{
    struct comp_session* session = server->shown;
    if (!session)
    {
        return NULL;
    }
    struct comp_surface* hit = list_at(&session->layers[COMP_LAYER_LOCK], x, y);
    if (!hit)
    {
        hit = list_at(&session->input_popups, x, y);
    }
    if (!hit)
    {
        hit = list_at(&session->layers[COMP_LAYER_OVERLAY], x, y);
    }
    if (!hit)
    {
        hit = list_at(&session->layers[COMP_LAYER_PANEL], x, y);
    }
    if (!hit)
    {
        hit = list_at(&session->stack, x, y);
    }
    if (!hit)
    {
        hit = list_at(&session->layers[COMP_LAYER_BACKGROUND], x, y);
    }
    if (hit)
    {
        *sx = x - hit->x;
        *sy = y - hit->y;
    }
    return hit;
}

/* The server-side frame */

int comp_frame_close_x(int width)
{
    return width - COMP_BORDER - 6 - OK_THEME_CLOSE_SIZE;
}

int comp_frame_minimize_x(int width)
{
    return comp_frame_close_x(width) - 8 - OK_THEME_CLOSE_SIZE;
}

int comp_frame_button_y(void)
{
    return OK_THEME_FOCUS_LINE + (COMP_TITLE_HEIGHT - OK_THEME_FOCUS_LINE - OK_THEME_CLOSE_SIZE) / 2;
}

enum comp_frame_part comp_window_frame_part(struct comp_surface* root, int sx, int sy, uint32_t* edges)
{
    if (!framed(root) || (sx >= 0 && sy >= 0 && sx < root->width && sy < root->height))
    {
        return COMP_FRAME_NONE;
    }
    const int width = root->width + 2 * COMP_BORDER, height = root->height + COMP_TITLE_HEIGHT + COMP_BORDER;
    const int x = sx + COMP_BORDER, y = sy + COMP_TITLE_HEIGHT; /* in the frame */
    const int button = comp_frame_button_y();
    if (y >= button && y < button + OK_THEME_CLOSE_SIZE)
    {
        if (x >= comp_frame_close_x(width) && x < comp_frame_close_x(width) + OK_THEME_CLOSE_SIZE)
        {
            return COMP_FRAME_CLOSE;
        }
        if (x >= comp_frame_minimize_x(width) && x < comp_frame_minimize_x(width) + OK_THEME_CLOSE_SIZE)
        {
            return COMP_FRAME_MINIMIZE;
        }
    }
    uint32_t found = 0;
    if (y < COMP_BORDER || y >= height - COMP_BORDER || x < COMP_BORDER || x >= width - COMP_BORDER)
    {
        const int corner = COMP_RESIZE_CORNER;
        found |=
            y < COMP_BORDER || (y < corner && y < COMP_TITLE_HEIGHT && (x < COMP_BORDER || x >= width - COMP_BORDER))
                ? XDG_TOPLEVEL_RESIZE_EDGE_TOP
            : y >= height - corner ? XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM
                                   : 0;
        found |= x < corner ? XDG_TOPLEVEL_RESIZE_EDGE_LEFT : x >= width - corner ? XDG_TOPLEVEL_RESIZE_EDGE_RIGHT : 0;
    }
    if (found && !root->xdg->maximized)
    {
        *edges = found;
        return COMP_FRAME_RESIZE;
    }
    return y < COMP_TITLE_HEIGHT ? COMP_FRAME_TITLE : COMP_FRAME_NONE;
}

/* Interactive move and resize */

void comp_window_grab_begin(
    struct comp_server* server,
    struct comp_surface* surface,
    enum comp_grab grab,
    uint32_t edges
)
{
    struct comp_seat* seat = &server->seat;
    if (!seat->last_button_serial || !comp_pressed_by(&seat->pressed, seat->press_device, seat->press_code) || !surface
        || surface->role != COMP_ROLE_TOPLEVEL || !surface->mapped || !comp_surface_visible(surface)
        || surface->xdg->maximized || (grab == COMP_GRAB_RESIZE && !edges))
    {
        return;
    }
    seat->grab = grab;
    seat->grab_surface = surface;
    seat->grab_edges = edges;
    seat->grab_device = seat->press_device;
    seat->grab_code = seat->press_code;
    seat->grab_pointer_x = seat->pointer_x;
    seat->grab_pointer_y = seat->pointer_y;
    seat->grab_x = surface->x;
    seat->grab_y = surface->y;
    seat->grab_width = surface->width;
    seat->grab_height = surface->height;
    if (grab == COMP_GRAB_RESIZE)
    {
        surface->xdg->resize_edges = edges;
        surface->xdg->resize_serial = 0;
    }
    comp_trace(
        "OK_COMPOSITOR grab=%s surface=%u x=%d y=%d\n",
        grab == COMP_GRAB_MOVE ? "move" : "resize",
        surface->id,
        wl_fixed_to_int(seat->pointer_x),
        wl_fixed_to_int(seat->pointer_y)
    );
    /* The client loses the pointer while the compositor drives the window. */
    comp_seat_release_pointer(server);
}

void comp_window_grab_motion(struct comp_server* server)
{
    struct comp_seat* seat = &server->seat;
    struct comp_surface* surface = seat->grab_surface;
    int dx = wl_fixed_to_int(seat->pointer_x - seat->grab_pointer_x);
    int dy = wl_fixed_to_int(seat->pointer_y - seat->grab_pointer_y);
    if (seat->grab == COMP_GRAB_MOVE)
    {
        /* The title bar stays below the panel. */
        const int top = surface->session->usable[1] + (framed(surface) ? COMP_TITLE_HEIGHT : 0);
        int y = seat->grab_y + dy;
        comp_window_move(surface, seat->grab_x + dx, y < top ? top : y);
    }
    else if (seat->grab == COMP_GRAB_RESIZE && surface->xdg)
    {
        const uint32_t edges = seat->grab_edges;
        int32_t width = seat->grab_width
                        + (edges & XDG_TOPLEVEL_RESIZE_EDGE_RIGHT  ? dx
                           : edges & XDG_TOPLEVEL_RESIZE_EDGE_LEFT ? -dx
                                                                   : 0);
        int32_t height = seat->grab_height
                         + (edges & XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM ? dy
                            : edges & XDG_TOPLEVEL_RESIZE_EDGE_TOP  ? -dy
                                                                    : 0);
        comp_xdg_clamp(surface->xdg, &width, &height);
        if (width != surface->xdg->configure_width || height != surface->xdg->configure_height)
        {
            comp_xdg_request_size(surface, width, height, 1);
        }
    }
}

void comp_window_grab_end(struct comp_server* server, uint32_t time_ms)
{
    struct comp_seat* seat = &server->seat;
    struct comp_surface* surface = seat->grab_surface;
    enum comp_grab grab = seat->grab;
    seat->grab = COMP_GRAB_NONE;
    seat->grab_surface = NULL;
    if (surface && grab == COMP_GRAB_MOVE)
    {
        comp_trace("OK_COMPOSITOR toplevel=moved surface=%u x=%d y=%d\n", surface->id, surface->x, surface->y);
    }
    if (surface && grab == COMP_GRAB_RESIZE && surface->xdg)
    {
        int width = surface->xdg->configure_width ? surface->xdg->configure_width : surface->width;
        int height = surface->xdg->configure_height ? surface->xdg->configure_height : surface->height;
        comp_xdg_request_size(surface, width, height, 0);
        surface->xdg->resize_serial = surface->xdg->last_configure;
        comp_trace(
            "OK_COMPOSITOR toplevel=resize-requested surface=%u width=%d height=%d\n",
            surface->id,
            width,
            height
        );
    }
    comp_seat_pointer_update(server, time_ms);
}
