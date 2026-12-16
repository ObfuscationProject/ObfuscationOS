/*
 * wl_compositor, wl_surface, wl_region and wl_callback, and the pixman
 * renderer that composes mapped surfaces into the shared frame.
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "compositor.h"
#include "xdg-shell-server-protocol.h"

static void destroy_resource(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

/* Regions: accepted and ignored. Opaque regions are an optimization this
 * renderer does not use; input regions are not honoured yet (the whole
 * surface takes input). */
static void region_add(struct wl_client *client, struct wl_resource *resource, int32_t x, int32_t y, int32_t width,
                       int32_t height)
{
    (void)client, (void)resource, (void)x, (void)y, (void)width, (void)height;
}

static const struct wl_region_interface region_implementation = {
    .destroy = destroy_resource,
    .add = region_add,
    .subtract = region_add,
};

struct comp_surface *comp_surface_from_resource(struct wl_resource *resource)
{
    return wl_resource_get_user_data(resource);
}

static void pending_buffer_destroyed(struct wl_listener *listener, void *data)
{
    (void)data;
    struct comp_surface *surface = wl_container_of(listener, surface, pending_buffer_destroy);
    surface->pending_buffer = NULL;
    wl_list_remove(&surface->pending_buffer_destroy.link);
    wl_list_init(&surface->pending_buffer_destroy.link);
}

static void set_pending_buffer(struct comp_surface *surface, struct wl_resource *buffer)
{
    if (surface->pending_buffer) {
        wl_list_remove(&surface->pending_buffer_destroy.link);
        wl_list_init(&surface->pending_buffer_destroy.link);
    }
    surface->pending_buffer = buffer;
    if (buffer)
        wl_resource_add_destroy_listener(buffer, &surface->pending_buffer_destroy);
}

static void surface_attach(struct wl_client *client, struct wl_resource *resource, struct wl_resource *buffer,
                           int32_t x, int32_t y)
{
    (void)client;
    struct comp_surface *surface = comp_surface_from_resource(resource);
    if ((x || y) && wl_resource_get_version(resource) >= WL_SURFACE_OFFSET_SINCE_VERSION) {
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_OFFSET, "attach offset must be 0 since version 5");
        return;
    }
    set_pending_buffer(surface, buffer);
    surface->pending_attached = 1;
    surface->pending_dx = x;
    surface->pending_dy = y;
}

static void surface_damage(struct wl_client *client, struct wl_resource *resource, int32_t x, int32_t y,
                           int32_t width, int32_t height)
{
    /* The whole surface is recomposed on every repaint. */
    (void)client, (void)resource, (void)x, (void)y, (void)width, (void)height;
}

static void callback_unlink(struct wl_resource *resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

static void surface_frame(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct comp_surface *surface = comp_surface_from_resource(resource);
    struct wl_resource *callback = wl_resource_create(client, &wl_callback_interface, 1, id);
    if (!callback) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(callback, NULL, NULL, callback_unlink);
    wl_list_insert(surface->pending_frames.prev, wl_resource_get_link(callback));
}

static void surface_set_region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *region)
{
    (void)client, (void)resource, (void)region;
}

/* Copies an shm buffer into the surface's own image. Returns 0, or -1 after
 * posting an error on the buffer's client. */
