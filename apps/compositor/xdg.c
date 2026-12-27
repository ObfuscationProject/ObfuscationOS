/*
 * xdg-shell, version 1 (xdg_wm_base, xdg_surface, xdg_toplevel, xdg_popup,
 * xdg_positioner) and xdg-decoration (zxdg_decoration_manager_v1).
 *
 * Placement, stacking, focus and the interactive grabs are window.c's.
 * set_maximized gives the usable area (the output without the exclusive
 * zones), set_minimized hides the toplevel until the task list activates it.
 * Fullscreen is refused as the protocol allows: the request is answered with
 * a configure without the state. Popups are placed by their positioner relative to the
 * parent's origin (anchor, gravity and offset; constraint adjustment slides
 * them back onto the output) and dismissed by a click outside the client's
 * windows. A toplevel with a zxdg_toplevel_decoration_v1 gets server-side
 * decorations unless it asks for client-side ones; without the object the
 * client decorates itself.
 */
#define _GNU_SOURCE
#include "compositor.h"
#ifdef OK_WAYLAND_BRIDGE
#include <ok/uapi/window.h>
#endif
#include "xdg-decoration-unstable-v1-server-protocol.h"
#include "xdg-shell-server-protocol.h"

#include <stdlib.h>
#include <string.h>

static void destroy_resource(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

/* A client's string, bounded, as UTF-8 without control characters: the shell
 * draws it. Bytes that are not UTF-8 become '?'. */
static void copy_text(char* destination, size_t capacity, const char* source)
{
    size_t used = 0;
    const unsigned char* at = (const unsigned char*)source;
    while (*at)
    {
        size_t length = *at < 0x80                  ? 1
                        : *at >= 0xc2 && *at < 0xe0 ? 2
                        : *at >= 0xe0 && *at < 0xf0 ? 3
                        : *at >= 0xf0 && *at < 0xf5 ? 4
                                                    : 0;
        for (size_t index = 1; index < length; ++index)
        {
            if ((at[index] & 0xc0) != 0x80)
            {
                length = 0;
            }
        }
        if ((*at == 0xe0 && at[1] < 0xa0) || (*at == 0xed && at[1] >= 0xa0) || (*at == 0xf0 && at[1] < 0x90)
            || (*at == 0xf4 && at[1] >= 0x90))
        {
            length = 0; /* overlong, a surrogate, beyond U+10FFFF */
        }
        if (used + (length ? length : 1) >= capacity)
        {
            break;
        }
        if (length == 0)
        {
            destination[used++] = '?';
            ++at;
        }
        else if (*at < 0x20 || *at == 0x7f || (*at == 0xc2 && at[1] < 0xa0))
        {
            destination[used++] = ' ';
            at += length;
        }
        else
        {
            for (; length; --length)
            {
                destination[used++] = (char)*at++;
            }
        }
    }
    destination[used] = '\0';
}

const char* comp_token(const char* text, char* out, size_t capacity)
{
    size_t index = 0;
    for (; text[index] && index + 1 < capacity; ++index)
    {
        out[index] = text[index] > ' ' && text[index] < 0x7f ? text[index] : '_';
    }
    out[index] = '\0';
    return index ? out : "-";
}

static void add_state(struct wl_array* states, uint32_t value)
{
    uint32_t* state = wl_array_add(states, sizeof(uint32_t));
    if (state)
    {
        *state = value;
    }
}

static void send_configure(struct comp_xdg_surface* xdg)
{
    if (xdg->toplevel)
    {
        struct wl_array states;
        wl_array_init(&states);
        if (xdg->activated)
        {
            add_state(&states, XDG_TOPLEVEL_STATE_ACTIVATED);
        }
        if (xdg->resizing)
        {
            add_state(&states, XDG_TOPLEVEL_STATE_RESIZING);
        }
        if (xdg->maximized)
        {
            add_state(&states, XDG_TOPLEVEL_STATE_MAXIMIZED);
        }
        xdg_toplevel_send_configure(xdg->toplevel, xdg->configure_width, xdg->configure_height, &states);
        wl_array_release(&states);
        if (xdg->decoration)
        {
            zxdg_toplevel_decoration_v1_send_configure(
                xdg->decoration,
                xdg->ssd ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE : ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
            );
        }
    }
    else if (xdg->popup)
    {
        xdg_popup_send_configure(xdg->popup, xdg->popup_x, xdg->popup_y, xdg->positioner.width, xdg->positioner.height);
    }
    xdg->last_configure = wl_display_next_serial(xdg->surface->server->display);
#ifdef OK_WAYLAND_BRIDGE
    bridge_configure(xdg);
#endif
    xdg_surface_send_configure(xdg->resource, xdg->last_configure);
    xdg->configured_once = 1;
}

/* xdg_toplevel */

static struct comp_xdg_surface* toplevel_xdg(struct wl_resource* resource)
{
    return wl_resource_get_user_data(resource);
}

static void toplevel_set_title(struct wl_client* client, struct wl_resource* resource, const char* title)
{
    (void)client;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (!xdg)
    {
        return;
    }
    copy_text(xdg->title, sizeof(xdg->title), title);
    comp_title_changed(xdg);
    if (xdg->ssd)
    {
        comp_damage_window(xdg->surface);
    }
    comp_shell_toplevel_changed(xdg->surface);
}

static void toplevel_set_app_id(struct wl_client* client, struct wl_resource* resource, const char* app_id)
{
    (void)client;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (!xdg)
    {
        return;
    }
    copy_text(xdg->app_id, sizeof(xdg->app_id), app_id);
    comp_shell_toplevel_changed(xdg->surface);
}

static void toplevel_set_parent(struct wl_client* client, struct wl_resource* resource, struct wl_resource* parent)
{
    (void)client, (void)resource, (void)parent;
}

static void toplevel_show_window_menu(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* seat,
    uint32_t serial,
    int32_t x,
    int32_t y
)
{
    (void)client, (void)resource, (void)seat, (void)serial, (void)x, (void)y;
}

/* move and resize are honoured while a button of the seat is down and the
 * serial is that press's (the implicit grab the request continues). */
static int grab_allowed(struct comp_xdg_surface* xdg, uint32_t serial)
{
    if (!xdg || !xdg->surface || !xdg->surface->mapped)
    {
        return 0;
    }
    struct comp_seat* seat = &xdg->surface->server->seat;
    return seat->buttons_down && serial == seat->last_button_serial;
}

static void toplevel_move(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* seat,
    uint32_t serial
)
{
    (void)client, (void)seat;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (grab_allowed(xdg, serial))
    {
        comp_window_grab_begin(xdg->surface->server, xdg->surface, COMP_GRAB_MOVE, 0);
    }
}

static void toplevel_resize(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* seat,
    uint32_t serial,
    uint32_t edges
)
{
    (void)client, (void)seat;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (edges > XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT || (edges & 3u) == 3u)
    {
        wl_resource_post_error(resource, XDG_TOPLEVEL_ERROR_INVALID_RESIZE_EDGE, "invalid resize edge");
        return;
    }
    if (grab_allowed(xdg, serial))
    {
        comp_window_grab_begin(xdg->surface->server, xdg->surface, COMP_GRAB_RESIZE, edges);
    }
}

static int limit_valid(struct wl_resource* resource, int32_t width, int32_t height)
{
    if (width >= 0 && height >= 0)
    {
        return 1;
    }
    wl_resource_post_error(resource, XDG_TOPLEVEL_ERROR_INVALID_SIZE, "a size limit must not be negative");
    return 0;
}

static void toplevel_set_max_size(struct wl_client* client, struct wl_resource* resource, int32_t width, int32_t height)
{
    (void)client;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (!limit_valid(resource, width, height) || !xdg)
    {
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    xdg->native.max_width = width;
    xdg->native.max_height = height;
#else
    xdg->max_width = width;
    xdg->max_height = height;
#endif
}

static void toplevel_set_min_size(struct wl_client* client, struct wl_resource* resource, int32_t width, int32_t height)
{
    (void)client;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (!limit_valid(resource, width, height) || !xdg)
    {
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    xdg->native.min_width = width;
    xdg->native.min_height = height;
#else
    xdg->min_width = width;
    xdg->min_height = height;
#endif
}

void comp_xdg_clamp(const struct comp_xdg_surface* xdg, int32_t* width, int32_t* height)
{
    const int32_t min_width = xdg->min_width > 64 ? xdg->min_width : 64;
    const int32_t min_height = xdg->min_height > 48 ? xdg->min_height : 48;
    if (xdg->max_width && *width > xdg->max_width)
    {
        *width = xdg->max_width;
    }
    if (xdg->max_height && *height > xdg->max_height)
    {
        *height = xdg->max_height;
    }
    if (*width < min_width)
    {
        *width = min_width;
    }
    if (*height < min_height)
    {
        *height = min_height;
    }
}

static void toplevel_set_maximized(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (xdg && xdg->surface)
    {
        comp_window_set_maximized(xdg->surface, 1);
    }
}

static void toplevel_unset_maximized(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (xdg && xdg->surface)
    {
        comp_window_set_maximized(xdg->surface, 0);
    }
}

static void toplevel_set_fullscreen(struct wl_client* client, struct wl_resource* resource, struct wl_resource* output)
{
    (void)client, (void)output;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (xdg && xdg->configured_once)
    {
        send_configure(xdg);
    }
}

static void toplevel_unset_fullscreen(struct wl_client* client, struct wl_resource* resource)
{
    toplevel_set_fullscreen(client, resource, NULL);
}

static void toplevel_set_minimized(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_xdg_surface* xdg = toplevel_xdg(resource);
    if (xdg && xdg->surface)
    {
        comp_window_minimize(xdg->surface);
    }
}

static const struct xdg_toplevel_interface toplevel_implementation = {
    .destroy = destroy_resource,
    .set_parent = toplevel_set_parent,
    .set_title = toplevel_set_title,
    .set_app_id = toplevel_set_app_id,
    .show_window_menu = toplevel_show_window_menu,
    .move = toplevel_move,
    .resize = toplevel_resize,
    .set_max_size = toplevel_set_max_size,
    .set_min_size = toplevel_set_min_size,
    .set_maximized = toplevel_set_maximized,
    .unset_maximized = toplevel_unset_maximized,
    .set_fullscreen = toplevel_set_fullscreen,
    .unset_fullscreen = toplevel_unset_fullscreen,
    .set_minimized = toplevel_set_minimized,
};

static void toplevel_destroyed(struct wl_resource* resource)
{
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (!xdg)
    {
        return;
    }
    xdg->toplevel = NULL;
    xdg->acked = 0;
    xdg->configured_once = 0;
    if (xdg->decoration)
    {
        wl_resource_set_user_data(xdg->decoration, NULL);
    }
    xdg->decoration = NULL;
    if (xdg->surface)
    {
        comp_surface_unmap(xdg->surface);
    }
    xdg->minimized = xdg->maximized = xdg->ssd = 0;
    xdg->restore[2] = 0;
    xdg->place_pending = 0;
    xdg->resize_edges = 0;
}

void comp_xdg_close(struct comp_surface* surface)
{
    if (surface->xdg && surface->xdg->toplevel)
    {
        xdg_toplevel_send_close(surface->xdg->toplevel);
    }
}

void comp_xdg_request_size(struct comp_surface* surface, int32_t width, int32_t height, int resizing)
{
    struct comp_xdg_surface* xdg = surface->xdg;
#ifdef OK_WAYLAND_BRIDGE
    if (xdg && xdg->popup && !xdg->configured_once)
    {
        xdg->positioner.width = width;
        xdg->positioner.height = height;
        send_configure(xdg);
        xdg->first_configure = xdg->last_configure;
        return;
    }
#endif
    if (!xdg || !xdg->toplevel || !xdg->configured_once)
    {
        return;
    }
    xdg->configure_width = width;
    xdg->configure_height = height;
    xdg->resizing = resizing;
    send_configure(xdg);
}

void comp_xdg_place(struct comp_surface* surface, int32_t width, int32_t height, int32_t x, int32_t y)
{
    struct comp_xdg_surface* xdg = surface->xdg;
    xdg->configure_width = width;
    xdg->configure_height = height;
    if (!xdg->toplevel || !xdg->configured_once)
    {
        return; /* the first configure carries the size, mapping the position */
    }
    xdg->resize_edges = 0;
    send_configure(xdg);
    xdg->place_pending = 1;
    xdg->place_serial = xdg->last_configure;
    xdg->place[0] = x;
    xdg->place[1] = y;
}

/* xdg_positioner */

static void positioner_set_size(struct wl_client* client, struct wl_resource* resource, int32_t width, int32_t height)
{
    (void)client;
    struct comp_positioner* positioner = wl_resource_get_user_data(resource);
    if (width <= 0 || height <= 0)
    {
        wl_resource_post_error(resource, XDG_POSITIONER_ERROR_INVALID_INPUT, "positioner size must be positive");
        return;
    }
    positioner->width = width;
    positioner->height = height;
}

static void positioner_set_anchor_rect(
    struct wl_client* client,
    struct wl_resource* resource,
    int32_t x,
    int32_t y,
    int32_t width,
    int32_t height
)
{
    (void)client;
    struct comp_positioner* positioner = wl_resource_get_user_data(resource);
    if (width < 0 || height < 0)
    {
        wl_resource_post_error(resource, XDG_POSITIONER_ERROR_INVALID_INPUT, "anchor rectangle must not be negative");
        return;
    }
    positioner->anchor_x = x;
    positioner->anchor_y = y;
    positioner->anchor_width = width;
    positioner->anchor_height = height;
}

static void positioner_set_anchor(struct wl_client* client, struct wl_resource* resource, uint32_t anchor)
{
    (void)client;
    struct comp_positioner* positioner = wl_resource_get_user_data(resource);
    if (anchor > XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT)
    {
        wl_resource_post_error(resource, XDG_POSITIONER_ERROR_INVALID_INPUT, "invalid anchor");
        return;
    }
    positioner->anchor = anchor;
}

static void positioner_set_gravity(struct wl_client* client, struct wl_resource* resource, uint32_t gravity)
{
    (void)client;
    struct comp_positioner* positioner = wl_resource_get_user_data(resource);
    if (gravity > XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT)
    {
        wl_resource_post_error(resource, XDG_POSITIONER_ERROR_INVALID_INPUT, "invalid gravity");
        return;
    }
    positioner->gravity = gravity;
}

static void positioner_set_constraint_adjustment(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t adjustment
)
{
    (void)client;
    struct comp_positioner* positioner = wl_resource_get_user_data(resource);
    positioner->constraint_adjustment = adjustment;
}

static void positioner_set_offset(struct wl_client* client, struct wl_resource* resource, int32_t x, int32_t y)
{
    (void)client;
    struct comp_positioner* positioner = wl_resource_get_user_data(resource);
    positioner->offset_x = x;
    positioner->offset_y = y;
}

static const struct xdg_positioner_interface positioner_implementation = {
    .destroy = destroy_resource,
    .set_size = positioner_set_size,
    .set_anchor_rect = positioner_set_anchor_rect,
    .set_anchor = positioner_set_anchor,
    .set_gravity = positioner_set_gravity,
    .set_constraint_adjustment = positioner_set_constraint_adjustment,
    .set_offset = positioner_set_offset,
};

static void positioner_destroyed(struct wl_resource* resource)
{
    free(wl_resource_get_user_data(resource));
}

/* The anchor point on the anchor rectangle, then the popup placed on the
 * gravity's side of it, plus the offset (xdg_positioner). */
static void place_popup(const struct comp_positioner* p, int32_t* x, int32_t* y)
{
    int32_t ax = p->anchor_x + p->anchor_width / 2, ay = p->anchor_y + p->anchor_height / 2;
    switch (p->anchor)
    {
        case XDG_POSITIONER_ANCHOR_TOP:
            ay = p->anchor_y;
            break;
        case XDG_POSITIONER_ANCHOR_BOTTOM:
            ay = p->anchor_y + p->anchor_height;
            break;
        case XDG_POSITIONER_ANCHOR_LEFT:
            ax = p->anchor_x;
            break;
        case XDG_POSITIONER_ANCHOR_RIGHT:
            ax = p->anchor_x + p->anchor_width;
            break;
        case XDG_POSITIONER_ANCHOR_TOP_LEFT:
            ax = p->anchor_x;
            ay = p->anchor_y;
            break;
        case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
            ax = p->anchor_x;
            ay = p->anchor_y + p->anchor_height;
            break;
        case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
            ax = p->anchor_x + p->anchor_width;
            ay = p->anchor_y;
            break;
        case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
            ax = p->anchor_x + p->anchor_width;
            ay = p->anchor_y + p->anchor_height;
            break;
        default:
            break;
    }
    int32_t px = ax - p->width / 2, py = ay - p->height / 2;
    switch (p->gravity)
    {
        case XDG_POSITIONER_GRAVITY_TOP:
            py = ay - p->height;
            break;
        case XDG_POSITIONER_GRAVITY_BOTTOM:
            py = ay;
            break;
        case XDG_POSITIONER_GRAVITY_LEFT:
            px = ax - p->width;
            break;
        case XDG_POSITIONER_GRAVITY_RIGHT:
            px = ax;
            break;
        case XDG_POSITIONER_GRAVITY_TOP_LEFT:
            px = ax - p->width;
            py = ay - p->height;
            break;
        case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
            px = ax - p->width;
            py = ay;
            break;
        case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
            px = ax;
            py = ay - p->height;
            break;
        case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
            px = ax;
            py = ay;
            break;
        default:
            break;
    }
    *x = px + p->offset_x;
    *y = py + p->offset_y;
}

/* xdg_popup */

static void popup_grab(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* seat,
    uint32_t serial
)
{
#ifdef OK_WAYLAND_BRIDGE
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (xdg && xdg->surface)
    {
        bridge_grab(xdg, seat, serial);
    }
#else
    (void)client, (void)resource, (void)seat, (void)serial;
#endif
}

static const struct xdg_popup_interface popup_implementation = {
    .destroy = destroy_resource,
    .grab = popup_grab,
};

static void popup_destroyed(struct wl_resource* resource)
{
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (!xdg)
    {
        return;
    }
    xdg->popup = NULL;
    xdg->acked = 0;
    xdg->configured_once = 0;
    if (xdg->surface)
    {
        comp_surface_unmap(xdg->surface);
    }
}

void comp_xdg_dismiss_popups(struct comp_session* session, struct comp_surface* parent)
{
    struct comp_surface *surface, *next;
    wl_list_for_each_safe(surface, next, &session->stack, stack_link)
    {
        if (surface->role != COMP_ROLE_POPUP || !surface->xdg || !surface->xdg->popup
            || (parent && surface->xdg->parent != parent))
        {
            continue;
        }
        xdg_popup_send_popup_done(surface->xdg->popup);
        comp_surface_unmap(surface);
    }
}

/* xdg_surface */

static void xdg_surface_get_toplevel(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (!xdg || !xdg->surface)
    {
        return;
    }
    if (xdg->toplevel || xdg->popup)
    {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED, "xdg_surface already has a role");
        return;
    }
    if (comp_surface_set_role(xdg->surface, COMP_ROLE_TOPLEVEL, resource, XDG_WM_BASE_ERROR_ROLE) != 0)
    {
        return;
    }
    xdg->toplevel = wl_resource_create(client, &xdg_toplevel_interface, wl_resource_get_version(resource), id);
    if (!xdg->toplevel)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(xdg->toplevel, &toplevel_implementation, xdg, toplevel_destroyed);
}

static void xdg_surface_get_popup(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t id,
    struct wl_resource* parent,
    struct wl_resource* positioner
)
{
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (!xdg || !xdg->surface)
    {
        return;
    }
    if (xdg->toplevel || xdg->popup)
    {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED, "xdg_surface already has a role");
        return;
    }
    struct comp_xdg_surface* parent_xdg = parent ? wl_resource_get_user_data(parent) : NULL;
    if (!parent_xdg || !parent_xdg->surface)
    {
        wl_resource_post_error(resource, XDG_WM_BASE_ERROR_INVALID_POPUP_PARENT, "popups need an xdg_surface parent");
        return;
    }
    struct comp_positioner* p = wl_resource_get_user_data(positioner);
    if (!p->width || !p->height)
    {
        wl_resource_post_error(resource, XDG_WM_BASE_ERROR_INVALID_POSITIONER, "positioner without a size");
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    if (!bridge_positioner_valid(parent_xdg, p))
    {
        wl_resource_post_error(resource, XDG_WM_BASE_ERROR_INVALID_POSITIONER, "invalid popup placement");
        return;
    }
#endif
    if (comp_surface_set_role(xdg->surface, COMP_ROLE_POPUP, resource, XDG_WM_BASE_ERROR_ROLE) != 0)
    {
        return;
    }
    xdg->popup = wl_resource_create(client, &xdg_popup_interface, wl_resource_get_version(resource), id);
    if (!xdg->popup)
    {
        wl_client_post_no_memory(client);
        return;
    }
    xdg->parent = parent_xdg->surface;
    xdg->positioner = *p;
    place_popup(p, &xdg->popup_x, &xdg->popup_y);
#ifndef OK_WAYLAND_BRIDGE
    /* Constraint adjustment: slide back onto the output. */
    struct comp_server* server = xdg->surface->server;
    int32_t ax = xdg->parent->x + xdg->popup_x, ay = xdg->parent->y + xdg->popup_y;
    if (p->constraint_adjustment & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X)
    {
        if (ax + p->width > (int32_t)server->width)
        {
            xdg->popup_x -= ax + p->width - (int32_t)server->width;
        }
        if (xdg->parent->x + xdg->popup_x < 0)
        {
            xdg->popup_x = -xdg->parent->x;
        }
    }
    if (p->constraint_adjustment & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y)
    {
        if (ay + p->height > (int32_t)server->height)
        {
            xdg->popup_y -= ay + p->height - (int32_t)server->height;
        }
        if (xdg->parent->y + xdg->popup_y < 0)
        {
            xdg->popup_y = -xdg->parent->y;
        }
    }
#endif
    wl_resource_set_implementation(xdg->popup, &popup_implementation, xdg, popup_destroyed);
}

static void xdg_surface_set_window_geometry(
    struct wl_client* client,
    struct wl_resource* resource,
    int32_t x,
    int32_t y,
    int32_t width,
    int32_t height
)
{
    (void)client;
    if (width <= 0 || height <= 0)
    {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_INVALID_SIZE, "window geometry must be positive");
    }
#ifdef OK_WAYLAND_BRIDGE
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (xdg)
    {
        xdg->native.pending = (struct bridge_box){x, y, width, height};
    }
#else
    (void)x, (void)y;
#endif
}

static void xdg_surface_ack_configure(struct wl_client* client, struct wl_resource* resource, uint32_t serial)
{
    (void)client;
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (!xdg)
    {
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    if (!bridge_ack(xdg, serial))
    {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_INVALID_SERIAL, "unknown or consumed configure");
        return;
    }
#else
    if (!xdg->last_configure || serial > xdg->last_configure)
    {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_INVALID_SERIAL, "unknown configure serial");
        return;
    }
    if (!xdg->configured_once || serial < xdg->first_configure)
    {
        return; /* it was on its way when the surface unmapped */
    }
#endif
    xdg->acked = 1;
    xdg->last_ack = serial;
}

