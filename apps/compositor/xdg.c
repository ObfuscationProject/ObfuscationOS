/*
 * xdg-shell, version 1: xdg_wm_base, xdg_surface and xdg_toplevel. Toplevels
 * are mapped centred and stacked; move, resize, maximize, fullscreen and
 * minimize requests are accepted and ignored (no window management yet).
 * Positioners can be created but popups are refused with a protocol error
 * until the next increment.
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>

#include "compositor.h"
#include "xdg-shell-server-protocol.h"

static void destroy_resource(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void copy_text(char *destination, size_t capacity, const char *source)
{
    size_t index = 0;
    for (; source && source[index] && index + 1 < capacity; ++index) {
        char c = source[index];
        destination[index] = c > ' ' && c < 0x7f ? c : '_'; /* markers stay one token */
    }
    destination[index] = '\0';
}

static void send_configure(struct comp_xdg_surface *xdg)
{
    struct wl_array states;
    wl_array_init(&states);
    if (xdg->activated) {
        uint32_t *state = wl_array_add(&states, sizeof(uint32_t));
        if (state)
            *state = XDG_TOPLEVEL_STATE_ACTIVATED;
    }
    xdg_toplevel_send_configure(xdg->toplevel, 0, 0, &states);
    wl_array_release(&states);
    xdg->last_configure = wl_display_next_serial(xdg->surface->server->display);
    xdg_surface_send_configure(xdg->resource, xdg->last_configure);
    xdg->configured_once = 1;
}

/* xdg_toplevel */

static void toplevel_set_title(struct wl_client *client, struct wl_resource *resource, const char *title)
{
    (void)client;
    struct comp_xdg_surface *xdg = wl_resource_get_user_data(resource);
    if (xdg)
        copy_text(xdg->title, sizeof(xdg->title), title);
}

static void toplevel_set_app_id(struct wl_client *client, struct wl_resource *resource, const char *app_id)
{
    (void)client;
    struct comp_xdg_surface *xdg = wl_resource_get_user_data(resource);
    if (xdg)
        copy_text(xdg->app_id, sizeof(xdg->app_id), app_id);
}

static void toplevel_set_parent(struct wl_client *client, struct wl_resource *resource, struct wl_resource *parent)
{
    (void)client, (void)resource, (void)parent;
}

static void toplevel_show_window_menu(struct wl_client *client, struct wl_resource *resource,
                                      struct wl_resource *seat, uint32_t serial, int32_t x, int32_t y)
{
    (void)client, (void)resource, (void)seat, (void)serial, (void)x, (void)y;
}

static void toplevel_move(struct wl_client *client, struct wl_resource *resource, struct wl_resource *seat,
                          uint32_t serial)
{
    (void)client, (void)resource, (void)seat, (void)serial;
}

static void toplevel_resize(struct wl_client *client, struct wl_resource *resource, struct wl_resource *seat,
                            uint32_t serial, uint32_t edges)
{
    (void)client, (void)resource, (void)seat, (void)serial, (void)edges;
}

static void toplevel_set_size(struct wl_client *client, struct wl_resource *resource, int32_t width, int32_t height)
{
    (void)client, (void)resource, (void)width, (void)height;
}

static void toplevel_no_argument(struct wl_client *client, struct wl_resource *resource)
{
    (void)client, (void)resource;
}

static void toplevel_set_fullscreen(struct wl_client *client, struct wl_resource *resource,
                                    struct wl_resource *output)
{
    (void)client, (void)resource, (void)output;
}

static const struct xdg_toplevel_interface toplevel_implementation = {
    .destroy = destroy_resource,
    .set_parent = toplevel_set_parent,
    .set_title = toplevel_set_title,
    .set_app_id = toplevel_set_app_id,
    .show_window_menu = toplevel_show_window_menu,
    .move = toplevel_move,
    .resize = toplevel_resize,
    .set_max_size = toplevel_set_size,
    .set_min_size = toplevel_set_size,
    .set_maximized = toplevel_no_argument,
    .unset_maximized = toplevel_no_argument,
    .set_fullscreen = toplevel_set_fullscreen,
    .unset_fullscreen = toplevel_no_argument,
    .set_minimized = toplevel_no_argument,
};