static int surface_take_buffer(struct comp_surface *surface, struct wl_resource *buffer)
{
    struct wl_shm_buffer *shm = wl_shm_buffer_get(buffer);
    if (!shm) {
        wl_resource_post_error(surface->resource, WL_DISPLAY_ERROR_INVALID_OBJECT,
                               "only wl_shm buffers are supported");
        return -1;
    }
    uint32_t format = wl_shm_buffer_get_format(shm);
    pixman_format_code_t code;
    if (format == WL_SHM_FORMAT_ARGB8888)
        code = PIXMAN_a8r8g8b8;
    else if (format == WL_SHM_FORMAT_XRGB8888)
        code = PIXMAN_x8r8g8b8;
    else {
        wl_resource_post_error(buffer, WL_SHM_ERROR_INVALID_FORMAT, "unsupported shm format");
        return -1;
    }
    int width = wl_shm_buffer_get_width(shm), height = wl_shm_buffer_get_height(shm);
    int stride = wl_shm_buffer_get_stride(shm);
    if (surface->image && (surface->width != width || surface->height != height ||
                           pixman_image_get_format(surface->image) != code)) {
        pixman_image_unref(surface->image);
        surface->image = NULL;
    }
    if (!surface->image) {
        surface->image = pixman_image_create_bits(code, width, height, NULL, 0);
        if (!surface->image) {
            wl_client_post_no_memory(wl_resource_get_client(surface->resource));
            return -1;
        }
    }
    wl_shm_buffer_begin_access(shm);
    pixman_image_t *source = pixman_image_create_bits(code, width, height, wl_shm_buffer_get_data(shm), stride);
    if (source) {
        pixman_image_composite32(PIXMAN_OP_SRC, source, NULL, surface->image, 0, 0, 0, 0, 0, 0, width, height);
        pixman_image_unref(source);
    }
    wl_shm_buffer_end_access(shm);
    surface->width = width;
    surface->height = height;
    wl_buffer_send_release(buffer);
    return source ? 0 : -1;
}

static void surface_commit(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    struct comp_surface *surface = comp_surface_from_resource(resource);
    int attached = surface->pending_attached;
    struct wl_resource *buffer = surface->pending_buffer;
    if (surface->xdg && attached && buffer && !surface->xdg->acked) {
        wl_resource_post_error(surface->xdg->resource, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER,
                               "buffer attached before the first configure was acknowledged");
        return;
    }
    if (attached) {
        surface->pending_attached = 0;
        set_pending_buffer(surface, NULL);
        if (buffer) {
            if (surface_take_buffer(surface, buffer) != 0)
                return;
        } else if (surface->image) {
            pixman_image_unref(surface->image);
            surface->image = NULL;
            surface->width = surface->height = 0;
        }
    }
    wl_list_insert_list(surface->frames.prev, &surface->pending_frames);
    wl_list_init(&surface->pending_frames);
    if (surface->xdg && comp_xdg_commit(surface, attached))
        return;
    if (surface->mapped || !wl_list_empty(&surface->frames))
        comp_schedule_repaint(surface->server);
}

static void surface_set_buffer_transform(struct wl_client *client, struct wl_resource *resource, int32_t transform)
{
    (void)client;
    if (transform != WL_OUTPUT_TRANSFORM_NORMAL)
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_TRANSFORM, "only the normal transform is supported");
}

static void surface_set_buffer_scale(struct wl_client *client, struct wl_resource *resource, int32_t scale)
{
    (void)client;
    if (scale != 1)
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_SCALE, "only scale 1 is supported");
}

static void surface_offset(struct wl_client *client, struct wl_resource *resource, int32_t x, int32_t y)
{
    (void)client, (void)resource, (void)x, (void)y;
}

static const struct wl_surface_interface surface_implementation = {
    .destroy = destroy_resource,
    .attach = surface_attach,
    .damage = surface_damage,
    .frame = surface_frame,
    .set_opaque_region = surface_set_region,
    .set_input_region = surface_set_region,
    .commit = surface_commit,
    .set_buffer_transform = surface_set_buffer_transform,
    .set_buffer_scale = surface_set_buffer_scale,
    .damage_buffer = surface_damage,
    .offset = surface_offset,
};

static void destroy_callbacks(struct wl_list *list)
{
    struct wl_resource *callback, *next;
    wl_resource_for_each_safe(callback, next, list) wl_resource_destroy(callback);
}

static void surface_resource_destroyed(struct wl_resource *resource)
{
    struct comp_surface *surface = comp_surface_from_resource(resource);
    struct comp_server *server = surface->server;
    if (surface->xdg)
        comp_xdg_surface_destroyed(surface);
    comp_surface_unmap(surface);
    comp_seat_surface_gone(server, surface);
    set_pending_buffer(surface, NULL);
    destroy_callbacks(&surface->pending_frames);
    destroy_callbacks(&surface->frames);
    if (surface->image)
        pixman_image_unref(surface->image);
    wl_list_remove(&surface->link);
    free(surface);
}