static const struct xdg_surface_interface xdg_surface_implementation = {
    .destroy = destroy_resource,
    .get_toplevel = xdg_surface_get_toplevel,
    .get_popup = xdg_surface_get_popup,
    .set_window_geometry = xdg_surface_set_window_geometry,
    .ack_configure = xdg_surface_ack_configure,
};

static void xdg_surface_destroyed(struct wl_resource* resource)
{
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (!xdg)
    {
        return;
    }
    if (xdg->toplevel)
    {
        wl_resource_set_user_data(xdg->toplevel, NULL);
    }
    if (xdg->popup)
    {
        wl_resource_set_user_data(xdg->popup, NULL);
    }
    if (xdg->decoration)
    {
        wl_resource_set_user_data(xdg->decoration, NULL);
    }
    if (xdg->surface)
    {
        comp_surface_unmap(xdg->surface);
        xdg->surface->xdg = NULL;
    }
    comp_title_changed(xdg);
    free(xdg);
}

void comp_xdg_surface_destroyed(struct comp_surface* surface)
{
    /* The wl_surface went first: detach so the xdg_surface's later
     * destruction finds no surface. */
    struct comp_xdg_surface* xdg = surface->xdg;
    comp_surface_unmap(surface);
#ifdef OK_WAYLAND_BRIDGE
    if (xdg->decoration)
    {
        wl_resource_set_user_data(xdg->decoration, NULL);
        xdg->decoration = NULL;
    }
#endif
    xdg->surface = NULL;
    surface->xdg = NULL;
    if (xdg->toplevel)
    {
        wl_resource_set_user_data(xdg->toplevel, NULL);
    }
    if (xdg->popup)
    {
        wl_resource_set_user_data(xdg->popup, NULL);
    }
    xdg->toplevel = NULL;
    xdg->popup = NULL;
}

