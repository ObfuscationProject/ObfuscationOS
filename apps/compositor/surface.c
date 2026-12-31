/*
 * wl_compositor, wl_surface, wl_region, wl_callback and wl_subcompositor.
 *
 * A commit copies the buffer's damaged part into the surface's image (all of
 * it when the size changes) and adds that part, at the surface's output
 * position, to the server's damage (render.c recomposes it). Mapping and
 * stacking of windows are window.c's.
 */
#define _GNU_SOURCE
#include "compositor.h"
#ifndef OK_WAYLAND_BRIDGE
#include "ok-shell-v1-server-protocol.h"
#endif
#include "text_input.h"
#include "xdg-shell-server-protocol.h"

#include <errno.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

#ifdef OK_WAYLAND_BRIDGE
struct child_state
{
    uint32_t id;
    uint64_t generation;
    int x, y, move, above;
};

struct saved_commit
{
    struct wl_list link, frames;
    uint64_t generation;
    pixman_region32_t damage, input;
    pixman_image_t* image;
    int attached, has_input, order, count;
    struct child_state children[];
};

static size_t region_bytes(const pixman_region32_t* region)
{
    /* Inline boxes and Pixman's shared empty region have no allocation. */
    return region->data && region->data->size > 0 ? sizeof(*region->data) + region->data->size * sizeof(pixman_box32_t)
                                                  : 0;
}

static void track_region(struct wl_resource* resource, pixman_region32_t* region, size_t old)
{
    if (!bridge_storage(resource, old, region_bytes(region)))
    {
        pixman_region32_clear(region);
    }
    else if (pixman_region32_n_rects(region) > 512)
    {
        wl_client_post_implementation_error(wl_resource_get_client(resource), "too many region rectangles");
    }
}

static void release_region(struct wl_resource* resource, pixman_region32_t* region)
{
    bridge_storage(resource, region_bytes(region), 0);
    pixman_region32_clear(region);
}

static pixman_image_t* previous_image(struct comp_surface* surface)
{
    struct saved_commit* saved;
    wl_list_for_each_reverse(saved, &surface->commits, link) if (saved->attached) return saved->image;
    return surface->image;
}
#endif

static void destroy_resource(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

/* Surface coordinates outside any supported buffer cannot receive input. */
static void region_change(struct wl_resource* resource, int32_t x, int32_t y, int32_t w, int32_t h, int add)
{
    pixman_region32_t* region = wl_resource_get_user_data(resource);
    int64_t right = (int64_t)x + w, bottom = (int64_t)y + h;
    if (x < 0)
    {
        x = 0;
    }
    if (y < 0)
    {
        y = 0;
    }
    if (right > COMP_MAX_SIZE)
    {
        right = COMP_MAX_SIZE;
    }
    if (bottom > COMP_MAX_SIZE)
    {
        bottom = COMP_MAX_SIZE;
    }
    if (right <= x || bottom <= y)
    {
        return;
    }
    pixman_region32_t r;
    pixman_region32_init_rect(&r, x, y, right - x, bottom - y);
#ifdef OK_WAYLAND_BRIDGE
    size_t old = region_bytes(region);
#endif
    int ok = add ? pixman_region32_union(region, region, &r) : pixman_region32_subtract(region, region, &r);
    pixman_region32_fini(&r);
#ifdef OK_WAYLAND_BRIDGE
    track_region(resource, region, old);
#else
    ok = ok && pixman_region32_n_rects(region) <= 512;
#endif
    if (!ok)
    {
        wl_resource_post_no_memory(resource);
    }
}

static void region_add(
    struct wl_client* client,
    struct wl_resource* resource,
    int32_t x,
    int32_t y,
    int32_t w,
    int32_t h
)
{
    (void)client;
    region_change(resource, x, y, w, h, 1);
}

static void region_subtract(
    struct wl_client* client,
    struct wl_resource* resource,
    int32_t x,
    int32_t y,
    int32_t w,
    int32_t h
)
{
    (void)client;
    region_change(resource, x, y, w, h, 0);
}

static void region_destroyed(struct wl_resource* resource)
{
    pixman_region32_t* region = wl_resource_get_user_data(resource);
#ifdef OK_WAYLAND_BRIDGE
    release_region(resource, region);
    bridge_storage(resource, sizeof(*region), 0);
#endif
    pixman_region32_fini(region);
    free(region);
}

static const struct wl_region_interface region_implementation = {
    .destroy = destroy_resource,
    .add = region_add,
    .subtract = region_subtract,
};

struct comp_surface* comp_surface_from_resource(struct wl_resource* resource)
{
    return wl_resource_get_user_data(resource);
}

int comp_surface_set_role(
    struct comp_surface* surface,
    enum comp_role role,
    struct wl_resource* error_resource,
    uint32_t error_code
)
{
    if (surface->role != COMP_ROLE_NONE && surface->role != role)
    {
        wl_resource_post_error(
            error_resource,
            error_code,
            "wl_surface@%u already has another role",
            wl_resource_get_id(surface->resource)
        );
        return -1;
    }
    surface->role = role;
    return 0;
}

/* Damage */

void comp_damage_rect(struct comp_server* server, int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0)
    {
        return;
    }
    pixman_region32_union_rect(&server->damage, &server->damage, x, y, (unsigned)width, (unsigned)height);
    comp_schedule_repaint(server);
}

void comp_damage_all(struct comp_server* server)
{
    comp_damage_rect(server, 0, 0, (int)server->width, (int)server->height);
}

/* Part of a surface, in output coordinates; hidden surfaces damage nothing. */
static void surface_damage_output(struct comp_surface* surface, int x, int y, int width, int height)
{
    if (comp_surface_visible(surface))
    {
#ifdef OK_WAYLAND_BRIDGE
        bridge_damage(surface, x, y, width, height);
#else
        comp_damage_rect(surface->server, x, y, width, height);
#endif
    }
}