static void compositor_create_surface(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct comp_server *server = wl_resource_get_user_data(resource);
    struct comp_surface *surface = calloc(1, sizeof(*surface));
    if (!surface) {
        wl_client_post_no_memory(client);
        return;
    }
    surface->resource = wl_resource_create(client, &wl_surface_interface, wl_resource_get_version(resource), id);
    if (!surface->resource) {
        free(surface);
        wl_client_post_no_memory(client);
        return;
    }
    surface->server = server;
    surface->id = ++server->next_surface_id;
    surface->pending_buffer_destroy.notify = pending_buffer_destroyed;
    wl_list_init(&surface->pending_buffer_destroy.link);
    wl_list_init(&surface->pending_frames);
    wl_list_init(&surface->frames);
    wl_list_init(&surface->stack_link);
    wl_list_insert(&server->surfaces, &surface->link);
    wl_resource_set_implementation(surface->resource, &surface_implementation, surface, surface_resource_destroyed);
}

static void compositor_create_region(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct wl_resource *region = wl_resource_create(client, &wl_region_interface, 1, id);
    (void)resource;
    if (!region) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(region, &region_implementation, NULL, NULL);
}

static const struct wl_compositor_interface compositor_implementation = {
    .create_surface = compositor_create_surface,
    .create_region = compositor_create_region,
};

static void bind_compositor(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    struct wl_resource *resource = wl_resource_create(client, &wl_compositor_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &compositor_implementation, data, NULL);
}

int comp_surface_init(struct comp_server *server)
{
    return wl_global_create(server->display, &wl_compositor_interface, 5, server, bind_compositor) ? 0 : -1;
}

void comp_surface_map(struct comp_surface *surface)
{
    struct comp_server *server = surface->server;
    if (surface->mapped)
        return;
    /* Toplevels open centred on the output. */
    surface->x = ((int)server->width - surface->width) / 2;
    surface->y = ((int)server->height - surface->height) / 2;
    surface->mapped = 1;
    wl_list_insert(server->stack.prev, &surface->stack_link);
    comp_log("OK_COMPOSITOR toplevel=mapped surface=%u title=%s app_id=%s x=%d y=%d width=%d height=%d\n",
             surface->id, surface->xdg && surface->xdg->title[0] ? surface->xdg->title : "-",
             surface->xdg && surface->xdg->app_id[0] ? surface->xdg->app_id : "-", surface->x, surface->y,
             surface->width, surface->height);
    comp_seat_focus_keyboard(server, surface);
    comp_seat_pointer_update(server, comp_now_ms());
    comp_schedule_repaint(server);
}

void comp_surface_unmap(struct comp_surface *surface)
{
    struct comp_server *server = surface->server;
    if (!surface->mapped)
        return;
    surface->mapped = 0;
    wl_list_remove(&surface->stack_link);
    wl_list_init(&surface->stack_link);
    comp_log("OK_COMPOSITOR toplevel=unmapped surface=%u\n", surface->id);
    comp_seat_surface_gone(server, surface);
    if (!wl_list_empty(&server->stack)) {
        struct comp_surface *top = wl_container_of(server->stack.prev, top, stack_link);
        comp_seat_focus_keyboard(server, top);
    }
    comp_seat_pointer_update(server, comp_now_ms());
    comp_schedule_repaint(server);
}

void comp_raise(struct comp_surface *surface)
{
    struct comp_server *server = surface->server;
    if (!surface->mapped || server->stack.prev == &surface->stack_link)
        return;
    wl_list_remove(&surface->stack_link);
    wl_list_insert(server->stack.prev, &surface->stack_link);
    comp_schedule_repaint(server);
}