static int acknowledged(const struct comp_xdg_surface* xdg, uint32_t serial)
{
    return (int32_t)(xdg->last_ack - serial) >= 0;
}

/* A mapped toplevel committed: a resize from the left or the top keeps the
 * opposite edge where it was, and a placement whose configure this commit
 * answers takes effect. */
static void settle_toplevel(struct comp_surface* surface)
{
    struct comp_xdg_surface* xdg = surface->xdg;
    if (xdg->resize_edges)
    {
        int x = surface->x, y = surface->y;
        if (xdg->resize_edges & XDG_TOPLEVEL_RESIZE_EDGE_LEFT)
        {
            x += xdg->last_width - surface->width;
        }
        if (xdg->resize_edges & XDG_TOPLEVEL_RESIZE_EDGE_TOP)
        {
            y += xdg->last_height - surface->height;
        }
        comp_window_move(surface, x, y);
        if (xdg->resize_serial && acknowledged(xdg, xdg->resize_serial))
        {
            xdg->resize_edges = 0;
        }
    }
    if (xdg->place_pending && acknowledged(xdg, xdg->place_serial))
    {
        xdg->place_pending = 0;
        comp_window_move(surface, xdg->place[0], xdg->place[1]);
        comp_damage_window(surface); /* the shadow goes with the state */
    }
}

