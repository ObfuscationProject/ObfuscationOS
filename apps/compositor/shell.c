/*
 * ok_shell_v1 (protocols/ok-shell-v1.xml): layer surfaces for the wallpaper,
 * panel, launcher and lock screen, their exclusive zones, and the task list.
 *
 * Who may do what: the lock layer belongs to the greeter's socket and the
 * greeter has no other layer and no task list; every client of a user session
 * may use the rest (one uid is one trust domain). The task list shows the
 * client's own session only: it is built from comp_session.stack.
 *
 * A layer surface's requests are double-buffered: they take effect with
 * wl_surface.commit. A commit without a buffer while it is unmapped, or one
 * that changes the size it asks for, is answered with a configure; a buffer
 * must have the size last acknowledged. After unmapping (a NULL buffer) the
 * acknowledged size stays valid, so an overlay can be shown again at once.
 */
#define _GNU_SOURCE
#include "compositor.h"
#include "ok-shell-v1-server-protocol.h"

#include <stdlib.h>
#include <string.h>

#define ANCHOR_ALL                                                                                                     \
    (OK_LAYER_SURFACE_V1_ANCHOR_TOP | OK_LAYER_SURFACE_V1_ANCHOR_BOTTOM | OK_LAYER_SURFACE_V1_ANCHOR_LEFT              \
     | OK_LAYER_SURFACE_V1_ANCHOR_RIGHT)
#define HORIZONTAL (OK_LAYER_SURFACE_V1_ANCHOR_LEFT | OK_LAYER_SURFACE_V1_ANCHOR_RIGHT)
#define VERTICAL (OK_LAYER_SURFACE_V1_ANCHOR_TOP | OK_LAYER_SURFACE_V1_ANCHOR_BOTTOM)

static const char* const layer_names[COMP_LAYERS] = {"background", "panel", "overlay", "lock"};