void comp_surface_damage_tree(struct comp_surface* surface)
{
    surface_damage_output(surface, surface->x, surface->y, surface->width, surface->height);
    struct comp_subsurface* sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        if (sub->surface->mapped)
        {
            comp_surface_damage_tree(sub->surface);
        }
    }
}

struct comp_surface* comp_surface_root(struct comp_surface* surface)
{
    while (surface && surface->role == COMP_ROLE_SUBSURFACE)
    {
        surface = surface->sub && surface->sub->parent ? surface->sub->parent : NULL;
    }
    return surface;
}

static int contains(struct comp_surface* surface, int x, int y)
{
    return surface->mapped && surface->image && x >= surface->x && y >= surface->y && x < surface->x + surface->width
           && y < surface->y + surface->height
           && pixman_region32_contains_point(&surface->input, x - surface->x, y - surface->y, NULL);
}

/* Hit test of one tree: children above, the surface, children below. */
struct comp_surface* comp_tree_at(struct comp_surface* surface, int x, int y)
{
    struct comp_subsurface* sub;
    wl_list_for_each_reverse(sub, &surface->children, link)
    {
        if (!sub->above)
        {
            continue;
        }
        struct comp_surface* hit = comp_tree_at(sub->surface, x, y);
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
        struct comp_surface* hit = comp_tree_at(sub->surface, x, y);
        if (hit)
        {
            return hit;
        }
    }
    return NULL;
}

/* Subsurfaces follow their parent: absolute positions from the parent's. */
void comp_surface_reposition(struct comp_surface* surface)
{
    struct comp_subsurface* sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        sub->surface->x = surface->x + sub->x;
        sub->surface->y = surface->y + sub->y;
        comp_surface_reposition(sub->surface);
    }
}

static int subsurface_synchronized(struct comp_surface* surface)
{
    for (; surface && surface->role == COMP_ROLE_SUBSURFACE && surface->sub; surface = surface->sub->parent)
    {
        if (surface->sub->sync)
        {
            return 1;
        }
    }
    return 0;
}

/* Subsurfaces are mapped while their parent is mapped and they have content. */
void comp_surface_map_children(struct comp_surface* surface)
{
    struct comp_subsurface* sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        struct comp_surface* child = sub->surface;
        int want = surface->mapped && child->image != NULL;
        if (want && !child->mapped)
        {
            child->mapped = 1;
            child->x = surface->x + sub->x;
            child->y = surface->y + sub->y;
            comp_trace(
                "OK_COMPOSITOR subsurface=mapped surface=%u parent=%u x=%d y=%d width=%d height=%d\n",
                child->id,
                surface->id,
                sub->x,
                sub->y,
                child->width,
                child->height
            );
            comp_surface_damage_tree(child);
            child->content_changed = 1;
        }
        else if (!want && child->mapped)
        {
            comp_surface_damage_tree(child);
            child->mapped = 0;
#ifdef OK_WAYLAND_BRIDGE
            bridge_forget(child);
#endif
            comp_trace("OK_COMPOSITOR subsurface=unmapped surface=%u\n", child->id);
        }
        comp_surface_map_children(child);
    }
}

/* Buffers */

static void pending_buffer_destroyed(struct wl_listener* listener, void* data)
{
    (void)data;
    struct comp_surface* surface = wl_container_of(listener, surface, pending_buffer_destroy);
    surface->pending_buffer = NULL;
    wl_list_remove(&surface->pending_buffer_destroy.link);
    wl_list_init(&surface->pending_buffer_destroy.link);
}

static void set_pending_buffer(struct comp_surface* surface, struct wl_resource* buffer)
{
    if (surface->pending_buffer)
    {
        wl_list_remove(&surface->pending_buffer_destroy.link);
        wl_list_init(&surface->pending_buffer_destroy.link);
    }
    surface->pending_buffer = buffer;
    if (buffer)
    {
        wl_resource_add_destroy_listener(buffer, &surface->pending_buffer_destroy);
    }
}

/* Copies the damaged part of an shm buffer into `*image` (all of it when the
 * image is new or changes size or format) and narrows `damage` to what was
 * copied. Returns 0, or -1 after posting an error; `*image` is then as it was,
 * for the surface may still name it. */