int comp_xdg_commit(struct comp_surface* surface, int buffer_attached)
{
    struct comp_xdg_surface* xdg = surface->xdg;
    (void)buffer_attached;
    if (!xdg->toplevel && !xdg->popup)
    {
        return 0;
    }
#ifdef OK_WAYLAND_BRIDGE
    if (xdg->native.dismissed)
    {
        return 0;
    }
    if (xdg->popup && !xdg->configured_once)
    {
        if (!xdg->native.window)
        {
            bridge_popup_open(surface);
        }
        return 0;
    }
#endif
    if (!xdg->configured_once)
    {
        /* The initial commit: answer with the first configure. */
        if (xdg->toplevel)
        {
#ifndef OK_WAYLAND_BRIDGE
            xdg->activated = 1;
#endif
            if (xdg->maximized)
            {
                comp_window_set_maximized(surface, 1); /* the size depends on the decoration mode */
            }
        }
        send_configure(xdg);
        xdg->first_configure = xdg->last_configure;
        return 0;
    }
    if (xdg->acked && surface->image && !surface->mapped)
    {
        if (xdg->popup && (!xdg->parent || !xdg->parent->mapped))
        {
            xdg_popup_send_popup_done(xdg->popup);
            return 0;
        }
        comp_surface_map(surface);
    }
    else if (!surface->image && surface->mapped)
    {
        /* xdg-shell starts over: an initial commit, a configure, then a buffer. */
        xdg->acked = xdg->configured_once = 0;
        comp_surface_unmap(surface);
#ifdef OK_WAYLAND_BRIDGE
        xdg->title[0] = xdg->app_id[0] = 0;
        xdg->min_width = xdg->min_height = xdg->max_width = xdg->max_height = 0;
#endif
        xdg->minimized = xdg->maximized = 0;
        xdg->configure_width = xdg->configure_height = 0;
        xdg->restore[2] = 0;
        xdg->place_pending = 0;
        xdg->resize_edges = 0;
    }
    else if (surface->mapped && xdg->toplevel)
    {
        settle_toplevel(surface);
        if (buffer_attached && (surface->width != xdg->last_width || surface->height != xdg->last_height))
        {
            comp_trace(
                "OK_COMPOSITOR toplevel=sized surface=%u width=%d height=%d\n",
                surface->id,
                surface->width,
                surface->height
            );
        }
    }
    xdg->last_width = surface->width;
    xdg->last_height = surface->height;
    return 0;
}