static void destroy_resource(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

/* Requests of this protocol's objects report the shell's error codes. */
static void refuse(struct wl_resource* resource, uint32_t code, const char* what)
{
    comp_log(
        "OK_COMPOSITOR shell=refused code=%s what=\"%s\"\n",
        code == OK_SHELL_V1_ERROR_PERMISSION ? "permission"
        : code == OK_SHELL_V1_ERROR_ROLE     ? "role"
                                             : "invalid",
        what
    );
    wl_resource_post_error(resource, code, "%s", what);
}

/* ok_layer_surface_v1 */

static void layer_set_anchor(struct wl_client* client, struct wl_resource* resource, uint32_t anchor)
{
    (void)client;
    struct comp_layer* layer = wl_resource_get_user_data(resource);
    if (anchor & ~(uint32_t)ANCHOR_ALL)
    {
        refuse(resource, OK_SHELL_V1_ERROR_INVALID, "unknown anchor");
    }
    else if (layer)
    {
        layer->pending.anchor = anchor;
    }
}

static void layer_set_size(struct wl_client* client, struct wl_resource* resource, uint32_t width, uint32_t height)
{
    (void)client;
    struct comp_layer* layer = wl_resource_get_user_data(resource);
    if (width > COMP_MAX_SIZE || height > COMP_MAX_SIZE)
    {
        refuse(resource, OK_SHELL_V1_ERROR_INVALID, "size out of range");
    }
    else if (layer)
    {
        layer->pending.width = width;
        layer->pending.height = height;
    }
}

static int margin_valid(int32_t margin)
{
    return margin >= -COMP_MAX_SIZE && margin <= COMP_MAX_SIZE;
}

static void layer_set_margin(
    struct wl_client* client,
    struct wl_resource* resource,
    int32_t top,
    int32_t right,
    int32_t bottom,
    int32_t left
)
{
    (void)client;
    struct comp_layer* layer = wl_resource_get_user_data(resource);
    if (!margin_valid(top) || !margin_valid(right) || !margin_valid(bottom) || !margin_valid(left))
    {
        refuse(resource, OK_SHELL_V1_ERROR_INVALID, "margin out of range");
    }
    else if (layer)
    {
        layer->pending.margin_top = top;
        layer->pending.margin_right = right;
        layer->pending.margin_bottom = bottom;
        layer->pending.margin_left = left;
    }
}

static void layer_set_exclusive_zone(struct wl_client* client, struct wl_resource* resource, uint32_t zone)
{
    (void)client;
    struct comp_layer* layer = wl_resource_get_user_data(resource);
    if (zone > COMP_MAX_SIZE)
    {
        refuse(resource, OK_SHELL_V1_ERROR_INVALID, "exclusive zone out of range");
    }
    else if (layer)
    {
        layer->pending.zone = zone;
    }
}

static void layer_set_keyboard(struct wl_client* client, struct wl_resource* resource, uint32_t mode)
{
    (void)client;
    struct comp_layer* layer = wl_resource_get_user_data(resource);
    if (mode > OK_LAYER_SURFACE_V1_KEYBOARD_EXCLUSIVE)
    {
        refuse(resource, OK_SHELL_V1_ERROR_INVALID, "unknown keyboard mode");
    }
    else if (layer)
    {
        layer->pending.keyboard = mode;
    }
}

static void layer_ack_configure(struct wl_client* client, struct wl_resource* resource, uint32_t serial)
{
    (void)client;
    struct comp_layer* layer = wl_resource_get_user_data(resource);
    if (!layer)
    {
        return;
    }
    int found = 0;
    while (found < layer->sent_count && layer->sent[found].serial != serial)
    {
        ++found;
    }
    if (found == layer->sent_count)
    {
        refuse(resource, OK_SHELL_V1_ERROR_INVALID, "unknown configure serial");
        return;
    }
    layer->acked = 1;
    layer->acked_width = layer->sent[found].width;
    layer->acked_height = layer->sent[found].height;
    layer->sent_count -= found + 1;
    memmove(layer->sent, layer->sent + found + 1, (size_t)layer->sent_count * sizeof(layer->sent[0]));
    if (layer->resize_deferred)
    {
        comp_layer_resize(layer);
    }
}

static const struct ok_layer_surface_v1_interface layer_implementation = {
    .destroy = destroy_resource,
    .set_anchor = layer_set_anchor,
    .set_size = layer_set_size,
    .set_margin = layer_set_margin,
    .set_exclusive_zone = layer_set_exclusive_zone,
    .set_keyboard = layer_set_keyboard,
    .ack_configure = layer_ack_configure,
};

static void layer_resource_destroyed(struct wl_resource* resource)
{
    struct comp_layer* layer = wl_resource_get_user_data(resource);
    if (!layer)
    {
        return;
    }
    comp_surface_unmap(layer->surface);
    layer->surface->layer = NULL;
    free(layer);
}

void comp_layer_surface_destroyed(struct comp_surface* surface)
{
    struct comp_layer* layer = surface->layer;
    comp_surface_unmap(surface);
    wl_resource_set_user_data(layer->resource, NULL);
    surface->layer = NULL;
    free(layer);
}

uint32_t comp_layer_zone_edge(const struct comp_layer_state* state)
{
    const uint32_t horizontal = state->anchor & HORIZONTAL, vertical = state->anchor & VERTICAL;
    const int across = horizontal == HORIZONTAL || !horizontal, along = vertical == VERTICAL || !vertical;
    if (across && !along)
    {
        return vertical;
    }
    if (along && !across)
    {
        return horizontal;
    }
    return 0;
}

/* The size a state asks for, 0 or less when it is not a size. */
static void wanted_size(
    struct comp_server* server,
    const struct comp_layer_state* state,
    int32_t* width,
    int32_t* height
)
{
    *width = (int32_t)state->width;
    *height = (int32_t)state->height;
    if (!*width && (state->anchor & HORIZONTAL) == HORIZONTAL)
    {
        *width = (int32_t)server->width - state->margin_left - state->margin_right;
    }
    if (!*height && (state->anchor & VERTICAL) == VERTICAL)
    {
        *height = (int32_t)server->height - state->margin_top - state->margin_bottom;
    }
}

void comp_layer_place(struct comp_surface* surface)
{
    const struct comp_layer_state* state = &surface->layer->current;
    const int width = (int)surface->server->width, height = (int)surface->server->height;
    if ((state->anchor & HORIZONTAL) == OK_LAYER_SURFACE_V1_ANCHOR_LEFT)
    {
        surface->x = state->margin_left;
    }
    else if ((state->anchor & HORIZONTAL) == OK_LAYER_SURFACE_V1_ANCHOR_RIGHT)
    {
        surface->x = width - state->margin_right - surface->width;
    }
    else /* centred between the margins */
    {
        surface->x = state->margin_left + (width - state->margin_left - state->margin_right - surface->width) / 2;
    }
    if ((state->anchor & VERTICAL) == OK_LAYER_SURFACE_V1_ANCHOR_TOP)
    {
        surface->y = state->margin_top;
    }
    else if ((state->anchor & VERTICAL) == OK_LAYER_SURFACE_V1_ANCHOR_BOTTOM)
    {
        surface->y = height - state->margin_bottom - surface->height;
    }
    else
    {
        surface->y = state->margin_top + (height - state->margin_top - state->margin_bottom - surface->height) / 2;
    }
    if (surface->layer->index == COMP_LAYER_OVERLAY)
    {
        if (surface->x + surface->width > width)
        {
            surface->x = width - surface->width;
        }
        if (surface->y + surface->height > height)
        {
            surface->y = height - surface->height;
        }
        if (surface->x < 0)
        {
            surface->x = 0;
        }
        if (surface->y < 0)
        {
            surface->y = 0;
        }
    }
}

static void send_configure(struct comp_layer* layer, int32_t width, int32_t height)
{
    if (layer->sent_count == (int)(sizeof(layer->sent) / sizeof(layer->sent[0])))
    {
        /* The client is far behind: its oldest configure is superseded anyway. */
        --layer->sent_count;
        memmove(layer->sent, layer->sent + 1, (size_t)layer->sent_count * sizeof(layer->sent[0]));
    }
    uint32_t serial = wl_display_next_serial(layer->surface->server->display);
    layer->sent[layer->sent_count].serial = serial;
    layer->sent[layer->sent_count].width = width;
    layer->sent[layer->sent_count].height = height;
    ++layer->sent_count;
    layer->sent_width = width;
    layer->sent_height = height;
    layer->configured_once = 1;
    ok_layer_surface_v1_send_configure(layer->resource, serial, (uint32_t)width, (uint32_t)height);
}

void comp_layer_resize(struct comp_layer* layer)
{
    struct comp_surface* surface = layer->surface;
    int32_t width, height;
    wanted_size(surface->server, &layer->current, &width, &height);
    layer->resize_deferred = 0;
    if (width > 0 && height > 0 && (width != layer->sent_width || height != layer->sent_height))
    {
        /* A slow client still needs to acknowledge its oldest serial. */
        layer->resize_deferred = layer->sent_count == (int)(sizeof(layer->sent) / sizeof(layer->sent[0]));
        if (!layer->resize_deferred)
        {
            send_configure(layer, width, height);
        }
    }
    if (surface->mapped)
    {
        comp_layer_place(surface);
        comp_surface_reposition(surface);
    }
}

int comp_layer_commit(struct comp_surface* surface, int buffer_attached)
{
    struct comp_layer* layer = surface->layer;
    struct comp_server* server = surface->server;
    int32_t width = 0, height = 0;
    wanted_size(server, &layer->pending, &width, &height);
    if (width <= 0 || height <= 0)
    {
        refuse(layer->resource, OK_SHELL_V1_ERROR_INVALID, "a size of 0 needs both edges of its axis");
        return 1;
    }
    if (layer->pending.zone && !comp_layer_zone_edge(&layer->pending))
    {
        refuse(layer->resource, OK_SHELL_V1_ERROR_INVALID, "an exclusive zone needs one anchored edge");
        return 1;
    }
    if (buffer_attached && surface->image
        && (surface->width != layer->acked_width || surface->height != layer->acked_height))
    {
        refuse(layer->resource, OK_SHELL_V1_ERROR_INVALID, "the buffer has not the acknowledged size");
        return 1;
    }
    const int moved = memcmp(&layer->current, &layer->pending, sizeof(layer->current)) != 0;
    const int unmapping = surface->mapped && !surface->image;
    if (moved && surface->mapped)
    {
        comp_damage_window(surface);
    }
    layer->current = layer->pending;
    if (surface->image && !surface->mapped)
    {
        comp_surface_map(surface);
        comp_log(
            "OK_COMPOSITOR layer=mapped surface=%u layer=%s x=%d y=%d width=%d height=%d zone=%u keyboard=%u\n",
            surface->id,
            layer_names[layer->index],
            surface->x,
            surface->y,
            surface->width,
            surface->height,
            layer->current.zone,
            layer->current.keyboard
        );
    }
    else if (unmapping)
    {
        comp_surface_unmap(surface);
    }
    else if (surface->mapped)
    {
        int x = surface->x, y = surface->y;
        comp_layer_place(surface);
        if (moved || x != surface->x || y != surface->y)
        {
            comp_surface_reposition(surface);
            comp_damage_all(server); /* rare: a panel changed its edge */
            comp_session_layout(surface->session);
            comp_focus_update(server);
        }
    }
    if (width != layer->sent_width || height != layer->sent_height || (!surface->image && !unmapping))
    {
        send_configure(layer, width, height);
    }
    return 0;
}

void comp_layer_dismiss(struct comp_server* server, struct comp_surface* hit)
{
    if (!server->shown)
    {
        return;
    }
    struct comp_surface* surface;
    wl_list_for_each(surface, &server->shown->layers[COMP_LAYER_OVERLAY], stack_link)
    {
        if (surface != hit)
        {
            ok_layer_surface_v1_send_dismissed(surface->layer->resource);
        }
    }
}

/* ok_toplevel_list_v1 */

static uint32_t client_pid(struct comp_surface* surface)
{
    pid_t pid = 0;
    wl_client_get_credentials(wl_resource_get_client(surface->resource), &pid, NULL, NULL);
    return (uint32_t)pid;
}

static void send_toplevel(struct wl_resource* list, struct comp_surface* surface)
{
    struct comp_xdg_surface* xdg = surface->xdg;
    uint32_t state = (xdg->activated ? OK_TOPLEVEL_LIST_V1_STATE_ACTIVATED : 0u)
                     | (xdg->minimized ? OK_TOPLEVEL_LIST_V1_STATE_MINIMIZED : 0u);
    ok_toplevel_list_v1_send_toplevel(list, xdg->toplevel_id, client_pid(surface), state, xdg->app_id, xdg->title);
}

void comp_shell_toplevel_changed(struct comp_surface* surface)
{
    if (!surface->xdg || !surface->xdg->toplevel_id)
    {
        return;
    }
    struct wl_resource* list;
    wl_resource_for_each(list, &surface->session->toplevel_lists)
    {
        send_toplevel(list, surface);
        ok_toplevel_list_v1_send_done(list);
    }
}

void comp_shell_toplevel_mapped(struct comp_surface* surface)
{
    surface->xdg->toplevel_id = ++surface->session->next_toplevel;
    comp_shell_toplevel_changed(surface);
}

void comp_shell_toplevel_unmapped(struct comp_surface* surface)
{
    uint32_t id = surface->xdg ? surface->xdg->toplevel_id : 0;
    if (!id)
    {
        return;
    }
    surface->xdg->toplevel_id = 0;
    struct wl_resource* list;
    wl_resource_for_each(list, &surface->session->toplevel_lists)
    {
        ok_toplevel_list_v1_send_removed(list, id);
        ok_toplevel_list_v1_send_done(list);
    }
}

/* A window of the list's session, or NULL: after an error for an id that was
 * never given out, silently for one that just closed. */
static struct comp_surface* listed(struct wl_client* client, struct wl_resource* list, uint32_t id)
{
    struct comp_session* session = comp_session_of(client);
    struct comp_surface* surface;
    wl_list_for_each(surface, &session->stack, stack_link)
    {
        if (surface->role == COMP_ROLE_TOPLEVEL && surface->xdg && surface->xdg->toplevel_id == id)
        {
            return surface;
        }
    }
    if (!id || id > session->next_toplevel)
    {
        refuse(list, OK_SHELL_V1_ERROR_INVALID, "unknown toplevel");
    }
    return NULL;
}

static void list_activate(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_surface* surface = listed(client, resource, id);
    if (surface)
    {
        comp_window_activate(surface);
    }
}

static void list_minimize(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_surface* surface = listed(client, resource, id);
    if (surface)
    {
        comp_window_minimize(surface);
    }
}

static void list_close(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_surface* surface = listed(client, resource, id);
    if (surface)
    {
        comp_xdg_close(surface);
    }
}

static const struct ok_toplevel_list_v1_interface list_implementation = {
    .destroy = destroy_resource,
    .activate = list_activate,
    .minimize = list_minimize,
    .close = list_close,
};

static void list_destroyed(struct wl_resource* resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

/* ok_shell_v1 */

static void shell_get_layer_surface(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t id,
    struct wl_resource* surface_resource,
    uint32_t index
)
{
    struct comp_surface* surface = comp_surface_from_resource(surface_resource);
    if (index >= COMP_LAYERS)
    {
        refuse(resource, OK_SHELL_V1_ERROR_INVALID, "unknown layer");
        return;
    }
    if ((surface->session->kind == COMP_SESSION_GREETER) != (index == COMP_LAYER_LOCK))
    {
        refuse(
            resource,
            OK_SHELL_V1_ERROR_PERMISSION,
            index == COMP_LAYER_LOCK ? "the lock layer is the greeter's" : "the greeter has only the lock layer"
        );
        return;
    }
    if (surface->layer || (surface->role != COMP_ROLE_NONE && surface->role != COMP_ROLE_LAYER))
    {
        refuse(resource, OK_SHELL_V1_ERROR_ROLE, "the surface already has a role");
        return;
    }
    if (surface->image)
    {
        refuse(resource, OK_SHELL_V1_ERROR_INVALID, "the surface already has a buffer");
        return;
    }
    struct comp_layer* layer = calloc(1, sizeof(*layer));
    if (layer)
    {
        layer->resource =
            wl_resource_create(client, &ok_layer_surface_v1_interface, wl_resource_get_version(resource), id);
    }
    if (!layer || !layer->resource)
    {
        free(layer);
        wl_client_post_no_memory(client);
        return;
    }
    surface->role = COMP_ROLE_LAYER;
    surface->layer = layer;
    layer->surface = surface;
    layer->index = (enum comp_layer_index)index;
    wl_resource_set_implementation(layer->resource, &layer_implementation, layer, layer_resource_destroyed);
}

static void shell_get_toplevel_list(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_session* session = comp_session_of(client);
    if (session->kind == COMP_SESSION_GREETER)
    {
        refuse(resource, OK_SHELL_V1_ERROR_PERMISSION, "the greeter has no task list");
        return;
    }
    struct wl_resource* list =
        wl_resource_create(client, &ok_toplevel_list_v1_interface, wl_resource_get_version(resource), id);
    if (!list)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(list, &list_implementation, NULL, list_destroyed);
    wl_list_insert(session->toplevel_lists.prev, wl_resource_get_link(list));
    struct comp_surface* surface;
    wl_list_for_each(surface, &session->stack, stack_link)
    {
        if (surface->role == COMP_ROLE_TOPLEVEL && surface->xdg && surface->xdg->toplevel_id)
        {
            send_toplevel(list, surface);
        }
    }
    ok_toplevel_list_v1_send_done(list);
}

static const struct ok_shell_v1_interface shell_implementation = {
    .destroy = destroy_resource,
    .get_layer_surface = shell_get_layer_surface,
    .get_toplevel_list = shell_get_toplevel_list,
};

static void bind_shell(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &ok_shell_v1_interface, version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &shell_implementation, data, NULL);
}

int comp_shell_init(struct comp_server* server)
{
    return wl_global_create(server->display, &ok_shell_v1_interface, 1, server, bind_shell) ? 0 : -1;
}