static int copy_buffer(
    struct comp_surface* surface,
    struct wl_resource* buffer,
    pixman_image_t** image,
    pixman_region32_t* damage
)
{
    struct wl_shm_buffer* shm = wl_shm_buffer_get(buffer);
    if (!shm)
    {
        wl_resource_post_error(surface->resource, WL_DISPLAY_ERROR_INVALID_OBJECT, "only wl_shm buffers are supported");
        return -1;
    }
    uint32_t format = wl_shm_buffer_get_format(shm);
    pixman_format_code_t code;
    if (format == WL_SHM_FORMAT_ARGB8888)
    {
        code = PIXMAN_a8r8g8b8;
    }
    else if (format == WL_SHM_FORMAT_XRGB8888)
    {
        code = PIXMAN_x8r8g8b8;
    }
    else
    {
        wl_resource_post_error(buffer, WL_SHM_ERROR_INVALID_FORMAT, "unsupported shm format");
        return -1;
    }
    int width = wl_shm_buffer_get_width(shm), height = wl_shm_buffer_get_height(shm);
    /* Pixman may accept a bits image too large to composite. */
    if (width <= 0 || height <= 0 || width > COMP_MAX_SIZE || height > COMP_MAX_SIZE)
    {
        wl_resource_post_error(buffer, WL_SHM_ERROR_INVALID_STRIDE, "unsupported shm dimensions");
        return -1;
    }
    int stride = wl_shm_buffer_get_stride(shm);
#ifdef OK_WAYLAND_BRIDGE
    if (!bridge_allow_copy(surface, shm))
    {
        return -1;
    }
#endif
    const int whole = !*image || pixman_image_get_width(*image) != width || pixman_image_get_height(*image) != height
                      || pixman_image_get_format(*image) != code;
#ifdef OK_WAYLAND_BRIDGE
    pixman_image_t* target = whole ? bridge_image(surface, code, width, height) : *image;
#else
    pixman_image_t* target = whole ? pixman_image_create_bits(code, width, height, NULL, 0) : *image;
#endif
    pixman_image_t* source =
        target ? pixman_image_create_bits(code, width, height, wl_shm_buffer_get_data(shm), stride) : NULL;
    if (!source)
    {
        if (whole && target)
        {
            pixman_image_unref(target);
        }
        wl_client_post_no_memory(wl_resource_get_client(surface->resource));
        return -1;
    }
    if (whole)
    {
        if (*image)
        {
            pixman_image_unref(*image);
        }
        *image = target;
#ifdef OK_WAYLAND_BRIDGE
        pixman_image_t* previous = surface->cached ? previous_image(surface) : NULL;
        if (previous && pixman_image_get_width(previous) == width && pixman_image_get_height(previous) == height
            && pixman_image_get_format(previous) == code)
        {
            /* Keep a sparse delta until the parent commits. */
            pixman_region32_intersect_rect(damage, damage, 0, 0, (unsigned)width, (unsigned)height);
        }
        else
#endif
        {
            pixman_box32_t all = {0, 0, width, height};
            pixman_region32_reset(damage, &all);
        }
    }
    else
    {
        pixman_region32_intersect_rect(damage, damage, 0, 0, (unsigned)width, (unsigned)height);
    }
#ifdef OK_WAYLAND_BRIDGE
    if (!bridge_budget(surface, damage))
    {
        pixman_image_unref(source);
        return 0; /* The client is leaving. Keep the new image's ownership. */
    }
#endif
    wl_shm_buffer_begin_access(shm);
    if (pixman_image_set_clip_region32(target, damage))
    {
        pixman_image_composite32(PIXMAN_OP_SRC, source, NULL, target, 0, 0, 0, 0, 0, 0, width, height);
        pixman_image_set_clip_region32(target, NULL);
    }
    else
    {
        /* Copy the rectangles separately without allocating another clip. */
        comp_log("OK_COMPOSITOR copy=retry-clip\n");
        pixman_image_set_clip_region32(target, NULL);
        int count;
        const pixman_box32_t* boxes = pixman_region32_rectangles(damage, &count);
        for (int i = 0; i < count; ++i)
        {
            int x = boxes[i].x1, y = boxes[i].y1;
            pixman_image_composite32(
                PIXMAN_OP_SRC,
                source,
                NULL,
                target,
                x,
                y,
                0,
                0,
                x,
                y,
                boxes[i].x2 - x,
                boxes[i].y2 - y
            );
        }
    }
    pixman_image_unref(source);
    wl_shm_buffer_end_access(shm);
    wl_buffer_send_release(buffer);
    return 0;
}

/* wl_surface */

static void surface_attach(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* buffer,
    int32_t x,
    int32_t y
)
{
    (void)client;
    struct comp_surface* surface = comp_surface_from_resource(resource);
    if ((x || y) && wl_resource_get_version(resource) >= WL_SURFACE_OFFSET_SINCE_VERSION)
    {
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_OFFSET, "attach offset must be 0 since version 5");
        return;
    }
    set_pending_buffer(surface, buffer);
    surface->pending_attached = 1;
}