void comp_xdg_set_activated(struct comp_surface* surface, int activated)
{
    struct comp_xdg_surface* xdg = surface->xdg;
    if (!xdg || !xdg->toplevel || xdg->activated == activated)
    {
        return;
    }
    xdg->activated = activated;
    if (xdg->configured_once)
    {
        send_configure(xdg);
    }
    if (xdg->ssd && surface->mapped)
    {
        comp_damage_window(surface); /* the title bar's focus colour */
    }
    comp_shell_toplevel_changed(surface);
}

/* xdg_wm_base */

static void wm_base_create_positioner(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_positioner* positioner = calloc(1, sizeof(*positioner));
    struct wl_resource* object =
        positioner ? wl_resource_create(client, &xdg_positioner_interface, wl_resource_get_version(resource), id)
                   : NULL;
    if (!object)
    {
        free(positioner);
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(object, &positioner_implementation, positioner, positioner_destroyed);
}

static void wm_base_get_xdg_surface(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t id,
    struct wl_resource* surface_resource
)
{
    struct comp_surface* surface = comp_surface_from_resource(surface_resource);
    if (surface->xdg)
    {
        wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE, "surface already has an xdg_surface");
        return;
    }
    if (surface->role != COMP_ROLE_NONE && surface->role != COMP_ROLE_TOPLEVEL && surface->role != COMP_ROLE_POPUP)
    {
        wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE, "surface has another role");
        return;
    }
    if (surface->image)
    {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER, "surface already has a buffer");
        return;
    }
    struct comp_xdg_surface* xdg = calloc(1, sizeof(*xdg));
    if (!xdg)
    {
        wl_client_post_no_memory(client);
        return;
    }
    xdg->resource = wl_resource_create(client, &xdg_surface_interface, wl_resource_get_version(resource), id);
    if (!xdg->resource)
    {
        free(xdg);
        wl_client_post_no_memory(client);
        return;
    }
    xdg->surface = surface;
    surface->xdg = xdg;
    wl_resource_set_implementation(xdg->resource, &xdg_surface_implementation, xdg, xdg_surface_destroyed);
}

