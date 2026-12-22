/*
 * wl_compositor, wl_surface, wl_region, wl_callback and wl_subcompositor, the
 * damage-tracking pixman renderer and the software cursor plane.
 *
 * A commit copies the buffer's damaged part into the surface's image (all of
 * it when the size changes) and adds that part, at the surface's output
 * position, to the server's damage. A repaint composes the scene only inside
 * the damage: background, then every toplevel (its server-side frame, its
 * subsurfaces below it, itself, those above it) and popup from the bottom of
 * the stack. The damaged part of the scene and the cursor's old and new
 * rectangles are then copied to the scanout and the cursor drawn on top, so
 * the scene and its digests never contain the cursor. Frame callbacks of a
 * repaint are done at the vblank of its present (comp_frame_presented).
 */
#define _GNU_SOURCE
#include <errno.h>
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

int comp_surface_set_role(struct comp_surface *surface, enum comp_role role, struct wl_resource *error_resource,
                          uint32_t error_code)
{
    if (surface->role != COMP_ROLE_NONE && surface->role != role) {
        wl_resource_post_error(error_resource, error_code, "wl_surface@%u already has another role",
                               wl_resource_get_id(surface->resource));
        return -1;
    }
    surface->role = role;
    return 0;
}

/* Damage */

void comp_damage_rect(struct comp_server *server, int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0)
        return;
    pixman_region32_union_rect(&server->damage, &server->damage, x, y, (unsigned)width, (unsigned)height);
    comp_schedule_repaint(server);
}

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

static void damage_tree(struct comp_surface *surface)
{
    comp_damage_rect(surface->server, surface->x, surface->y, surface->width, surface->height);
    struct comp_subsurface *sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        if (sub->surface->mapped)
            damage_tree(sub->surface);
    }
}

void comp_damage_window(struct comp_surface *surface)
{
    int box[4];
    comp_window_box(surface, box);
    comp_damage_rect(surface->server, box[0], box[1], box[2], box[3]);
    damage_tree(surface);
}

struct comp_surface *comp_surface_root(struct comp_surface *surface)
{
    while (surface && surface->role == COMP_ROLE_SUBSURFACE)
        surface = surface->sub && surface->sub->parent ? surface->sub->parent : NULL;
    return surface;
}

/* Subsurfaces follow their parent: absolute positions from the parent's. */
static void update_positions(struct comp_surface *surface)
{
    struct comp_subsurface *sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        sub->surface->x = surface->x + sub->x;
        sub->surface->y = surface->y + sub->y;
        update_positions(sub->surface);
    }
}

void comp_surface_reposition(struct comp_surface *surface)
{
    update_positions(surface);
}

static int subsurface_synchronized(struct comp_surface *surface)
{
    for (; surface && surface->role == COMP_ROLE_SUBSURFACE && surface->sub; surface = surface->sub->parent)
        if (surface->sub->sync)
            return 1;
    return 0;
}

/* Subsurfaces are mapped while their parent is mapped and they have content. */
static void update_subsurface_mapping(struct comp_surface *surface)
{
    struct comp_subsurface *sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        struct comp_surface *child = sub->surface;
        int want = surface->mapped && child->image != NULL;
        if (want && !child->mapped) {
            child->mapped = 1;
            child->x = surface->x + sub->x;
            child->y = surface->y + sub->y;
            comp_log("OK_COMPOSITOR subsurface=mapped surface=%u parent=%u x=%d y=%d width=%d height=%d\n", child->id,
                     surface->id, sub->x, sub->y, child->width, child->height);
            damage_tree(child);
            child->content_changed = 1;
        } else if (!want && child->mapped) {
            damage_tree(child);
            child->mapped = 0;
            comp_log("OK_COMPOSITOR subsurface=unmapped surface=%u\n", child->id);
        }
        update_subsurface_mapping(child);
    }
}

/* Buffers */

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

/* Copies the damaged part of an shm buffer into `*image` (all of it when the
 * image is new or changes size or format) and narrows `damage` to what was
 * copied. Returns 0, or -1 after posting an error. */