/* Scale 1 and the normal transform: surface and buffer damage coincide. */
static void surface_damage(
    struct wl_client* client,
    struct wl_resource* resource,
    int32_t x,
    int32_t y,
    int32_t width,
    int32_t height
)
{
    (void)client;
    struct comp_surface* surface = comp_surface_from_resource(resource);
    if (width <= 0 || height <= 0)
    {
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    if (!bridge_clip_damage(surface, &x, &y, &width, &height))
    {
        return;
    }
    size_t old = region_bytes(&surface->pending_damage);
#endif
    if (!pixman_region32_union_rect(
            &surface->pending_damage,
            &surface->pending_damage,
            x,
            y,
            (unsigned)width,
            (unsigned)height
        ))
    {
        wl_resource_post_no_memory(resource);
    }
#ifdef OK_WAYLAND_BRIDGE
    track_region(resource, &surface->pending_damage, old);
#endif
}

static void callback_unlink(struct wl_resource* resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

static void surface_frame(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_surface* surface = comp_surface_from_resource(resource);
    struct wl_resource* callback = wl_resource_create(client, &wl_callback_interface, 1, id);
    if (!callback)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(callback, NULL, NULL, callback_unlink);
    wl_list_insert(surface->pending_frames.prev, wl_resource_get_link(callback));
}

static void surface_set_region(struct wl_client* client, struct wl_resource* resource, struct wl_resource* region)
{
    (void)client, (void)resource, (void)region;
}

static void surface_set_input(struct wl_client* client, struct wl_resource* resource, struct wl_resource* region)
{
    struct comp_surface* surface = comp_surface_from_resource(resource);
#ifdef OK_WAYLAND_BRIDGE
    size_t old = region_bytes(&surface->pending_input);
#endif
    if (region)
    {
        if (!pixman_region32_copy(&surface->pending_input, wl_resource_get_user_data(region)))
        {
            wl_client_post_no_memory(client);
        }
    }
    else
    {
        pixman_box32_t all = {0, 0, COMP_MAX_SIZE, COMP_MAX_SIZE};
        pixman_region32_reset(&surface->pending_input, &all);
    }
#ifdef OK_WAYLAND_BRIDGE
    track_region(resource, &surface->pending_input, old);
#endif
    surface->input_pending = 1;
}

static void apply_input(struct comp_surface* surface, pixman_region32_t* input)
{
    pixman_region32_t old = surface->input;
    surface->input = *input;
    *input = old;
#ifdef OK_WAYLAND_BRIDGE
    release_region(surface->resource, input);
#endif
    if (surface->mapped)
    {
#ifdef OK_WAYLAND_BRIDGE
        bridge_damage(surface, surface->x, surface->y, surface->width, surface->height);
#else
        comp_seat_pointer_update(surface->server, comp_now_ms());
#endif
    }
}

static void damage_extent(struct comp_surface* surface)
{
#ifdef OK_WAYLAND_BRIDGE
    surface_damage_output(surface, surface->x, surface->y, surface->width, surface->height);
#else
    comp_damage_window(surface);
#endif
}

/* Makes `image` with `damage` (surface coordinates) the surface's current content. */
static void apply_content(struct comp_surface* surface, pixman_image_t* image, pixman_region32_t* damage, int replaced)
{
    int width = image ? pixman_image_get_width(image) : 0, height = image ? pixman_image_get_height(image) : 0;
    /* A fixed origin still leaves the old frame and shadow behind. */
    int outer = surface->mapped && surface->role == COMP_ROLE_TOPLEVEL
                && (replaced || width != surface->width || height != surface->height);
    if (outer)
    {
        damage_extent(surface);
    }
    else if (surface->mapped)
    {
        /* The old extent (a shrink exposes what was below) and the new damage. */
        if (replaced)
        {
            surface_damage_output(surface, surface->x, surface->y, surface->width, surface->height);
        }
        pixman_box32_t* boxes;
        int count = 0;
        boxes = pixman_region32_rectangles(damage, &count);
        for (int i = 0; i < count; ++i)
        {
            surface_damage_output(
                surface,
                surface->x + boxes[i].x1,
                surface->y + boxes[i].y1,
                boxes[i].x2 - boxes[i].x1,
                boxes[i].y2 - boxes[i].y1
            );
        }
    }
    if (surface->image != image)
    {
        if (surface->image)
        {
            pixman_image_unref(surface->image);
        }
        surface->image = image;
    }
    if (!outer && surface->mapped && (width != surface->width || height != surface->height))
    {
        surface_damage_output(surface, surface->x, surface->y, width, height);
    }
    surface->width = width;
    surface->height = height;
    if (outer)
    {
        damage_extent(surface);
    }
    if (pixman_region32_not_empty(damage))
    {
        surface->content_changed = 1;
    }
}

/* The state a synchronized subsurface kept takes effect. */
static void apply_cache(struct comp_surface* surface)
{
    if (!surface->cached)
    {
        return;
    }
    surface->cached = 0;
    if (surface->input_cached)
    {
        apply_input(surface, &surface->cached_input);
        surface->input_cached = 0;
    }
#ifdef OK_WAYLAND_BRIDGE
    bridge_merge_cache(surface);
#endif
    /* apply_content takes the cached image's reference (none when it is the current one). */
    apply_content(surface, surface->cached_image, &surface->cached_damage, surface->cached_image != surface->image);
    surface->cached_image = NULL;
#ifdef OK_WAYLAND_BRIDGE
    release_region(surface->resource, &surface->cached_damage);
#else
    pixman_region32_clear(&surface->cached_damage);
#endif
    wl_list_insert_list(surface->frames.prev, &surface->cached_frames);
    wl_list_init(&surface->cached_frames);
}

#ifdef OK_WAYLAND_BRIDGE
static void destroy_callbacks(struct wl_list* list);

/* Each parent records the last commit it saw on each direct child. */
static void save_commit(struct comp_surface* s, int attached)
{
    /* An uncaptured leaf can fold input and frame requests into its last commit. */
    if (!attached && s->queued && s->generation != s->captured && wl_list_empty(&s->children))
    {
        struct saved_commit* last = wl_container_of(s->commits.prev, last, link);
        if (s->input_cached)
        {
            release_region(s->resource, &last->input);
            last->input = s->cached_input;
            pixman_region32_init(&s->cached_input);
            last->has_input = 1;
        }
        wl_list_insert_list(last->frames.prev, &s->cached_frames);
        wl_list_init(&s->cached_frames);
        s->cached_image = NULL;
        s->cached = s->input_cached = 0;
        return;
    }
    size_t bytes = sizeof(struct saved_commit) + wl_list_length(&s->children) * sizeof(struct child_state);
    if (s->queued >= 64)
    {
        wl_client_post_implementation_error(wl_resource_get_client(s->resource), "too many saved commits");
        return;
    }
    if (!bridge_storage(s->resource, 0, bytes))
    {
        return;
    }
    struct saved_commit* saved = calloc(1, bytes);
    if (!saved)
    {
        bridge_storage(s->resource, bytes, 0);
        wl_resource_post_no_memory(s->resource);
        return;
    }
    ++s->queued;
    saved->generation = ++s->generation;
    saved->attached = attached;
    saved->image = attached ? s->cached_image : NULL;
    saved->damage = s->cached_damage;
    saved->input = s->cached_input;
    saved->has_input = s->input_cached;
    saved->order = s->order_pending;
    wl_list_init(&saved->frames);
    wl_list_insert_list(&saved->frames, &s->cached_frames);
    wl_list_init(&s->cached_frames);
    s->cached_image = NULL;
    s->cached = s->input_cached = s->order_pending = 0;
    pixman_region32_init(&s->cached_input);
    pixman_region32_init(&s->cached_damage);
    int above = 0;
    for (struct wl_list* it = s->pending_order.next; it != &s->pending_order; it = it->next)
    {
        if (it == &s->parent_plane)
        {
            above = 1;
            continue;
        }
        struct comp_subsurface* sub = wl_container_of(it, sub, pending_link);
        sub->surface->captured = sub->surface->generation;
        saved->children[saved->count++] = (struct child_state){
            sub->surface->id,
            sub->surface->generation,
            sub->pending_x,
            sub->pending_y,
            sub->position_pending,
            above
        };
        sub->position_pending = sub->order_pending = 0;
    }
    wl_list_insert(s->commits.prev, &saved->link);
}

static void apply_through(struct comp_surface* s, uint64_t through, int discard)
{
    struct saved_commit *saved, *next;
    wl_list_for_each_safe(saved, next, &s->commits, link)
    {
        if (saved->generation > through)
        {
            break;
        }
        wl_list_remove(&saved->link);
        --s->queued;
        if (discard)
        {
            if (saved->image)
            {
                pixman_image_unref(saved->image);
            }
            destroy_callbacks(&saved->frames);
            release_region(s->resource, &saved->damage);
            release_region(s->resource, &saved->input);
        }
        else
        {
            s->cached = 1;
            s->cached_image = saved->attached ? saved->image : s->image;
            release_region(s->resource, &s->cached_damage);
            s->cached_damage = saved->damage;
            release_region(s->resource, &s->cached_input);
            s->cached_input = saved->input;
            s->input_cached = saved->has_input;
            wl_list_insert_list(&s->cached_frames, &saved->frames);
            apply_cache(s);
            for (int i = 0; i < saved->count; ++i)
            {
                struct child_state* child = &saved->children[i];
                struct comp_subsurface* sub;
                wl_list_for_each(sub, &s->children, link)
                {
                    if (sub->surface->id != child->id)
                    {
                        continue;
                    }
                    if (saved->order || child->move)
                    {
                        comp_surface_damage_tree(sub->surface);
                    }
                    if (saved->order)
                    {
                        wl_list_remove(&sub->link);
                        wl_list_insert(s->children.prev, &sub->link);
                        sub->above = child->above;
                    }
                    if (child->move)
                    {
                        sub->x = child->x;
                        sub->y = child->y;
                    }
                    if (saved->order || child->move)
                    {
                        comp_surface_reposition(s);
                        comp_surface_damage_tree(sub->surface);
                    }
                    apply_through(sub->surface, child->generation, 0);
                    break;
                }
            }
        }
        bridge_storage(s->resource, sizeof(*saved) + saved->count * sizeof(struct child_state), 0);
        free(saved);
    }
}
#endif

static void apply_cached_children(struct comp_surface* surface);

/* The children's pending positions and cached states take effect with the
 * parent's commit (wl_subsurface.set_position, synchronized mode). */
static void commit_children(struct comp_surface* surface)
{
#ifdef OK_WAYLAND_BRIDGE
    bridge_apply_order(surface);
#endif
    struct comp_subsurface* sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        if (sub->position_pending)
        {
            if (sub->surface->mapped)
            {
                comp_surface_damage_tree(sub->surface);
            }
            sub->x = sub->pending_x;
            sub->y = sub->pending_y;
#ifndef OK_WAYLAND_BRIDGE
            sub->position_pending = 0;
#endif
        }
    }
    comp_surface_reposition(surface);
    wl_list_for_each(sub, &surface->children, link)
    {
#ifdef OK_WAYLAND_BRIDGE
        if (!sub->position_pending)
        {
            continue;
        }
        sub->position_pending = 0;
#endif
        if (sub->surface->mapped)
        {
            comp_surface_damage_tree(sub->surface);
        }
    }
    apply_cached_children(surface);
}

static void apply_cached_children(struct comp_surface* surface)
{
    struct comp_subsurface* sub;
    wl_list_for_each(sub, &surface->children, link)
    {
#ifdef OK_WAYLAND_BRIDGE
        if (!subsurface_synchronized(sub->surface))
        {
            continue;
        }
        apply_through(sub->surface, UINT64_MAX, 0);
#else
        apply_cache(sub->surface);
        commit_children(sub->surface);
#endif
    }
    comp_surface_map_children(surface);
}

static void surface_commit(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_surface* surface = comp_surface_from_resource(resource);
    struct comp_server* server = surface->server;
    int attached = surface->pending_attached;
    struct wl_resource* buffer = surface->pending_buffer;
    if (surface->xdg && attached && buffer && !surface->xdg->acked)
    {
        wl_resource_post_error(
            surface->xdg->resource,
            XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER,
            "buffer attached before the first configure was acknowledged"
        );
        return;
    }
#ifndef OK_WAYLAND_BRIDGE
    if (surface->layer && attached && buffer && !surface->layer->acked)
    {
        wl_resource_post_error(
            surface->layer->resource,
            OK_SHELL_V1_ERROR_INVALID,
            "buffer attached before a configure was acknowledged"
        );
        return;
    }
#endif
    surface->pending_attached = 0;
    set_pending_buffer(surface, NULL);
#ifdef OK_WAYLAND_BRIDGE
    if (attached && buffer && bridge_refuse_resize(surface, wl_shm_buffer_get(buffer)))
    {
        release_region(resource, &surface->pending_damage);
        release_region(resource, &surface->pending_input);
        surface->input_pending = 0;
        wl_buffer_send_release(buffer);
        /* Pace the retry with a fresh present of the retained picture. */
        wl_list_insert_list(surface->frames.prev, &surface->pending_frames);
        wl_list_init(&surface->pending_frames);
        return;
    }
#endif
    pixman_region32_t damage = surface->pending_damage;
#ifdef OK_WAYLAND_BRIDGE
    bridge_storage(resource, region_bytes(&damage), 0);
#endif
    pixman_region32_init(&surface->pending_damage);
    if (surface->role == COMP_ROLE_SUBSURFACE && subsurface_synchronized(surface))
    {
        if (surface->input_pending)
        {
            pixman_region32_t old = surface->cached_input;
            surface->cached_input = surface->pending_input;
            surface->pending_input = old;
            surface->input_cached = 1;
            surface->input_pending = 0;
        }
        /* Cached until the parent commits. cached_image is owned unless it
         * is the current image itself (no new buffer since). */
        if (!surface->cached)
        {
            surface->cached_image = surface->image;
            surface->cached = 1;
        }
        if (attached && buffer)
        {
            pixman_image_t* target = surface->cached_image != surface->image ? surface->cached_image : NULL;
            if (copy_buffer(surface, buffer, &target, &damage) != 0)
            {
                pixman_region32_fini(&damage);
                return;
            }
            surface->cached_image = target;
        }
        else if (attached)
        {
            if (surface->cached_image && surface->cached_image != surface->image)
            {
                pixman_image_unref(surface->cached_image);
            }
            surface->cached_image = NULL;
        }
#ifdef OK_WAYLAND_BRIDGE
        if (!attached || !buffer)
        {
            pixman_region32_clear(&damage);
        }
        size_t old = region_bytes(&surface->cached_damage);
#endif
        if (!pixman_region32_union(&surface->cached_damage, &surface->cached_damage, &damage))
        {
            wl_resource_post_no_memory(resource);
        }
#ifdef OK_WAYLAND_BRIDGE
        track_region(resource, &surface->cached_damage, old);
#endif
        wl_list_insert_list(surface->cached_frames.prev, &surface->pending_frames);
        wl_list_init(&surface->pending_frames);
#ifdef OK_WAYLAND_BRIDGE
        save_commit(surface, attached);
#endif
        pixman_region32_fini(&damage);
        return;
    }
    /* No longer synchronized (an ancestor became desynchronized, or the
     * wl_subsurface is gone) with a cache still kept: it is older than this
     * commit, and may name the image this commit replaces. */
    apply_cache(surface);
    if (surface->input_pending)
    {
        apply_input(surface, &surface->pending_input);
        surface->input_pending = 0;
    }
    if (attached)
    {
        if (buffer)
        {
            /* An extra reference: copy_buffer drops it when it replaces the image. */
            pixman_image_t* image = surface->image;
            if (image)
            {
                pixman_image_ref(image);
            }
            if (copy_buffer(surface, buffer, &image, &damage) != 0)
            {
                if (image && image == surface->image)
                {
                    pixman_image_unref(image);
                }
                pixman_region32_fini(&damage);
                return;
            }
            const int replaced = image != surface->image;
            if (!replaced && image)
            {
                pixman_image_unref(image);
            }
            apply_content(surface, image, &damage, replaced);
        }
        else if (surface->image)
        {
            if (surface->mapped)
            {
                damage_extent(surface); /* while its size still tells the frame's */
            }
            pixman_image_unref(surface->image);
            surface->image = NULL;
            surface->width = surface->height = 0;
        }
    }
    pixman_region32_fini(&damage);
    wl_list_insert_list(surface->frames.prev, &surface->pending_frames);
    wl_list_init(&surface->pending_frames);
    if (surface->xdg && comp_xdg_commit(surface, attached))
    {
        return;
    }
#ifndef OK_WAYLAND_BRIDGE
    if (surface->layer && comp_layer_commit(surface, attached))
    {
        return;
    }
#endif
    commit_children(surface);
#ifdef OK_WAYLAND_BRIDGE
    bridge_commit(surface);
#endif
    if (surface->role == COMP_ROLE_SUBSURFACE && surface->sub && surface->sub->parent)
    {
        comp_surface_map_children(surface->sub->parent);
    }
    if (surface->role == COMP_ROLE_CURSOR)
    {
        comp_cursor_changed(server);
    }
#ifndef OK_WAYLAND_BRIDGE
    if (surface->role == COMP_ROLE_INPUT_POPUP)
    {
        comp_input_popup_commit(surface);
    }
#endif
    if (!wl_list_empty(&surface->frames))
    {
        comp_schedule_repaint(server);
    }
}

static void surface_set_buffer_transform(struct wl_client* client, struct wl_resource* resource, int32_t transform)
{
    (void)client;
    if (transform != WL_OUTPUT_TRANSFORM_NORMAL)
    {
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_TRANSFORM, "only the normal transform is supported");
    }
}