static void toplevel_destroyed(struct wl_resource *resource)
{
    struct comp_xdg_surface *xdg = wl_resource_get_user_data(resource);
    if (!xdg)
        return;
    xdg->toplevel = NULL;
    xdg->acked = 0;
    xdg->configured_once = 0;
    comp_surface_unmap(xdg->surface);
}

/* xdg_surface */

static void xdg_surface_get_toplevel(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct comp_xdg_surface *xdg = wl_resource_get_user_data(resource);
    if (!xdg || !xdg->surface)
        return;
    if (xdg->toplevel) {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED, "xdg_surface already has a role");
        return;
    }
    if (xdg->surface->image) {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER, "surface already has a buffer");
        return;
    }
    xdg->toplevel = wl_resource_create(client, &xdg_toplevel_interface, wl_resource_get_version(resource), id);
    if (!xdg->toplevel) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(xdg->toplevel, &toplevel_implementation, xdg, toplevel_destroyed);
}

static void xdg_surface_get_popup(struct wl_client *client, struct wl_resource *resource, uint32_t id,
                                  struct wl_resource *parent, struct wl_resource *positioner)
{
    (void)client, (void)id, (void)parent, (void)positioner;
    wl_resource_post_error(resource, WL_DISPLAY_ERROR_IMPLEMENTATION, "xdg_popup is not implemented yet");
}

static void xdg_surface_set_window_geometry(struct wl_client *client, struct wl_resource *resource, int32_t x,
                                            int32_t y, int32_t width, int32_t height)
{
    (void)client;
    if (width <= 0 || height <= 0)
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_INVALID_SIZE, "window geometry must be positive");
    (void)x, (void)y;
}

static void xdg_surface_ack_configure(struct wl_client *client, struct wl_resource *resource, uint32_t serial)
{
    (void)client;
    struct comp_xdg_surface *xdg = wl_resource_get_user_data(resource);
    if (!xdg)
        return;
    if (!xdg->configured_once || serial != xdg->last_configure) {
        /* Older serials are allowed by the protocol; only an unknown one is an error. */
        if (!xdg->configured_once || serial > xdg->last_configure) {
            wl_resource_post_error(resource, XDG_SURFACE_ERROR_INVALID_SERIAL, "unknown configure serial");
            return;
        }
    }
    xdg->acked = 1;
}

static const struct xdg_surface_interface xdg_surface_implementation = {
    .destroy = destroy_resource,
    .get_toplevel = xdg_surface_get_toplevel,
    .get_popup = xdg_surface_get_popup,
    .set_window_geometry = xdg_surface_set_window_geometry,
    .ack_configure = xdg_surface_ack_configure,
};

static void xdg_surface_destroyed(struct wl_resource *resource)
{
    struct comp_xdg_surface *xdg = wl_resource_get_user_data(resource);
    if (!xdg)
        return;
    if (xdg->toplevel)
        wl_resource_set_user_data(xdg->toplevel, NULL);
    if (xdg->surface) {
        comp_surface_unmap(xdg->surface);
        xdg->surface->xdg = NULL;
    }
    free(xdg);
}

void comp_xdg_surface_destroyed(struct comp_surface *surface)
{
    /* The wl_surface went first: detach so the xdg_surface's later
     * destruction finds no surface. */
    struct comp_xdg_surface *xdg = surface->xdg;
    xdg->surface = NULL;
    surface->xdg = NULL;
    if (xdg->toplevel)
        wl_resource_set_user_data(xdg->toplevel, NULL);
    xdg->toplevel = NULL;
}

