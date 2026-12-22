/*
 * Windows: mapping, stacking and hit testing of toplevels and popups, the
 * server-side frame's geometry and parts, and interactive move and resize.
 */
#define _GNU_SOURCE
#include "compositor.h"
#include "xdg-shell-server-protocol.h"

/* Geometry */

void comp_window_box(struct comp_surface *surface, int box[4])
{
    box[0] = surface->x;
    box[1] = surface->y;
    box[2] = surface->width;
    box[3] = surface->height;
    if (surface->xdg && surface->xdg->ssd && surface->role == COMP_ROLE_TOPLEVEL) {
        box[0] -= COMP_BORDER;
        box[1] -= COMP_TITLE_HEIGHT + COMP_BORDER;
        box[2] += 2 * COMP_BORDER;
        box[3] += COMP_TITLE_HEIGHT + 2 * COMP_BORDER;
    }
}

void comp_damage_window(struct comp_surface *surface)
{
    int box[4];
    comp_window_box(surface, box);
    comp_damage_rect(surface->server, box[0], box[1], box[2], box[3]);
    comp_surface_damage_tree(surface);
}

/* Mapping and stacking of toplevels and popups */

void comp_surface_map(struct comp_surface *surface)
{
    struct comp_server *server = surface->server;
    if (surface->mapped)
        return;
    if (surface->role == COMP_ROLE_POPUP && surface->xdg && surface->xdg->parent) {
        struct comp_surface *parent = surface->xdg->parent;
        surface->x = parent->x + surface->xdg->popup_x;
        surface->y = parent->y + surface->xdg->popup_y;
    } else {
        /* Toplevels open with their content centred on the output. */
        surface->x = ((int)server->width - surface->width) / 2;
        surface->y = ((int)server->height - surface->height) / 2;
    }
    surface->mapped = 1;
    surface->content_changed = 1;
    wl_list_insert(server->stack.prev, &surface->stack_link);
    comp_surface_reposition(surface);
    comp_surface_map_children(surface);
    comp_damage_window(surface);
    if (surface->role == COMP_ROLE_POPUP) {
        comp_log("OK_COMPOSITOR popup=mapped surface=%u parent=%u x=%d y=%d width=%d height=%d abs_x=%d abs_y=%d\n",
                 surface->id, surface->xdg && surface->xdg->parent ? surface->xdg->parent->id : 0,
                 surface->xdg ? surface->xdg->popup_x : 0, surface->xdg ? surface->xdg->popup_y : 0, surface->width,
                 surface->height, surface->x, surface->y);
    } else {
        comp_log("OK_COMPOSITOR toplevel=mapped surface=%u title=%s app_id=%s x=%d y=%d width=%d height=%d "
                 "decoration=%s\n",
                 surface->id, surface->xdg && surface->xdg->title[0] ? surface->xdg->title : "-",
                 surface->xdg && surface->xdg->app_id[0] ? surface->xdg->app_id : "-", surface->x, surface->y,
                 surface->width, surface->height, surface->xdg && surface->xdg->ssd ? "server" : "client");
        comp_seat_focus_keyboard(server, surface);
    }
    comp_seat_pointer_update(server, comp_now_ms());
}

void comp_surface_unmap(struct comp_surface *surface)
{
    struct comp_server *server = surface->server;
    if (!surface->mapped || (surface->role != COMP_ROLE_TOPLEVEL && surface->role != COMP_ROLE_POPUP))
        return;
    comp_damage_window(surface);
    surface->mapped = 0;
    comp_surface_map_children(surface);
    wl_list_remove(&surface->stack_link);
    wl_list_init(&surface->stack_link);
    comp_log("OK_COMPOSITOR %s=unmapped surface=%u\n", surface->role == COMP_ROLE_POPUP ? "popup" : "toplevel",
             surface->id);
    comp_seat_surface_gone(server, surface);
    if (surface->role == COMP_ROLE_TOPLEVEL && !server->seat.keyboard_focus) {
        struct comp_surface *top;
        wl_list_for_each_reverse(top, &server->stack, stack_link)
        {
            if (top->role == COMP_ROLE_TOPLEVEL) {
                comp_seat_focus_keyboard(server, top);
                break;
            }
        }
    }
    comp_seat_pointer_update(server, comp_now_ms());
}

void comp_raise(struct comp_surface *surface)
{
    struct comp_server *server = surface->server;
    if (!surface->mapped || server->stack.prev == &surface->stack_link)
        return;
    wl_list_remove(&surface->stack_link);
    wl_list_insert(server->stack.prev, &surface->stack_link);
    comp_damage_window(surface);
}

static int contains(struct comp_surface *surface, int x, int y)
{
    return surface->mapped && surface->image && x >= surface->x && y >= surface->y &&
           x < surface->x + surface->width && y < surface->y + surface->height;
}

/* Hit test of one tree: children above, the surface, children below. */
static struct comp_surface *tree_at(struct comp_surface *surface, int x, int y)
{
    struct comp_subsurface *sub;
    wl_list_for_each_reverse(sub, &surface->children, link)
    {
        if (!sub->above)
            continue;
        struct comp_surface *hit = tree_at(sub->surface, x, y);
        if (hit)
            return hit;
    }
    if (contains(surface, x, y))
        return surface;
    wl_list_for_each_reverse(sub, &surface->children, link)
    {
        if (sub->above)
            continue;
        struct comp_surface *hit = tree_at(sub->surface, x, y);
        if (hit)
            return hit;
    }
    return NULL;
}

struct comp_surface *comp_surface_at(struct comp_server *server, int x, int y, int *sx, int *sy)
{
    struct comp_surface *root;
    wl_list_for_each_reverse(root, &server->stack, stack_link)
    {
        struct comp_surface *hit = tree_at(root, x, y);
        if (!hit) {
            int box[4];
            comp_window_box(root, box);
            if (x >= box[0] && y >= box[1] && x < box[0] + box[2] && y < box[1] + box[3])
                hit = root; /* its server-side frame */
        }
        if (hit) {
            *sx = x - hit->x;
            *sy = y - hit->y;
            return hit;
        }
    }
    return NULL;
}

/* The server-side frame */

/* What a press on a server-side frame does at local (sx, sy) of its content. */
enum comp_frame_part comp_window_frame_part(struct comp_surface *root, int sx, int sy)
{
    if (!root->xdg || !root->xdg->ssd || root->role != COMP_ROLE_TOPLEVEL)
        return COMP_FRAME_NONE;
    if (sx >= 0 && sy >= 0 && sx < root->width && sy < root->height)
        return COMP_FRAME_NONE;
    if (sy < 0 && sy >= -COMP_TITLE_HEIGHT && sx >= 0 && sx < root->width) {
        if (sx >= root->width - 18 && sx < root->width - 6 && sy >= -COMP_TITLE_HEIGHT + 6 &&
            sy < -COMP_TITLE_HEIGHT + 18)
            return COMP_FRAME_CLOSE;
        return COMP_FRAME_TITLE;
    }
    if (sx >= root->width - 16 && sy >= root->height - 16)
        return COMP_FRAME_RESIZE;
    return COMP_FRAME_NONE;
}

/* Interactive move and resize */

void comp_window_grab_begin(struct comp_server *server, struct comp_surface *surface, enum comp_grab grab)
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
    comp_seat_release_pointer(server);
}

static void move_window(struct comp_surface *surface, int x, int y);

void comp_window_grab_motion(struct comp_server *server)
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

void comp_window_grab_end(struct comp_server *server, uint32_t time_ms)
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