static void surface_set_buffer_scale(struct wl_client* client, struct wl_resource* resource, int32_t scale)
{
    (void)client;
    if (scale != 1)
    {
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_SCALE, "only scale 1 is supported");
    }
}

static void surface_offset(struct wl_client* client, struct wl_resource* resource, int32_t x, int32_t y)
{
    (void)client, (void)resource, (void)x, (void)y;
}

static const struct wl_surface_interface surface_implementation = {
    .destroy = destroy_resource,
    .attach = surface_attach,
    .damage = surface_damage,
    .frame = surface_frame,
    .set_opaque_region = surface_set_region,
    .set_input_region = surface_set_input,
    .commit = surface_commit,
    .set_buffer_transform = surface_set_buffer_transform,
    .set_buffer_scale = surface_set_buffer_scale,
    .damage_buffer = surface_damage,
    .offset = surface_offset,
};

static void destroy_callbacks(struct wl_list* list)
{
    struct wl_resource *callback, *next;
    wl_resource_for_each_safe(callback, next, list) wl_resource_destroy(callback);
}

static void subsurface_detach(struct comp_subsurface* sub);

static void surface_resource_destroyed(struct wl_resource* resource)
{
    struct comp_surface* surface = comp_surface_from_resource(resource);
    struct comp_server* server = surface->server;
    surface->destroying = 1;
    if (surface->xdg)
    {
        comp_xdg_surface_destroyed(surface);
    }
#ifndef OK_WAYLAND_BRIDGE
    if (surface->layer)
    {
        comp_layer_surface_destroyed(surface);
    }
    if (surface->role == COMP_ROLE_INPUT_POPUP)
    {
        comp_input_popup_surface_gone(surface);
    }
#endif
    /* Popups it was the parent of stay unparented. */
    struct comp_surface* other;
    wl_list_for_each(other, &server->surfaces, link)
    {
        if (other->xdg && other->xdg->parent == surface)
        {
            other->xdg->parent = NULL;
        }
    }
    if (surface->sub)
    {
        subsurface_detach(surface->sub);
    }
    /* Orphaned children: their wl_subsurface objects stay inert. */
    struct comp_subsurface *sub, *next;
    wl_list_for_each_safe(sub, next, &surface->children, link)
    {
        if (sub->surface->mapped)
        {
            comp_surface_damage_tree(sub->surface);
            sub->surface->mapped = 0;
#ifdef OK_WAYLAND_BRIDGE
            bridge_forget(sub->surface);
            comp_surface_map_children(sub->surface);
#endif
        }
#ifdef OK_WAYLAND_BRIDGE
        apply_through(sub->surface, UINT64_MAX, 1);
        wl_list_remove(&sub->pending_link);
#endif
        wl_list_remove(&sub->link);
        wl_list_init(&sub->link);
        sub->parent = NULL;
    }
    comp_surface_unmap(surface);
    comp_seat_surface_gone(server, surface);
    set_pending_buffer(surface, NULL);
#ifdef OK_WAYLAND_BRIDGE
    bridge_forget(surface);
    apply_through(surface, UINT64_MAX, 1);
    release_region(resource, &surface->input);
    release_region(resource, &surface->pending_input);
    release_region(resource, &surface->cached_input);
    release_region(resource, &surface->pending_damage);
    release_region(resource, &surface->cached_damage);
#endif
    destroy_callbacks(&surface->pending_frames);
    destroy_callbacks(&surface->cached_frames);
    destroy_callbacks(&surface->frames);
    if (surface->cached_image && surface->cached_image != surface->image)
    {
        pixman_image_unref(surface->cached_image);
    }
    if (surface->image)
    {
        pixman_image_unref(surface->image);
    }
    pixman_region32_fini(&surface->input);
    pixman_region32_fini(&surface->pending_input);
    pixman_region32_fini(&surface->cached_input);
    pixman_region32_fini(&surface->pending_damage);
    pixman_region32_fini(&surface->cached_damage);
    wl_list_remove(&surface->link);
    free(surface);
}