static int copy_buffer(struct comp_surface *surface, struct wl_resource *buffer, pixman_image_t **image,
                       pixman_region32_t *damage)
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
    int whole = 0;
    if (*image && (pixman_image_get_width(*image) != width || pixman_image_get_height(*image) != height ||
                   pixman_image_get_format(*image) != code)) {
        pixman_image_unref(*image);
        *image = NULL;
    }
    if (!*image) {
        *image = pixman_image_create_bits(code, width, height, NULL, 0);
        if (!*image) {
            wl_client_post_no_memory(wl_resource_get_client(surface->resource));
            return -1;
        }
        whole = 1;
    }
    if (whole) {
        pixman_box32_t all = {0, 0, width, height};
        pixman_region32_reset(damage, &all);
    } else
        pixman_region32_intersect_rect(damage, damage, 0, 0, (unsigned)width, (unsigned)height);
    wl_shm_buffer_begin_access(shm);
    pixman_image_t *source = pixman_image_create_bits(code, width, height, wl_shm_buffer_get_data(shm), stride);
    if (source) {
        pixman_image_set_clip_region32(*image, damage);
        pixman_image_composite32(PIXMAN_OP_SRC, source, NULL, *image, 0, 0, 0, 0, 0, 0, width, height);
        pixman_image_set_clip_region32(*image, NULL);
        pixman_image_unref(source);
    }
    wl_shm_buffer_end_access(shm);
    wl_buffer_send_release(buffer);
    return source ? 0 : -1;
}

/* wl_surface */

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
}

/* Scale 1 and the normal transform: surface and buffer damage coincide. */
static void surface_damage(struct wl_client *client, struct wl_resource *resource, int32_t x, int32_t y,
                           int32_t width, int32_t height)
{
    (void)client;
    struct comp_surface *surface = comp_surface_from_resource(resource);
    if (width <= 0 || height <= 0)
        return;
    pixman_region32_union_rect(&surface->pending_damage, &surface->pending_damage, x, y, (unsigned)width,
                               (unsigned)height);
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

/* Makes `image` with `damage` (surface coordinates) the surface's current content. */
static void apply_content(struct comp_surface *surface, pixman_image_t *image, pixman_region32_t *damage,
                          int replaced)
{
    if (surface->mapped) {
        /* The old extent (a shrink exposes what was below) and the new damage. */
        if (replaced)
            comp_damage_rect(surface->server, surface->x, surface->y, surface->width, surface->height);
        pixman_box32_t *boxes;
        int count = 0;
        boxes = pixman_region32_rectangles(damage, &count);
        for (int i = 0; i < count; ++i)
            comp_damage_rect(surface->server, surface->x + boxes[i].x1, surface->y + boxes[i].y1,
                             boxes[i].x2 - boxes[i].x1, boxes[i].y2 - boxes[i].y1);
    }
    if (surface->image != image) {
        if (surface->image)
            pixman_image_unref(surface->image);
        surface->image = image;
    }
    int width = image ? pixman_image_get_width(image) : 0, height = image ? pixman_image_get_height(image) : 0;
    if (surface->mapped && (width != surface->width || height != surface->height))
        comp_damage_rect(surface->server, surface->x, surface->y, width, height);
    surface->width = width;
    surface->height = height;
    if (pixman_region32_not_empty(damage))
        surface->content_changed = 1;
}

static void apply_cached_children(struct comp_surface *surface);

/* The children's pending positions and cached states take effect with the
 * parent's commit (wl_subsurface.set_position, synchronized mode). */
static void commit_children(struct comp_surface *surface)
{
    struct comp_subsurface *sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        if (sub->position_pending) {
            if (sub->surface->mapped)
                damage_tree(sub->surface);
            sub->x = sub->pending_x;
            sub->y = sub->pending_y;
            sub->position_pending = 0;
        }
    }
    update_positions(surface);
    wl_list_for_each(sub, &surface->children, link)
    {
        if (sub->surface->mapped)
            damage_tree(sub->surface);
    }
    apply_cached_children(surface);
}