struct comp_surface *comp_surface_at(struct comp_server *server, wl_fixed_t x, wl_fixed_t y)
{
    int px = wl_fixed_to_int(x), py = wl_fixed_to_int(y);
    struct comp_surface *surface;
    wl_list_for_each_reverse(surface, &server->stack, stack_link)
    {
        if (px >= surface->x && py >= surface->y && px < surface->x + surface->width &&
            py < surface->y + surface->height)
            return surface;
    }
    return NULL;
}

void comp_repaint(struct comp_server *server)
{
    pixman_color_t colour = {
        .red = (uint16_t)(((server->background >> 16) & 0xff) * 0x101),
        .green = (uint16_t)(((server->background >> 8) & 0xff) * 0x101),
        .blue = (uint16_t)((server->background & 0xff) * 0x101),
        .alpha = 0xffff,
    };
    pixman_image_t *fill = pixman_image_create_solid_fill(&colour);
    pixman_image_composite32(PIXMAN_OP_SRC, fill, NULL, server->frame, 0, 0, 0, 0, 0, 0, (int)server->width,
                             (int)server->height);
    pixman_image_unref(fill);
    struct comp_surface *surface, *top = NULL;
    wl_list_for_each(surface, &server->stack, stack_link)
    {
        if (!surface->image)
            continue;
        pixman_op_t op = pixman_image_get_format(surface->image) == PIXMAN_x8r8g8b8 ? PIXMAN_OP_SRC : PIXMAN_OP_OVER;
        pixman_image_composite32(op, surface->image, NULL, server->frame, 0, 0, 0, 0, surface->x, surface->y,
                                 surface->width, surface->height);
        top = surface;
    }
    /* Report the topmost toplevel's rectangle, clipped to the output. */
    uint32_t rect[4] = {0, 0, 0, 0};
    if (top) {
        int x0 = top->x < 0 ? 0 : top->x, y0 = top->y < 0 ? 0 : top->y;
        int x1 = top->x + top->width, y1 = top->y + top->height;
        if (x1 > (int)server->width)
            x1 = (int)server->width;
        if (y1 > (int)server->height)
            y1 = (int)server->height;
        if (x1 > x0 && y1 > y0) {
            rect[0] = (uint32_t)x0;
            rect[1] = (uint32_t)y0;
            rect[2] = (uint32_t)(x1 - x0);
            rect[3] = (uint32_t)(y1 - y0);
        }
    }
    uint32_t pitch_pixels = server->pitch / 4;
    server->pending_rect_digest =
        rect[2] ? oksb_digest_rect(server->frame_pixels, pitch_pixels, rect[0], rect[1], rect[2], rect[3]) : 0;
    server->pending_frame_digest = oksb_digest_rect(server->frame_pixels, pitch_pixels, 0, 0, server->width,
                                                    server->height);
    memcpy(server->pending_rect, rect, sizeof(rect));
    wl_list_for_each(surface, &server->surfaces, link)
    {
        wl_list_insert_list(server->presenting.prev, &surface->frames);
        wl_list_init(&surface->frames);
    }
    server->repaint_needed = 0;
    server->present_pending = 1;
    ++server->frame_serial;
    struct oksb_record record;
    memset(&record, 0, sizeof(record));
    record.type = OKSB_PRESENT;
    record.serial = server->frame_serial;
    memcpy(record.arg, rect, sizeof(rect));
    size_t sent = 0;
    while (sent < sizeof(record)) {
        /* write(), not send(): the Linux personality routes send/sendto for
         * IP sockets only. SIGPIPE is ignored (main.c). */
        ssize_t count = write(server->bridge_fd, (const char *)&record + sent, sizeof(record) - sent);
        if (count <= 0) {
            comp_log("OK_COMPOSITOR fail=bridge-send\n");
            server->quit = 1;
            return;
        }
        sent += (size_t)count;
    }
}

void comp_frame_presented(struct comp_server *server, uint32_t time_ms)
{
    struct wl_resource *callback, *next;
    wl_resource_for_each_safe(callback, next, &server->presenting)
    {
        wl_callback_send_done(callback, time_ms);
        wl_resource_destroy(callback);
    }
    server->present_pending = 0;
}