static void compositor_create_surface(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_server* server = wl_resource_get_user_data(resource);
    struct comp_surface* surface = calloc(1, sizeof(*surface));
    if (!surface)
    {
        wl_client_post_no_memory(client);
        return;
    }
    surface->resource = wl_resource_create(client, &wl_surface_interface, wl_resource_get_version(resource), id);
    if (!surface->resource)
    {
        free(surface);
        wl_client_post_no_memory(client);
        return;
    }
    surface->server = server;
    surface->session = comp_session_of(client);
    surface->id = ++server->next_surface_id;
    surface->pending_buffer_destroy.notify = pending_buffer_destroyed;
    wl_list_init(&surface->pending_buffer_destroy.link);
    pixman_region32_init_rect(&surface->input, 0, 0, COMP_MAX_SIZE, COMP_MAX_SIZE);
    pixman_region32_init(&surface->pending_input);
    pixman_region32_init(&surface->cached_input);
    pixman_region32_init(&surface->pending_damage);
    pixman_region32_init(&surface->cached_damage);
    wl_list_init(&surface->pending_frames);
    wl_list_init(&surface->cached_frames);
    wl_list_init(&surface->frames);
    wl_list_init(&surface->children);
#ifdef OK_WAYLAND_BRIDGE
    wl_list_init(&surface->commits);
    wl_list_init(&surface->pending_order);
    wl_list_insert(&surface->pending_order, &surface->parent_plane);
#endif
    wl_list_init(&surface->stack_link);
    wl_list_insert(&server->surfaces, &surface->link);
    wl_resource_set_implementation(surface->resource, &surface_implementation, surface, surface_resource_destroyed);
}