static void apply_cached_children(struct comp_surface *surface)
{
    struct comp_subsurface *sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        struct comp_surface *child = sub->surface;
        if (child->cached) {
            child->cached = 0;
            /* apply_content takes the cached image's reference (none when it is the current one). */
            apply_content(child, child->cached_image, &child->cached_damage, child->cached_image != child->image);
            child->cached_image = NULL;
            pixman_region32_clear(&child->cached_damage);
            wl_list_insert_list(child->frames.prev, &child->cached_frames);
            wl_list_init(&child->cached_frames);
        }
        commit_children(child);
    }
    update_subsurface_mapping(surface);
}

static void surface_commit(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    struct comp_surface *surface = comp_surface_from_resource(resource);
    struct comp_server *server = surface->server;
    int attached = surface->pending_attached;
    struct wl_resource *buffer = surface->pending_buffer;
    if (surface->xdg && attached && buffer && !surface->xdg->acked) {
        wl_resource_post_error(surface->xdg->resource, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER,
                               "buffer attached before the first configure was acknowledged");
        return;
    }
    surface->pending_attached = 0;
    set_pending_buffer(surface, NULL);
    pixman_region32_t damage;
    pixman_region32_init(&damage);
    pixman_region32_copy(&damage, &surface->pending_damage);
    pixman_region32_clear(&surface->pending_damage);
    if (surface->role == COMP_ROLE_SUBSURFACE && subsurface_synchronized(surface)) {
        /* Cached until the parent commits. cached_image is owned unless it
         * is the current image itself (no new buffer since). */
        if (!surface->cached) {
            surface->cached_image = surface->image;
            surface->cached = 1;
        }
        if (attached && buffer) {
            pixman_image_t *target = surface->cached_image != surface->image ? surface->cached_image : NULL;
            if (copy_buffer(surface, buffer, &target, &damage) != 0) {
                pixman_region32_fini(&damage);
                return;
            }
            surface->cached_image = target;
        } else if (attached) {
            if (surface->cached_image && surface->cached_image != surface->image)
                pixman_image_unref(surface->cached_image);
            surface->cached_image = NULL;
        }
        pixman_region32_union(&surface->cached_damage, &surface->cached_damage, &damage);
        wl_list_insert_list(surface->cached_frames.prev, &surface->pending_frames);
        wl_list_init(&surface->pending_frames);
        pixman_region32_fini(&damage);
        return;
    }
    if (attached) {
        if (buffer) {
            /* An extra reference: copy_buffer drops it when it replaces the image. */
            pixman_image_t *image = surface->image;
            if (image)
                pixman_image_ref(image);
            if (copy_buffer(surface, buffer, &image, &damage) != 0) {
                if (image && image == surface->image)
                    pixman_image_unref(image);
                pixman_region32_fini(&damage);
                return;
            }
            const int replaced = image != surface->image;
            if (!replaced && image)
                pixman_image_unref(image);
            apply_content(surface, image, &damage, replaced);
        } else if (surface->image) {
            if (surface->mapped)
                comp_damage_rect(server, surface->x, surface->y, surface->width, surface->height);
            pixman_image_unref(surface->image);
            surface->image = NULL;
            surface->width = surface->height = 0;
        }
    }
    pixman_region32_fini(&damage);
    wl_list_insert_list(surface->frames.prev, &surface->pending_frames);
    wl_list_init(&surface->pending_frames);
    if (surface->xdg && comp_xdg_commit(surface, attached))
        return;
    commit_children(surface);
    if (surface->role == COMP_ROLE_SUBSURFACE && surface->sub && surface->sub->parent)
        update_subsurface_mapping(surface->sub->parent);
    if (surface->role == COMP_ROLE_CURSOR)
        comp_cursor_changed(server);
    if (!wl_list_empty(&surface->frames))
        comp_schedule_repaint(server);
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

static void subsurface_detach(struct comp_subsurface *sub);

static void surface_resource_destroyed(struct wl_resource *resource)
{
    struct comp_surface *surface = comp_surface_from_resource(resource);
    struct comp_server *server = surface->server;
    if (surface->xdg)
        comp_xdg_surface_destroyed(surface);
    if (surface->sub)
        subsurface_detach(surface->sub);
    /* Orphaned children: their wl_subsurface objects stay inert. */
    struct comp_subsurface *sub, *next;
    wl_list_for_each_safe(sub, next, &surface->children, link)
    {
        if (sub->surface->mapped) {
            damage_tree(sub->surface);
            sub->surface->mapped = 0;
        }
        wl_list_remove(&sub->link);
        wl_list_init(&sub->link);
        sub->parent = NULL;
    }
    comp_surface_unmap(surface);
    comp_seat_surface_gone(server, surface);
    set_pending_buffer(surface, NULL);
    destroy_callbacks(&surface->pending_frames);
    destroy_callbacks(&surface->cached_frames);
    destroy_callbacks(&surface->frames);
    if (surface->cached_image && surface->cached_image != surface->image)
        pixman_image_unref(surface->cached_image);
    if (surface->image)
        pixman_image_unref(surface->image);
    pixman_region32_fini(&surface->pending_damage);
    pixman_region32_fini(&surface->cached_damage);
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
    pixman_region32_init(&surface->pending_damage);
    pixman_region32_init(&surface->cached_damage);
    wl_list_init(&surface->pending_frames);
    wl_list_init(&surface->cached_frames);
    wl_list_init(&surface->frames);
    wl_list_init(&surface->children);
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

/* wl_subcompositor and wl_subsurface */

static void subsurface_detach(struct comp_subsurface *sub)
{
    if (sub->surface) {
        if (sub->surface->mapped) {
            damage_tree(sub->surface);
            sub->surface->mapped = 0;
            comp_log("OK_COMPOSITOR subsurface=unmapped surface=%u\n", sub->surface->id);
        }
        sub->surface->sub = NULL;
    }
    if (sub->parent) {
        wl_list_remove(&sub->link);
        wl_list_init(&sub->link);
    }
    sub->parent = NULL;
    sub->surface = NULL;
}

static void subsurface_resource_destroyed(struct wl_resource *resource)
{
    struct comp_subsurface *sub = wl_resource_get_user_data(resource);
    if (!sub)
        return;
    subsurface_detach(sub);
    free(sub);
}

static void subsurface_set_position(struct wl_client *client, struct wl_resource *resource, int32_t x, int32_t y)
{
    (void)client;
    struct comp_subsurface *sub = wl_resource_get_user_data(resource);
    if (!sub || !sub->surface)
        return;
    sub->pending_x = x;
    sub->pending_y = y;
    sub->position_pending = 1;
}

static struct comp_subsurface *sibling(struct comp_subsurface *sub, struct wl_resource *reference)
{
    struct comp_surface *other = comp_surface_from_resource(reference);
    if (other == sub->parent)
        return NULL;
    if (!other->sub || other->sub->parent != sub->parent)
        return (struct comp_subsurface *)-1;
    return other->sub;
}

static void subsurface_restack(struct wl_resource *resource, struct wl_resource *reference, int above)
{
    struct comp_subsurface *sub = wl_resource_get_user_data(resource);
    if (!sub || !sub->surface || !sub->parent)
        return;
    struct comp_subsurface *other = sibling(sub, reference);
    if (other == (struct comp_subsurface *)-1) {
        wl_resource_post_error(resource, WL_SUBSURFACE_ERROR_BAD_SURFACE, "not a sibling or the parent");
        return;
    }
    wl_list_remove(&sub->link);
    if (!other) {
        /* Relative to the parent: just above it, or just below it. */
        sub->above = above;
        if (above)
            wl_list_insert(&sub->parent->children, &sub->link);
        else
            wl_list_insert(sub->parent->children.prev, &sub->link);
        if (!above) {
            /* Below the parent: before every child that is above it. */
            wl_list_remove(&sub->link);
            struct comp_subsurface *first_above = NULL, *child;
            wl_list_for_each(child, &sub->parent->children, link)
            {
                if (child->above) {
                    first_above = child;
                    break;
                }
            }
            wl_list_insert(first_above ? first_above->link.prev : sub->parent->children.prev, &sub->link);
        }
    } else {
        sub->above = other->above;
        wl_list_insert(above ? &other->link : other->link.prev, &sub->link);
    }
    if (sub->surface->mapped)
        damage_tree(sub->surface);
}

static void subsurface_place_above(struct wl_client *client, struct wl_resource *resource, struct wl_resource *reference)
{
    (void)client;
    subsurface_restack(resource, reference, 1);
}

static void subsurface_place_below(struct wl_client *client, struct wl_resource *resource, struct wl_resource *reference)
{
    (void)client;
    subsurface_restack(resource, reference, 0);
}

static void subsurface_set_sync(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    struct comp_subsurface *sub = wl_resource_get_user_data(resource);
    if (sub)
        sub->sync = 1;
}

static void subsurface_set_desync(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    struct comp_subsurface *sub = wl_resource_get_user_data(resource);
    if (!sub || !sub->surface)
        return;
    sub->sync = 0;
    if (!subsurface_synchronized(sub->surface) && sub->surface->cached && sub->parent) {
        /* A cached state applies when the surface becomes effectively desynchronized. */
        apply_cached_children(sub->parent);
    }
}

static const struct wl_subsurface_interface subsurface_implementation = {
    .destroy = destroy_resource,
    .set_position = subsurface_set_position,
    .place_above = subsurface_place_above,
    .place_below = subsurface_place_below,
    .set_sync = subsurface_set_sync,
    .set_desync = subsurface_set_desync,
};

static int is_ancestor(struct comp_surface *candidate, struct comp_surface *surface)
{
    for (struct comp_surface *s = surface; s; s = s->sub ? s->sub->parent : NULL)
        if (s == candidate)
            return 1;
    return 0;
}

static void subcompositor_get_subsurface(struct wl_client *client, struct wl_resource *resource, uint32_t id,
                                         struct wl_resource *surface_resource, struct wl_resource *parent_resource)
{
    struct comp_surface *surface = comp_surface_from_resource(surface_resource);
    struct comp_surface *parent = comp_surface_from_resource(parent_resource);
    if (surface->sub) {
        wl_resource_post_error(resource, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE, "surface is already a subsurface");
        return;
    }
    if (is_ancestor(surface, parent)) {
        wl_resource_post_error(resource, WL_SUBCOMPOSITOR_ERROR_BAD_PARENT, "parent would be its own ancestor");
        return;
    }
    if (comp_surface_set_role(surface, COMP_ROLE_SUBSURFACE, resource, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE) != 0)
        return;
    struct comp_subsurface *sub = calloc(1, sizeof(*sub));
    if (!sub) {
        wl_client_post_no_memory(client);
        return;
    }
    sub->resource = wl_resource_create(client, &wl_subsurface_interface, wl_resource_get_version(resource), id);
    if (!sub->resource) {
        free(sub);
        wl_client_post_no_memory(client);
        return;
    }
    sub->surface = surface;
    sub->parent = parent;
    sub->sync = 1;
    sub->above = 1;
    surface->sub = sub;
    wl_list_insert(parent->children.prev, &sub->link); /* topmost */
    wl_resource_set_implementation(sub->resource, &subsurface_implementation, sub, subsurface_resource_destroyed);
}

static const struct wl_subcompositor_interface subcompositor_implementation = {
    .destroy = destroy_resource,
    .get_subsurface = subcompositor_get_subsurface,
};

static void bind_subcompositor(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    struct wl_resource *resource = wl_resource_create(client, &wl_subcompositor_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &subcompositor_implementation, data, NULL);
}

int comp_subcompositor_init(struct comp_server *server)
{
    return wl_global_create(server->display, &wl_subcompositor_interface, 1, server, bind_subcompositor) ? 0 : -1;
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
    update_positions(surface);
    update_subsurface_mapping(surface);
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
    update_subsurface_mapping(surface);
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

/* Rendering */

static void fill(pixman_image_t *target, uint32_t rgb, int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0)
        return;
    pixman_color_t colour = {
        .red = (uint16_t)(((rgb >> 16) & 0xff) * 0x101),
        .green = (uint16_t)(((rgb >> 8) & 0xff) * 0x101),
        .blue = (uint16_t)((rgb & 0xff) * 0x101),
        .alpha = 0xffff,
    };
    pixman_image_t *solid = pixman_image_create_solid_fill(&colour);
    pixman_image_composite32(PIXMAN_OP_SRC, solid, NULL, target, 0, 0, 0, 0, x, y, width, height);
    pixman_image_unref(solid);
}

static void draw_tree(pixman_image_t *target, struct comp_surface *surface)
{
    struct comp_subsurface *sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        if (!sub->above && sub->surface->mapped)
            draw_tree(target, sub->surface);
    }
    if (surface->image) {
        pixman_op_t op = pixman_image_get_format(surface->image) == PIXMAN_x8r8g8b8 ? PIXMAN_OP_SRC : PIXMAN_OP_OVER;
        pixman_image_composite32(op, surface->image, NULL, target, 0, 0, 0, 0, surface->x, surface->y, surface->width,
                                 surface->height);
    }
    wl_list_for_each(sub, &surface->children, link)
    {
        if (sub->above && sub->surface->mapped)
            draw_tree(target, sub->surface);
    }
}

/* A server-side frame: border, title bar (focus colour) and a close box. */
static void draw_frame(struct comp_server *server, pixman_image_t *target, struct comp_surface *surface)
{
    int box[4];
    comp_window_box(surface, box);
    fill(target, COMP_BORDER_COLOUR, box[0], box[1], box[2], box[3]);
    uint32_t title = server->seat.keyboard_focus == surface ? COMP_TITLE_FOCUSED : COMP_TITLE_UNFOCUSED;
    fill(target, title, surface->x, surface->y - COMP_TITLE_HEIGHT, surface->width, COMP_TITLE_HEIGHT);
    if (surface->width > 24)
        fill(target, 0x00c04040u, surface->x + surface->width - 18, surface->y - COMP_TITLE_HEIGHT + 6, 12, 12);
}

static void clip_box(struct comp_server *server, int box[4])
{
    int x0 = box[0] < 0 ? 0 : box[0], y0 = box[1] < 0 ? 0 : box[1];
    int x1 = box[0] + box[2], y1 = box[1] + box[3];
    if (x1 > (int)server->width)
        x1 = (int)server->width;
    if (y1 > (int)server->height)
        y1 = (int)server->height;
    box[0] = x0;
    box[1] = y0;
    box[2] = x1 > x0 ? x1 - x0 : 0;
    box[3] = y1 > y0 ? y1 - y0 : 0;
}

static void cursor_image(struct comp_server *server, pixman_image_t **image, int *hx, int *hy)
{
    struct comp_seat *seat = &server->seat;
    if (seat->cursor_surface && seat->cursor_surface->image) {
        *image = seat->cursor_surface->image;
        *hx = seat->cursor_hotspot_x;
        *hy = seat->cursor_hotspot_y;
    } else {
        *image = server->default_cursor;
        *hx = 1;
        *hy = 1;
    }
}

/* Content digests of surfaces whose content changed, from the scene. */
static void report_contents(struct comp_server *server)
{
    struct comp_surface *surface;
    wl_list_for_each(surface, &server->surfaces, link)
    {
        if (!surface->content_changed)
            continue;
        surface->content_changed = 0;
        if (!surface->mapped || surface->role == COMP_ROLE_CURSOR || !surface->image)
            continue;
        int box[4] = {surface->x, surface->y, surface->width, surface->height};
        clip_box(server, box);
        if (!box[2] || !box[3])
            continue;
        comp_log("OK_COMPOSITOR content surface=%u frame=%u rect=%d,%d,%dx%d digest=0x%08x\n", surface->id,
                 server->frame_serial, box[0], box[1], box[2], box[3],
                 frame_digest_rect(server->scene_pixels, server->width, (uint32_t)box[0], (uint32_t)box[1],
                                   (uint32_t)box[2], (uint32_t)box[3]));
    }
}

static uint32_t pending_damage_box[4], pending_damage_rects, pending_damage_digest, pending_frame_digest;
static int32_t pending_pointer[2];

void comp_repaint(struct comp_server *server)
{
    struct comp_surface *surface;
    /* Those of a frame whose vblank never came go with this one. */
    int callbacks = !wl_list_empty(&server->presenting);
    wl_list_for_each(surface, &server->surfaces, link)
    {
        if (!wl_list_empty(&surface->frames))
            callbacks = 1;
    }
    server->repaint_needed = 0;
    pixman_region32_intersect_rect(&server->damage, &server->damage, 0, 0, server->width, server->height);
    int scene_damaged = pixman_region32_not_empty(&server->damage);
    if (!scene_damaged && !server->cursor_changed && !callbacks)
        return;
    /* 1. The scene, inside the damage only. */
    if (scene_damaged) {
        pixman_image_set_clip_region32(server->scene, &server->damage);
        fill(server->scene, server->background, 0, 0, (int)server->width, (int)server->height);
        wl_list_for_each(surface, &server->stack, stack_link)
        {
            if (surface->role == COMP_ROLE_TOPLEVEL && surface->xdg && surface->xdg->ssd)
                draw_frame(server, server->scene, surface);
            draw_tree(server->scene, surface);
        }
        pixman_image_set_clip_region32(server->scene, NULL);
    }
    pixman_box32_t *extents = pixman_region32_extents(&server->damage);
    int count = 0;
    pixman_region32_rectangles(&server->damage, &count);
    pending_damage_rects = (uint32_t)count;
    pending_damage_box[0] = scene_damaged ? (uint32_t)extents->x1 : 0;
    pending_damage_box[1] = scene_damaged ? (uint32_t)extents->y1 : 0;
    pending_damage_box[2] = scene_damaged ? (uint32_t)(extents->x2 - extents->x1) : 0;
    pending_damage_box[3] = scene_damaged ? (uint32_t)(extents->y2 - extents->y1) : 0;
    pending_damage_digest =
        scene_damaged ? frame_digest_rect(server->scene_pixels, server->width, pending_damage_box[0],
                                          pending_damage_box[1], pending_damage_box[2], pending_damage_box[3])
                      : 0;
    pending_frame_digest = frame_digest_rect(server->scene_pixels, server->width, 0, 0, server->width, server->height);
    ++server->frame_serial;
    report_contents(server);
    /* 2. The scanout: damaged scene, the cursor's old and new rectangles, the cursor. */
    pixman_region32_t copy;
    pixman_region32_init(&copy);
    pixman_region32_copy(&copy, &server->damage);
    if (server->cursor_drawn)
        pixman_region32_union_rect(&copy, &copy, server->cursor_rect[0], server->cursor_rect[1],
                                   (unsigned)server->cursor_rect[2], (unsigned)server->cursor_rect[3]);
    pixman_image_t *cursor = NULL;
    int hx = 0, hy = 0;
    cursor_image(server, &cursor, &hx, &hy);
    int px = wl_fixed_to_int(server->seat.pointer_x), py = wl_fixed_to_int(server->seat.pointer_y);
    pending_pointer[0] = px;
    pending_pointer[1] = py;
    int show = cursor && !server->seat.cursor_hidden;
    int32_t rect[4] = {px - hx, py - hy, cursor ? pixman_image_get_width(cursor) : 0,
                       cursor ? pixman_image_get_height(cursor) : 0};
    if (show)
        pixman_region32_union_rect(&copy, &copy, rect[0], rect[1], (unsigned)rect[2], (unsigned)rect[3]);
    pixman_region32_intersect_rect(&copy, &copy, 0, 0, server->width, server->height);
    pixman_image_set_clip_region32(server->frame, &copy);
    pixman_image_composite32(PIXMAN_OP_SRC, server->scene, NULL, server->frame, 0, 0, 0, 0, 0, 0, (int)server->width,
                             (int)server->height);
    if (show)
        pixman_image_composite32(PIXMAN_OP_OVER, cursor, NULL, server->frame, 0, 0, 0, 0, rect[0], rect[1], rect[2],
                                 rect[3]);
    pixman_image_set_clip_region32(server->frame, NULL);
    pixman_region32_fini(&copy);
    server->cursor_drawn = show;
    memcpy(server->cursor_rect, rect, sizeof(rect));
    server->cursor_changed = 0;
    pixman_region32_clear(&server->damage);
    /* 3. Present; frame callbacks complete at its vblank. */
    wl_list_for_each(surface, &server->surfaces, link)
    {
        wl_list_insert_list(server->presenting.prev, &surface->frames);
        wl_list_init(&surface->frames);
    }
    server->present_pending = 1;
    if (backend_present(server) != 0) {
        comp_log("OK_COMPOSITOR fail=present errno=%d\n", errno);
        server->quit = 1;
    }
}

void comp_frame_presented(struct comp_server *server, uint64_t sequence, uint32_t time_ms)
{
    ++server->presents;
    if (server->frame_serial <= 400 || server->frame_serial % 600 == 0)
        comp_log("OK_COMPOSITOR frame=%u sequence=%llu damage=%u,%u,%ux%u rects=%u damage_digest=0x%08x "
                 "frame_digest=0x%08x pointer=%d,%d\n",
                 server->frame_serial, (unsigned long long)sequence, pending_damage_box[0], pending_damage_box[1],
                 pending_damage_box[2], pending_damage_box[3], pending_damage_rects, pending_damage_digest,
                 pending_frame_digest, pending_pointer[0], pending_pointer[1]);
    struct wl_resource *callback, *next;
    wl_resource_for_each_safe(callback, next, &server->presenting)
    {
        wl_callback_send_done(callback, time_ms);
        wl_resource_destroy(callback);
    }
    server->present_pending = 0;
}

/* The cursor plane */

/* The built-in arrow: 12x18, a black outline around a white body, the hot
 * spot at (1,1). */
int comp_cursor_init(struct comp_server *server)
{
    static const char *shape[] = {
        "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ", "X....X      ",
        "X.....X     ", "X......X    ", "X.......X   ", "X........X  ", "X.........X ", "X......XXXXX",
        "X...X..X    ", "X..XX..X    ", "X.X  X..X   ", "XX   X..X   ", "X     X..X  ", "      XXXX  ",
    };
    pixman_image_t *image = pixman_image_create_bits(PIXMAN_a8r8g8b8, 12, 18, NULL, 0);
    if (!image)
        return -1;
    uint32_t *pixels = pixman_image_get_data(image);
    int stride = pixman_image_get_stride(image) / 4;
    for (int y = 0; y < 18; ++y)
        for (int x = 0; x < 12; ++x)
            pixels[y * stride + x] = shape[y][x] == 'X' ? 0xff000000u : shape[y][x] == '.' ? 0xffffffffu : 0;
    server->default_cursor = image;
    return 0;
}

void comp_cursor_changed(struct comp_server *server)
{
    pixman_image_t *image = NULL;
    int hx = 0, hy = 0;
    cursor_image(server, &image, &hx, &hy);
    int width = image ? pixman_image_get_width(image) : 0, height = image ? pixman_image_get_height(image) : 0;
    uint32_t digest = image ? frame_digest_rect(pixman_image_get_data(image), (uint32_t)pixman_image_get_stride(image) / 4,
                                                0, 0, (uint32_t)width, (uint32_t)height)
                            : 0;
    struct comp_seat *seat = &server->seat;
    int client = seat->cursor_surface && seat->cursor_surface->image;
    comp_log("OK_COMPOSITOR cursor=%s surface=%u size=%dx%d hotspot=%d,%d digest=0x%08x\n",
             seat->cursor_hidden ? "hidden" : client ? "surface" : "default",
             client ? seat->cursor_surface->id : 0, width, height, hx, hy, digest);
    server->cursor_changed = 1;
    comp_schedule_repaint(server);
}