static void wm_base_pong(struct wl_client* client, struct wl_resource* resource, uint32_t serial)
{
    (void)client, (void)resource, (void)serial;
}

static const struct xdg_wm_base_interface wm_base_implementation = {
    .destroy = destroy_resource,
    .create_positioner = wm_base_create_positioner,
    .get_xdg_surface = wm_base_get_xdg_surface,
    .pong = wm_base_pong,
};

static void bind_wm_base(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &xdg_wm_base_interface, version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &wm_base_implementation, data, NULL);
}

/* zxdg_decoration_manager_v1 */

static void decoration_set_mode(struct wl_client* client, struct wl_resource* resource, uint32_t mode)
{
    (void)client;
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (!xdg)
    {
        return;
    }
    if (mode != ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE && mode != ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE)
    {
        wl_resource_post_error(resource, ZXDG_TOPLEVEL_DECORATION_V1_ERROR_INVALID_MODE, "unknown decoration mode");
        return;
    }
#if defined(OK_WAYLAND_BRIDGE) && !defined(OK_WINDOW_CREATE_UNDECORATED)
    int ssd = 1;
#else
    int ssd = mode != ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
#endif
#ifdef OK_WAYLAND_BRIDGE
    if (xdg->native.window)
    {
        ssd = xdg->ssd; /* Decoration belongs to the native mapping. */
    }
#endif
    if (xdg->surface && xdg->surface->mapped && ssd != xdg->ssd)
    {
        comp_damage_window(xdg->surface);
    }
    xdg->ssd = ssd;
    if (xdg->surface && xdg->surface->mapped)
    {
        comp_damage_window(xdg->surface);
    }
    comp_trace(
        "OK_COMPOSITOR decoration=%s surface=%u\n",
        ssd ? "server_side" : "client_side",
        xdg->surface ? xdg->surface->id : 0
    );
    if (xdg->maximized && xdg->surface && xdg->configured_once)
    {
        comp_window_set_maximized(xdg->surface, 1);
    }
    else if (xdg->configured_once)
    {
        send_configure(xdg);
    }
}