static void compositor_create_region(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct wl_resource* region = wl_resource_create(client, &wl_region_interface, 1, id);
    (void)resource;
    if (!region)
    {
        wl_client_post_no_memory(client);
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    if (!bridge_storage(region, 0, sizeof(pixman_region32_t)))
    {
        wl_resource_destroy(region);
        return;
    }
#endif
    pixman_region32_t* rectangles = malloc(sizeof(*rectangles));
    if (!rectangles)
    {
#ifdef OK_WAYLAND_BRIDGE
        bridge_storage(region, sizeof(*rectangles), 0);
#endif
        wl_resource_destroy(region);
        wl_client_post_no_memory(client);
        return;
    }
    pixman_region32_init(rectangles);
    wl_resource_set_implementation(region, &region_implementation, rectangles, region_destroyed);
}

static const struct wl_compositor_interface compositor_implementation = {
    .create_surface = compositor_create_surface,
    .create_region = compositor_create_region,
};

static void bind_compositor(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &wl_compositor_interface, version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    data = comp_session_of(client)->server;
#endif
    wl_resource_set_implementation(resource, &compositor_implementation, data, NULL);
}

int comp_surface_init(struct comp_server* server)
{
    return wl_global_create(server->display, &wl_compositor_interface, 5, server, bind_compositor) ? 0 : -1;
}

/* wl_subcompositor and wl_subsurface */

static void subsurface_detach(struct comp_subsurface* sub)
{
    if (sub->surface)
    {
        if (sub->surface->mapped)
        {
            comp_surface_damage_tree(sub->surface);
            sub->surface->mapped = 0;
#ifdef OK_WAYLAND_BRIDGE
            bridge_forget(sub->surface);
            comp_surface_map_children(sub->surface);
#endif
            comp_trace("OK_COMPOSITOR subsurface=unmapped surface=%u\n", sub->surface->id);
        }
#ifdef OK_WAYLAND_BRIDGE
        apply_through(sub->surface, UINT64_MAX, 1);
#endif
        sub->surface->sub = NULL;
    }
    if (sub->parent)
    {
#ifdef OK_WAYLAND_BRIDGE
        wl_list_remove(&sub->pending_link);
#endif
        wl_list_remove(&sub->link);
        wl_list_init(&sub->link);
    }
    sub->parent = NULL;
    sub->surface = NULL;
}

static void subsurface_resource_destroyed(struct wl_resource* resource)
{
    struct comp_subsurface* sub = wl_resource_get_user_data(resource);
    if (!sub)
    {
        return;
    }
    subsurface_detach(sub);
    free(sub);
}

static void subsurface_set_position(struct wl_client* client, struct wl_resource* resource, int32_t x, int32_t y)
{
    (void)client;
    struct comp_subsurface* sub = wl_resource_get_user_data(resource);
    if (!sub || !sub->surface)
    {
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    if (x < -COMP_MAX_SIZE || x > COMP_MAX_SIZE || y < -COMP_MAX_SIZE || y > COMP_MAX_SIZE)
    {
        wl_client_post_implementation_error(client, "subsurface offset out of range");
        return;
    }
#endif
    sub->pending_x = x;
    sub->pending_y = y;
    sub->position_pending = 1;
}

static struct comp_subsurface* sibling(struct comp_subsurface* sub, struct wl_resource* reference)
{
    struct comp_surface* other = comp_surface_from_resource(reference);
    if (other == sub->parent)
    {
        return NULL;
    }
    if (!other->sub || other->sub->parent != sub->parent)
    {
        return (struct comp_subsurface*)-1;
    }
    return other->sub;
}

static void subsurface_restack(struct wl_resource* resource, struct wl_resource* reference, int above)
{
    struct comp_subsurface* sub = wl_resource_get_user_data(resource);
    if (!sub || !sub->surface || !sub->parent)
    {
        return;
    }
    struct comp_subsurface* other = sibling(sub, reference);
#ifdef OK_WAYLAND_BRIDGE
    if (other == sub)
    {
        wl_resource_post_error(resource, WL_SUBSURFACE_ERROR_BAD_SURFACE, "self reference");
        return;
    }
#endif
    if (other == (struct comp_subsurface*)-1)
    {
        wl_resource_post_error(resource, WL_SUBSURFACE_ERROR_BAD_SURFACE, "not a sibling or the parent");
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    bridge_restack(sub, other, above);
#else
    wl_list_remove(&sub->link);
    if (!other)
    {
        /* Relative to the parent: just above it, or just below it. */
        sub->above = above;
        if (above)
        {
            wl_list_insert(&sub->parent->children, &sub->link);
        }
        else
        {
            wl_list_insert(sub->parent->children.prev, &sub->link);
        }
        if (!above)
        {
            /* Below the parent: before every child that is above it. */
            wl_list_remove(&sub->link);
            struct comp_subsurface *first_above = NULL, *child;
            wl_list_for_each(child, &sub->parent->children, link)
            {
                if (child->above)
                {
                    first_above = child;
                    break;
                }
            }
            wl_list_insert(first_above ? first_above->link.prev : sub->parent->children.prev, &sub->link);
        }
    }
    else
    {
        sub->above = other->above;
        wl_list_insert(above ? &other->link : other->link.prev, &sub->link);
    }
    if (sub->surface->mapped)
    {
        comp_surface_damage_tree(sub->surface);
    }
#endif
}

static void subsurface_place_above(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* reference
)
{
    (void)client;
    subsurface_restack(resource, reference, 1);
}

static void subsurface_place_below(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* reference
)
{
    (void)client;
    subsurface_restack(resource, reference, 0);
}

static void subsurface_set_sync(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_subsurface* sub = wl_resource_get_user_data(resource);
    if (sub)
    {
        sub->sync = 1;
    }
}

#ifdef OK_WAYLAND_BRIDGE
/* Only the subtree losing inherited synchronization can become current. */
static void desync_branch(struct comp_surface* surface)
{
    apply_through(surface, UINT64_MAX, 0);
    struct comp_subsurface* sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        if (!sub->sync)
        {
            desync_branch(sub->surface);
        }
    }
}
#endif

static void subsurface_set_desync(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_subsurface* sub = wl_resource_get_user_data(resource);
    if (!sub || !sub->surface)
    {
        return;
    }
    sub->sync = 0;
#ifdef OK_WAYLAND_BRIDGE
    if (!subsurface_synchronized(sub->surface) && sub->parent)
    {
        desync_branch(sub->surface);
        comp_surface_map_children(sub->parent);
    }
#else
    if (!subsurface_synchronized(sub->surface) && sub->surface->cached && sub->parent)
    {
        /* A cached state applies when the surface becomes effectively desynchronized. */
        apply_cached_children(sub->parent);
    }
#endif
}

static const struct wl_subsurface_interface subsurface_implementation = {
    .destroy = destroy_resource,
    .set_position = subsurface_set_position,
    .place_above = subsurface_place_above,
    .place_below = subsurface_place_below,
    .set_sync = subsurface_set_sync,
    .set_desync = subsurface_set_desync,
};

static int is_ancestor(struct comp_surface* candidate, struct comp_surface* surface)
{
    for (struct comp_surface* s = surface; s; s = s->sub ? s->sub->parent : NULL)
    {
        if (s == candidate)
        {
            return 1;
        }
    }
    return 0;
}

static void subcompositor_get_subsurface(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t id,
    struct wl_resource* surface_resource,
    struct wl_resource* parent_resource
)
{
    struct comp_surface* surface = comp_surface_from_resource(surface_resource);
    struct comp_surface* parent = comp_surface_from_resource(parent_resource);
    if (surface->sub)
    {
        wl_resource_post_error(resource, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE, "surface is already a subsurface");
        return;
    }
    if (is_ancestor(surface, parent))
    {
        wl_resource_post_error(resource, WL_SUBCOMPOSITOR_ERROR_BAD_PARENT, "parent would be its own ancestor");
        return;
    }
    if (comp_surface_set_role(surface, COMP_ROLE_SUBSURFACE, resource, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE) != 0)
    {
        return;
    }
    struct comp_subsurface* sub = calloc(1, sizeof(*sub));
    if (!sub)
    {
        wl_client_post_no_memory(client);
        return;
    }
    sub->resource = wl_resource_create(client, &wl_subsurface_interface, wl_resource_get_version(resource), id);
    if (!sub->resource)
    {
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
#ifdef OK_WAYLAND_BRIDGE
    wl_list_insert(parent->pending_order.prev, &sub->pending_link);
#endif
    wl_resource_set_implementation(sub->resource, &subsurface_implementation, sub, subsurface_resource_destroyed);
}

static const struct wl_subcompositor_interface subcompositor_implementation = {
    .destroy = destroy_resource,
    .get_subsurface = subcompositor_get_subsurface,
};

static void bind_subcompositor(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &wl_subcompositor_interface, version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &subcompositor_implementation, data, NULL);
}

int comp_subcompositor_init(struct comp_server* server)
{
    return wl_global_create(server->display, &wl_subcompositor_interface, 1, server, bind_subcompositor) ? 0 : -1;
}