int comp_xdg_commit(struct comp_surface *surface, int buffer_attached)
{
    struct comp_xdg_surface *xdg = surface->xdg;
    (void)buffer_attached;
    if (!xdg->toplevel)
        return 0;
    if (!xdg->configured_once) {
        /* The initial commit: answer with the first configure. */
        xdg->activated = 1;
        send_configure(xdg);
        return 0;
    }
    if (xdg->acked && surface->image && !surface->mapped)
        comp_surface_map(surface);
    else if (!surface->image && surface->mapped)
        comp_surface_unmap(surface);
    return 0;
}

void comp_xdg_set_activated(struct comp_surface *surface, int activated)
{
    struct comp_xdg_surface *xdg = surface->xdg;
    if (!xdg || !xdg->toplevel || xdg->activated == activated)
        return;
    xdg->activated = activated;
    if (xdg->configured_once)
        send_configure(xdg);
}

/* xdg_positioner: state is accepted and discarded (popups are refused). */

static void positioner_int2(struct wl_client *client, struct wl_resource *resource, int32_t a, int32_t b)
{
    (void)client, (void)resource, (void)a, (void)b;
}

static void positioner_rect(struct wl_client *client, struct wl_resource *resource, int32_t x, int32_t y,
                            int32_t width, int32_t height)
{
    (void)client, (void)resource, (void)x, (void)y, (void)width, (void)height;
}

static void positioner_uint(struct wl_client *client, struct wl_resource *resource, uint32_t value)
{
    (void)client, (void)resource, (void)value;
}

static const struct xdg_positioner_interface positioner_implementation = {
    .destroy = destroy_resource,
    .set_size = positioner_int2,
    .set_anchor_rect = positioner_rect,
    .set_anchor = positioner_uint,
    .set_gravity = positioner_uint,
    .set_constraint_adjustment = positioner_uint,
    .set_offset = positioner_int2,
};

/* xdg_wm_base */

static void wm_base_create_positioner(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct wl_resource *positioner =
        wl_resource_create(client, &xdg_positioner_interface, wl_resource_get_version(resource), id);
    if (!positioner) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(positioner, &positioner_implementation, NULL, NULL);
}

static void wm_base_get_xdg_surface(struct wl_client *client, struct wl_resource *resource, uint32_t id,
                                    struct wl_resource *surface_resource)
{
    struct comp_surface *surface = comp_surface_from_resource(surface_resource);
    if (surface->xdg) {
        wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE, "surface already has an xdg_surface");
        return;
    }
    if (surface->image) {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER, "surface already has a buffer");
        return;
    }
    struct comp_xdg_surface *xdg = calloc(1, sizeof(*xdg));
    if (!xdg) {
        wl_client_post_no_memory(client);
        return;
    }
    xdg->resource = wl_resource_create(client, &xdg_surface_interface, wl_resource_get_version(resource), id);
    if (!xdg->resource) {
        free(xdg);
        wl_client_post_no_memory(client);
        return;
    }
    xdg->surface = surface;
    surface->xdg = xdg;
    wl_resource_set_implementation(xdg->resource, &xdg_surface_implementation, xdg, xdg_surface_destroyed);
}

static void wm_base_pong(struct wl_client *client, struct wl_resource *resource, uint32_t serial)
{
    (void)client, (void)resource, (void)serial;
}

static const struct xdg_wm_base_interface wm_base_implementation = {
    .destroy = destroy_resource,
    .create_positioner = wm_base_create_positioner,
    .get_xdg_surface = wm_base_get_xdg_surface,
    .pong = wm_base_pong,
};

static void bind_wm_base(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    struct wl_resource *resource = wl_resource_create(client, &xdg_wm_base_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &wm_base_implementation, data, NULL);
}

int comp_xdg_init(struct comp_server *server)
{
    return wl_global_create(server->display, &xdg_wm_base_interface, 1, server, bind_wm_base) ? 0 : -1;
}