static void decoration_unset_mode(struct wl_client* client, struct wl_resource* resource)
{
    decoration_set_mode(client, resource, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static const struct zxdg_toplevel_decoration_v1_interface decoration_implementation = {
    .destroy = destroy_resource,
    .set_mode = decoration_set_mode,
    .unset_mode = decoration_unset_mode,
};

static void decoration_destroyed(struct wl_resource* resource)
{
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(resource);
    if (!xdg)
    {
        return;
    }
    xdg->decoration = NULL;
    if (xdg->ssd && xdg->surface && xdg->surface->mapped)
    {
        comp_damage_window(xdg->surface);
    }
    xdg->ssd = 0;
}

static void decoration_manager_get(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t id,
    struct wl_resource* toplevel
)
{
    struct comp_xdg_surface* xdg = wl_resource_get_user_data(toplevel);
    if (xdg && xdg->decoration)
    {
        wl_resource_post_error(
            resource,
            ZXDG_TOPLEVEL_DECORATION_V1_ERROR_ALREADY_CONSTRUCTED,
            "toplevel already has a decoration object"
        );
        return;
    }
    if (xdg && xdg->surface && xdg->surface->image)
    {
        wl_resource_post_error(
            resource,
            ZXDG_TOPLEVEL_DECORATION_V1_ERROR_UNCONFIGURED_BUFFER,
            "toplevel already has a buffer"
        );
        return;
    }
    struct wl_resource* decoration =
        wl_resource_create(client, &zxdg_toplevel_decoration_v1_interface, wl_resource_get_version(resource), id);
    if (!decoration)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(decoration, &decoration_implementation, xdg, decoration_destroyed);
    if (xdg)
    {
        xdg->decoration = decoration;
        xdg->ssd = 1; /* the compositor's preference until the client sets a mode */
    }
}

static const struct zxdg_decoration_manager_v1_interface decoration_manager_implementation = {
    .destroy = destroy_resource,
    .get_toplevel_decoration = decoration_manager_get,
};

static void bind_decoration_manager(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &zxdg_decoration_manager_v1_interface, version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &decoration_manager_implementation, data, NULL);
}

int comp_xdg_init(struct comp_server* server)
{
    if (!wl_global_create(server->display, &xdg_wm_base_interface, 1, server, bind_wm_base))
    {
        return -1;
    }
    return wl_global_create(server->display, &zxdg_decoration_manager_v1_interface, 1, server, bind_decoration_manager)
               ? 0
               : -1;
}
