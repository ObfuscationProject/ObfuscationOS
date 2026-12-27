#include "bridge.h"
#include "xdg-shell-server-protocol.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_LIMIT (8u << 20)
#define PROCESS_LIMIT (12u << 20)

static int storage_room(struct bridge_peer* peer, size_t size)
{
    return size <= IMAGE_LIMIT - peer->bytes && size <= PROCESS_LIMIT - peer->bridge->bytes;
}

int bridge_reserve(struct bridge_peer* peer, size_t size)
{
    if (!storage_room(peer, size))
    {
        return 0;
    }
    peer->bytes += size;
    peer->bridge->bytes += size;
    return 1;
}

void bridge_refund(struct bridge_peer* peer, size_t size)
{
    peer->bytes -= size;
    peer->bridge->bytes -= size;
}

int bridge_storage(struct wl_resource* resource, size_t old, size_t size)
{
    struct bridge_peer* peer = wl_client_get_user_data(wl_resource_get_client(resource));
    bridge_refund(peer, old);
    if (!bridge_reserve(peer, size))
    {
        wl_client_post_implementation_error(peer->client, "too much retained surface state");
        bridge_fail(peer);
        return 0;
    }
    return 1;
}

static void refund(pixman_image_t* image, void* data)
{
    bridge_refund(data, (size_t)pixman_image_get_stride(image) * pixman_image_get_height(image));
}

pixman_image_t* bridge_image(struct comp_surface* surface, pixman_format_code_t code, int width, int height)
{
    struct bridge_peer* peer = peer_of(surface->server);
    size_t size = (size_t)width * height * 4;
    if (size > BRIDGE_WORK_LIMIT - peer->copied || !bridge_reserve(peer, size))
    {
        return NULL;
    }
    pixman_image_t* image = pixman_image_create_bits(code, width, height, NULL, 0);
    if (image)
    {
        peer->copied += size;
        pixman_image_set_destroy_function(image, refund, peer);
    }
    else
    {
        bridge_refund(peer, size);
    }
    return image;
}

int bridge_allow_copy(struct comp_surface* surface, struct wl_shm_buffer* shm)
{
    unsigned width = wl_shm_buffer_get_width(shm), height = wl_shm_buffer_get_height(shm);
    int pitch = wl_shm_buffer_get_stride(shm);
    if (width > OK_WINDOW_MAX_EDGE || height > OK_WINDOW_MAX_EDGE || width * height > IMAGE_LIMIT / 4
        || pitch < (int)width * 4 || pitch % 4 || (uintptr_t)wl_shm_buffer_get_data(shm) % 4)
    {
        wl_resource_post_error(surface->resource, WL_SURFACE_ERROR_INVALID_SIZE, "unsupported shm layout");
        return 0;
    }
    return 1;
}

int bridge_clip_damage(struct comp_surface* surface, int* x, int* y, int* width, int* height)
{
    (void)surface;
    int64_t right = (int64_t)*x + *width, bottom = (int64_t)*y + *height;
    if (*x < 0)
    {
        *x = 0;
    }
    if (*y < 0)
    {
        *y = 0;
    }
    *width = (int)(right > OK_WINDOW_MAX_EDGE ? OK_WINDOW_MAX_EDGE : right) - *x;
    *height = (int)(bottom > OK_WINDOW_MAX_EDGE ? OK_WINDOW_MAX_EDGE : bottom) - *y;
    return *width > 0 && *height > 0;
}

int bridge_budget(struct comp_surface* surface, pixman_region32_t* damage)
{
    struct bridge_peer* peer = peer_of(surface->server);
    size_t work = 0;
    int count;
    pixman_box32_t* boxes = pixman_region32_rectangles(damage, &count);
    for (int i = 0; i < count; ++i)
    {
        size_t size = (size_t)(boxes[i].x2 - boxes[i].x1) * (boxes[i].y2 - boxes[i].y1) * 4;
        if (size > BRIDGE_WORK_LIMIT - peer->copied - work)
        {
            wl_client_post_implementation_error(peer->client, "too much damage in one dispatch");
            bridge_fail(peer);
            return 0;
        }
        work += size;
    }
    peer->copied += work;
    return 1;
}

void bridge_merge_cache(struct comp_surface* surface)
{
    pixman_image_t* delta = surface->cached_image;
    if (!delta || !surface->image || delta == surface->image || pixman_image_get_width(delta) != surface->width
        || pixman_image_get_height(delta) != surface->height
        || pixman_image_get_format(delta) != pixman_image_get_format(surface->image))
    {
        return;
    }
    if (!bridge_budget(surface, &surface->cached_damage))
    {
        pixman_image_unref(delta);
        surface->cached_image = surface->image;
        return;
    }
    int count;
    pixman_box32_t* boxes = pixman_region32_rectangles(&surface->cached_damage, &count);
    for (int i = 0; i < count; ++i)
    {
        int x = boxes[i].x1, y = boxes[i].y1;
        pixman_image_composite32(
            PIXMAN_OP_SRC,
            delta,
            NULL,
            surface->image,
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
    pixman_image_unref(delta);
    surface->cached_image = surface->image;
}

int bridge_positioner_valid(struct comp_xdg_surface* parent, struct comp_positioner* p)
{
    const int values[] =
        {p->width, p->height, p->anchor_x, p->anchor_y, p->anchor_width, p->anchor_height, p->offset_x, p->offset_y};
    for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
    {
        if (values[i] < -COMP_MAX_SIZE || values[i] > COMP_MAX_SIZE)
        {
            return 0;
        }
    }
    return parent->surface->mapped && parent->native.window;
}

void bridge_configure(struct comp_xdg_surface* xdg)
{
    struct bridge_role* role = &xdg->native;
    if (role->count == sizeof(role->sent) / sizeof(role->sent[0]))
    {
        wl_client_post_implementation_error(wl_resource_get_client(xdg->resource), "too many outstanding configures");
        bridge_fail(peer_of(xdg->surface->server));
        return;
    }
    role->sent[role->count].wayland = xdg->last_configure;
    role->sent[role->count++].native = role->offered;
}

int bridge_ack(struct comp_xdg_surface* xdg, uint32_t serial)
{
    struct bridge_role* role = &xdg->native;
    for (unsigned i = 0; i < role->count; ++i)
    {
        if (role->sent[i].wayland == serial)
        {
            if (i >= role->retired && !role->dismissed)
            {
                role->acknowledged = role->sent[i].native;
                xdg->acked = 1;
                xdg->last_ack = serial;
            }
            role->retired = i < role->retired ? role->retired - i - 1 : 0;
            role->count -= i + 1;
            memmove(role->sent, role->sent + i + 1, role->count * sizeof(role->sent[0]));
            return 1;
        }
    }
    return 0;
}

/* Keep the pending list in request order, even if a reference disappears. */
void bridge_restack(struct comp_subsurface* sub, struct comp_subsurface* other, int above)
{
    struct wl_list* plane = other ? &other->pending_link : &sub->parent->parent_plane;
    wl_list_remove(&sub->pending_link);
    wl_list_insert(above ? plane : plane->prev, &sub->pending_link);
    sub->order_pending = 1;
    sub->parent->order_pending = 1;
}

void bridge_apply_order(struct comp_surface* surface)
{
    if (!surface->order_pending)
    {
        return;
    }
    surface->order_pending = 0;
    int above = 0;
    struct wl_list* head = &surface->pending_order;
    for (struct wl_list* link = head->next; link != head; link = link->next)
    {
        if (link == &surface->parent_plane)
        {
            above = 1;
            continue;
        }
        struct comp_subsurface* child = wl_container_of(link, child, pending_link);
        wl_list_remove(&child->link);
        wl_list_insert(surface->children.prev, &child->link);
        child->above = above;
        if (child->order_pending && child->surface->mapped)
        {
            comp_surface_damage_tree(child->surface);
        }
        child->order_pending = 0;
    }
}

static int clamp_geometry(struct comp_surface* root, gui_rect* r);

void bridge_commit(struct comp_surface* surface)
{
    if (!surface->xdg)
    {
        return;
    }
    struct bridge_role* role = &surface->xdg->native;
    struct comp_xdg_surface* xdg = surface->xdg;
    if (xdg->toplevel)
    {
        if ((role->max_width && role->min_width > role->max_width)
            || (role->max_height && role->min_height > role->max_height))
        {
            wl_resource_post_error(xdg->toplevel, XDG_TOPLEVEL_ERROR_INVALID_SIZE, "inconsistent size limits");
            return;
        }
        xdg->min_width = role->min_width > (int)OK_WINDOW_MAX_EDGE ? 0 : role->min_width;
        xdg->min_height = role->min_height > (int)OK_WINDOW_MAX_EDGE ? 0 : role->min_height;
        xdg->max_width = role->max_width > (int)OK_WINDOW_MAX_EDGE ? 0 : role->max_width;
        xdg->max_height = role->max_height > (int)OK_WINDOW_MAX_EDGE ? 0 : role->max_height;
    }
    if (role->pending.width && surface->mapped)
    {
        gui_rect r = picture_bounds(surface);
        if (clamp_geometry(surface, &r))
        {
            wl_client_post_implementation_error(wl_resource_get_client(surface->resource), "invalid window geometry");
            bridge_fail(peer_of(surface->server));
            return;
        }
        role->geometry = (struct bridge_box){r.x, r.y, r.width, r.height};
        role->pending.width = 0;
    }
    if (role->window)
    {
        struct gui_native* native = &role->window->picture.native;
        gui_native_configure(native, native->width, native->height, role->acknowledged);
    }
}

int comp_surface_visible(struct comp_surface* surface)
{
    return surface->mapped;
}

void bridge_damage(struct comp_surface* surface, int x, int y, int width, int height)
{
    struct comp_surface* root = comp_surface_root(surface);
    if (root && root->xdg && root->xdg->native.window)
    {
        picture_damage(&root->xdg->native.window->picture, (gui_rect){x, y, width, height});
    }
}

void comp_damage_window(struct comp_surface* surface)
{
    /* Frame changes belong to the native compositor. */
}

static void open_role(struct comp_surface* root)
{
    struct bridge_peer* peer = peer_of(root->server);
    struct bridge_role* role = &root->xdg->native;
    if (role->dismissed)
    {
        return;
    }
    if (peer->windows >= OK_WINDOW_MAX_WINDOWS || peer->bridge->windows >= 128)
    {
        wl_client_post_implementation_error(peer->client, "too many native windows");
        bridge_fail(peer);
        return;
    }
    struct bridge_window* window = calloc(1, sizeof(*window));
    if (!window)
    {
        wl_client_post_no_memory(peer->client);
        bridge_fail(peer);
        return;
    }
    ++peer->windows;
    ++peer->bridge->windows;
    role->window = window;
    window->root = root;
    wl_list_init(&window->presenting);
    wl_list_init(&window->hits);
    wl_list_insert(peer->session.stack.prev, &root->stack_link);
}

static void dismiss(struct comp_surface* root);

void comp_surface_map(struct comp_surface* root)
{
    struct bridge_peer* peer = peer_of(root->server);
    if (root->xdg->native.grab_serial)
    {
        if (root->xdg->parent != (peer->grab ? peer->grab : peer->keyboard_root))
        {
            dismiss(root);
            return;
        }
    }
    if (!root->xdg->native.window)
    {
        open_role(root);
    }
    root->mapped = root->xdg->native.window != NULL;
}

static void finish_callbacks(struct wl_list* list, int done, uint32_t time)
{
    struct wl_resource *callback, *next;
    wl_resource_for_each_safe(callback, next, list)
    {
        if (done)
        {
            wl_callback_send_done(callback, time);
        }
        wl_resource_destroy(callback);
    }
}

static void dismiss(struct comp_surface* root)
{
    if (root->xdg->native.dismissed)
    {
        return;
    }
    root->xdg->native.dismissed = 1;
    comp_surface_unmap(root);
    if (root->xdg->popup)
    {
        xdg_popup_send_popup_done(root->xdg->popup);
    }
}

void comp_surface_unmap(struct comp_surface* surface)
{
    if (!surface->xdg)
    {
        return;
    }
    struct bridge_role* role = &surface->xdg->native;
    struct bridge_window* window = role->window;
    if (role->dismissed)
    {
        role->window = NULL;
    }
    else
    {
        struct bridge_role retired = {.count = role->count, .retired = role->count};
        memcpy(retired.sent, role->sent, role->count * sizeof(role->sent[0]));
        *role = retired;
    }
    struct bridge_peer* peer = peer_of(surface->server);
    struct comp_surface* other;
    wl_list_for_each(other, &peer->server.surfaces, link)
    {
        if (other->xdg && other->xdg->popup && other->xdg->parent == surface)
        {
            dismiss(other);
        }
    }
    if (!window)
    {
        return;
    }
    if (peer->dismissing == surface)
    {
        peer->dismissing = NULL;
    }
    if (peer->keyboard_root == surface)
    {
        peer->keyboard_root = NULL;
    }
    if (peer->grab == surface)
    {
        struct comp_surface* parent = surface->xdg->parent;
        peer->grab = parent && parent->xdg && parent->xdg->native.grab_serial && parent->xdg->native.window
                             && parent->xdg->native.window->picture.native.displayed_width
                         ? parent
                         : NULL;
        if (peer->keyboard_root && !surface->destroying)
        {
            comp_seat_focus_keyboard(surface->server, peer->grab ? peer->grab : peer->keyboard_root);
        }
    }
    bridge_forget(surface);
    surface->mapped = 0;
    comp_surface_map_children(surface);
    comp_seat_surface_gone(surface->server, surface);
    wl_list_remove(&surface->stack_link);
    wl_list_init(&surface->stack_link);
    bridge_clear_hits(window);
    finish_callbacks(&window->presenting, 0, 0);
    picture_finish(&window->picture);
    if (window->picture.native.window)
    {
        ioctl(peer->fd, OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)window->picture.native.window);
    }
    --peer->windows;
    --peer->bridge->windows;
    free(window);
}

static int clamp_geometry(struct comp_surface* root, gui_rect* r)
{
    struct bridge_box box = root->xdg->native.pending;
    if (box.width)
    {
        int64_t right = (int64_t)box.x + box.width, bottom = (int64_t)box.y + box.height;
        int x = r->x > box.x ? r->x : box.x, y = r->y > box.y ? r->y : box.y;
        if (right > r->x + r->width)
        {
            right = r->x + r->width;
        }
        if (bottom > r->y + r->height)
        {
            bottom = r->y + r->height;
        }
        if (x >= right || y >= bottom)
        {
            return -1;
        }
        *r = (gui_rect){x, y, (int)right - x, (int)bottom - y};
    }
    return r->width > (int)OK_WINDOW_MAX_EDGE || r->height > (int)OK_WINDOW_MAX_EDGE ? -1 : 0;
}

static int geometry(struct comp_surface* root, gui_rect* r)
{
    struct bridge_box box = root->xdg->native.geometry;
    *r = box.width ? (gui_rect){box.x, box.y, box.width, box.height} : picture_bounds(root);
    return r->width > (int)OK_WINDOW_MAX_EDGE || r->height > (int)OK_WINDOW_MAX_EDGE ? -1 : 0;
}

static int create_window(struct bridge_window* window, int fd, gui_rect box)
{
    struct comp_xdg_surface* xdg = window->root->xdg;
    struct ok_window_create request =
        {.size = sizeof(request), .kind = OK_WINDOW_KIND_TOPLEVEL, .width = box.width, .height = box.height};
    if (xdg->popup)
    {
        if (!xdg->parent || !xdg->parent->xdg || !xdg->parent->xdg->native.window)
        {
            return -1;
        }
        request.kind = OK_WINDOW_KIND_POPUP;
        request.serial = xdg->native.grab_serial;
        request.flags = request.serial ? OK_WINDOW_CREATE_GRABBED : OK_WINDOW_CREATE_PASSIVE;
        request.parent = xdg->parent->xdg->native.window->picture.native.window;
        request.x = xdg->popup_x;
        request.y = xdg->popup_y;
    }
    else if (!xdg->ssd)
    {
        request.flags = OK_WINDOW_CREATE_UNDECORATED;
    }
    if (ioctl(fd, OK_WINDOW_IOC_CREATE_WINDOW, &request))
    {
        return -1;
    }
    window->picture.native.window = request.window;
    return 0;
}

void bridge_grab(struct comp_xdg_surface* xdg, struct wl_resource* seat, uint32_t serial)
{
    if (xdg->native.dismissed)
    {
        return;
    }
    if (xdg->native.window || xdg->native.grab_serial)
    {
        wl_resource_post_error(xdg->popup, XDG_POPUP_ERROR_INVALID_GRAB, "popup already committed or grabbed");
        return;
    }
    struct bridge_peer* peer = peer_of(xdg->surface->server);
    if (wl_resource_get_user_data(seat) == xdg->surface->server && serial == peer->serial && peer->press
        && xdg->parent == (peer->grab ? peer->grab : peer->keyboard_root))
    {
        xdg->native.grab_serial = peer->press;
        return;
    }
    dismiss(xdg->surface);
}

void bridge_popup_open(struct comp_surface* root)
{
    struct comp_xdg_surface* xdg = root->xdg;
    open_role(root);
    gui_rect box = {0, 0, xdg->positioner.width, xdg->positioner.height};
    if (xdg->native.window && create_window(xdg->native.window, peer_of(root->server)->fd, box))
    {
        dismiss(root);
    }
}

static int attributes(struct bridge_window* window, int fd)
{
    struct comp_xdg_surface* xdg = window->root->xdg;
    if (!xdg->toplevel)
    {
        return 0;
    }
    struct ok_window_set* old = &window->attributes;
    struct ok_window_set set = {
        .size = sizeof(set),
        .window = window->picture.native.window,
        .minimum_width = xdg->min_width,
        .minimum_height = xdg->min_height,
        .maximum_width = xdg->max_width,
        .maximum_height = xdg->max_height,
        .state = (xdg->minimized ? OK_WINDOW_STATE_MINIMIZED : 0) | (xdg->maximized ? OK_WINDOW_STATE_MAXIMIZED : 0)
    };
    if (xdg->native.requested_maximum)
    {
        if (xdg->native.requested_maximum > 0)
        {
            set.state |= OK_WINDOW_STATE_MAXIMIZED;
        }
        else
        {
            set.state &= ~OK_WINDOW_STATE_MAXIMIZED;
        }
    }
    strcpy(set.title, xdg->title);
    strcpy(set.application, xdg->app_id);
    if (strcmp(old->title, set.title))
    {
        set.fields |= OK_WINDOW_SET_TITLE;
    }
    if (strcmp(old->application, set.application))
    {
        set.fields |= OK_WINDOW_SET_APPLICATION;
    }
    if (set.minimum_width != old->minimum_width || set.minimum_height != old->minimum_height
        || set.maximum_width != old->maximum_width || set.maximum_height != old->maximum_height)
    {
        set.fields |= OK_WINDOW_SET_LIMITS;
    }
    if (set.state != old->state)
    {
        set.fields |= OK_WINDOW_SET_STATE;
    }
    if (set.fields && ioctl(fd, OK_WINDOW_IOC_SET_WINDOW, &set))
    {
        return -1;
    }
    xdg->native.requested_maximum = 0;
    *old = set;
    return 0;
}

void comp_window_minimize(struct comp_surface* surface)
{
    surface->xdg->minimized = 1;
}

void comp_window_set_maximized(struct comp_surface* surface, int maximized)
{
    struct comp_xdg_surface* xdg = surface->xdg;
    xdg->native.requested_maximum = maximized ? 1 : -1;
    if (!xdg->configured_once)
    {
        xdg->maximized = maximized;
    }
    else
    {
        comp_xdg_request_size(surface, xdg->configure_width, xdg->configure_height, 0);
    }
}

void comp_title_changed(struct comp_xdg_surface* xdg)
{
}

void comp_shell_toplevel_changed(struct comp_surface* surface)
{
}

void comp_window_move(struct comp_surface* surface, int x, int y)
{
}

void comp_schedule_repaint(struct comp_server* server)
{
}

/* Only callbacks in this accepted picture belong to its FRAME. */
static int callbacks(struct comp_surface* surface, struct wl_list* move_to)
{
    int any = !wl_list_empty(&surface->frames);
    if (any && move_to)
    {
        wl_list_insert_list(move_to->prev, &surface->frames);
        wl_list_init(&surface->frames);
    }
    struct comp_subsurface* child;
    wl_list_for_each(child, &surface->children, link)
    {
        if (child->surface->mapped)
        {
            any |= callbacks(child->surface, move_to);
        }
    }
    return any;
}

static unsigned pages(unsigned width, unsigned height)
{
    unsigned data = (width * height + 1023) / 1024;
    return data + (data + 511) / 512;
}

/* Reserve one replacement for the largest window across all peers. */
int bridge_picture_room(struct bridge* bridge, const struct picture* replacing, gui_rect size)
{
    unsigned total = pages(size.width, size.height), largest = total;
    struct bridge_peer* peer;
    wl_list_for_each(peer, &bridge->peers, link)
    {
        struct comp_surface* surface;
        wl_list_for_each(surface, &peer->session.stack, stack_link)
        {
            struct picture* p = &surface->xdg->native.window->picture;
            if (p == replacing)
            {
                continue;
            }
            unsigned charge = pages(p->native.displayed_width, p->native.displayed_height);
            unsigned pending = pages(p->native.width, p->native.height);
            if (pending > charge)
            {
                charge = pending;
            }
            total += charge;
            if (charge > largest)
            {
                largest = charge;
            }
        }
    }
    if (total + largest > 2 * pages(bridge->max_pixels, 1) || wl_list_empty(&bridge->peers))
    {
        return 0;
    }
    peer = wl_container_of(bridge->peers.next, peer, link);
    struct ok_window_budget space = gui_native_space(peer->fd);
    unsigned room = replacing && replacing->native.displayed_width ? space.available_pixels : space.pair_pixels;
    return (unsigned)size.width * size.height <= room;
}

static void reoffer(struct bridge_window* window)
{
    if (!window->refused_size)
    {
        window->refused_size = 1;
        struct gui_native* native = &window->picture.native;
        comp_xdg_request_size(window->root, native->displayed_width, native->displayed_height, 0);
    }
}

/* The old snapshot stays live until copying the replacement succeeds. */
static int resize_room(struct comp_surface* root, int width, int height, gui_rect box)
{
    struct bridge_peer* peer = peer_of(root->server);
    struct picture* picture = &root->xdg->native.window->picture;
    return ((width == root->width && height == root->height) || storage_room(peer, (size_t)width * height * 4))
           && ((box.width == picture->native.width && box.height == picture->native.height)
               || bridge_picture_room(peer->bridge, picture, box));
}

int bridge_refuse_resize(struct comp_surface* root, struct wl_shm_buffer* shm)
{
    if (!shm || !root->mapped || !root->xdg || !root->xdg->toplevel)
    {
        return 0;
    }
    struct bridge_role* role = &root->xdg->native;
    struct bridge_window* window = role->window;
    int width = wl_shm_buffer_get_width(shm), height = wl_shm_buffer_get_height(shm);
    if (!window || !window->picture.native.displayed_width || (unsigned)width > OK_WINDOW_MAX_EDGE
        || (unsigned)height > OK_WINDOW_MAX_EDGE)
    {
        return 0;
    }
    gui_rect box;
    if (!role->pending.width && role->geometry.width)
    {
        geometry(root, &box);
    }
    else
    {
        box = picture_bounds_for(root, width, height);
        if (clamp_geometry(root, &box))
        {
            return 0;
        }
    }
    if (resize_room(root, width, height, box))
    {
        window->refused_size = 0;
        return 0;
    }
    role->pending.width = 0;
    reoffer(window);
    return 1;
}

static int reclaim(struct bridge* bridge)
{
    struct bridge_peer* peer;
    int freed = 0;
    wl_list_for_each(peer, &bridge->peers, link)
    {
        struct comp_surface* surface;
        wl_list_for_each(surface, &peer->session.stack, stack_link) freed +=
            picture_reclaim(&surface->xdg->native.window->picture, peer->fd, 1);
    }
    return freed;
}

int bridge_paint(struct bridge_peer* peer, uint32_t now)
{
    int timeout = -1;
    struct comp_surface* root;
    wl_list_for_each(root, &peer->server.surfaces, link)
    {
        if (root == peer->server.seat.cursor_surface && peer->server.seat.pointer_focus
            && !wl_list_empty(&root->frames))
        {
            uint32_t elapsed = now - peer->cursor_frame;
            if (peer->cursor_started && elapsed < 17)
            {
                timeout = 17 - (int)elapsed;
            }
            else
            {
                peer->cursor_frame = now;
                peer->cursor_started = 1;
                finish_callbacks(&root->frames, 1, now);
            }
        }
    }
    wl_list_for_each(root, &peer->session.stack, stack_link)
    {
        if (!root->mapped || root == peer->dismissing)
        {
            continue;
        }
        int capture = root->xdg->native.grab_serial && !root->xdg->native.window->picture.native.displayed_width;
        if (capture && (peer->dismissal || root->xdg->parent != (peer->grab ? peer->grab : peer->keyboard_root)))
        {
            dismiss(root);
            return 0;
        }
        struct bridge_window* window = root->xdg->native.window;
        struct picture* picture = &window->picture;
        gui_rect box;
        if (geometry(root, &box) || (!picture->native.window && create_window(window, peer->fd, box))
            || attributes(window, peer->fd))
        {
            wl_client_post_implementation_error(peer->client, "cannot fit native window");
            bridge_fail(peer);
            break;
        }
        if (root->xdg->popup)
        {
            if (box.width > root->xdg->positioner.width)
            {
                box.width = root->xdg->positioner.width;
            }
            if (box.height > root->xdg->positioner.height)
            {
                box.height = root->xdg->positioner.height;
            }
        }
        gui_native_fit(&box.width, &box.height, peer->bridge->max_pixels);
        if ((box.width != picture->native.width || box.height != picture->native.height)
            && !bridge_picture_room(peer->bridge, picture, box)
            && (!reclaim(peer->bridge) || !bridge_picture_room(peer->bridge, picture, box)))
        {
            if (root->xdg->popup)
            {
                dismiss(root);
                return 0;
            }
            if (!picture->native.displayed_width)
            {
                wl_client_post_no_memory(peer->client);
                bridge_fail(peer);
                break;
            }
            reoffer(window);
            continue;
        }
        picture_place(picture, box);
        picture_reclaim(picture, peer->fd, root->xdg->minimized);
        if (!picture->native.pending.count && callbacks(root, NULL))
        {
            gui_native_damage(&picture->native, (gui_rect){0, 0, 1, 1});
        }
        int result = picture_present(picture, root, peer->fd, now, &peer->copied);
        if (result < 0 && (errno == ENOSPC || errno == ENOMEM))
        {
            if (reclaim(peer->bridge))
            {
                result = picture_present(picture, root, peer->fd, now, &peer->copied);
            }
            if (result < 0 && (errno == ENOSPC || errno == ENOMEM))
            {
                gui_native_pressure(&picture->native, gui_native_slot(&picture->native), now);
                result = 0;
            }
        }
        if (!result && picture->native.failures >= GUI_PRESSURE_LIMIT)
        {
            if (root->xdg->popup)
            {
                dismiss(root);
                return 0;
            }
            if (!picture->native.displayed_width)
            {
                wl_client_post_no_memory(peer->client);
                bridge_fail(peer);
                break;
            }
            reoffer(window);
            continue;
        }
        if (result < 0 && errno == EOVERFLOW && box.width * box.height > 1)
        {
            peer->bridge->max_pixels = gui_native_overflow(peer->fd, box.width * box.height);
            gui_native_fit(&box.width, &box.height, peer->bridge->max_pixels);
            if (root->xdg->toplevel)
            {
                comp_xdg_request_size(root, box.width, box.height, 0);
            }
            timeout = 0;
            continue;
        }
        if (result == PICTURE_DEFERRED)
        {
            timeout = 0;
            continue;
        }
        if (result < 0 && errno == E2BIG)
        {
            wl_client_post_implementation_error(peer->client, "too much work in one picture");
        }
        if (result < 0 && root->xdg->popup && (errno == ENXIO || errno == EINVAL))
        {
            dismiss(root);
            /* Descendants may have been removed from this iteration too. */
            return 0;
        }
        if (result < 0)
        {
            bridge_fail(peer);
            break;
        }
        if (result)
        {
            callbacks(root, &window->presenting);
            bridge_accepted(window, now);
            if (capture)
            {
                peer->grab = root;
                comp_seat_focus_keyboard(root->server, root);
            }
        }
        int delay = gui_native_timeout(&picture->native, now);
        if (delay >= 0 && (timeout < 0 || delay < timeout))
        {
            timeout = delay;
        }
    }
    return timeout;
}

void bridge_dismiss_pending(struct bridge_peer* peer)
{
    peer->dismissal = 0;
    peer->press = 0;
    peer->outside = 0;
    if (peer->dismissing)
    {
        dismiss(peer->dismissing);
    }
}

void bridge_event(struct bridge_peer* peer, const struct ok_window_event* event)
{
    if (peer->dismissal)
    {
        if (event->type == OK_WINDOW_EVENT_BUTTON && event->values[1] && event->serial == peer->outside
            && peer->outside)
        {
            bridge_dismiss_pending(peer);
            return;
        }
        /* Without the old recipient or a serial a queued activation is ambiguous. */
        if ((!peer->outside || !peer->dismissing) && event->values[1]
            && (event->type == OK_WINDOW_EVENT_KEY || event->type == OK_WINDOW_EVENT_BUTTON))
        {
            return;
        }
    }
    if (event->type == OK_WINDOW_EVENT_DESKTOP_ENDED)
    {
        peer->bridge->globals.quit = 1;
        return;
    }
    if (event->type == OK_WINDOW_EVENT_CLIPBOARD)
    {
        clipboard_refresh(peer);
        return;
    }
    if (!event->window)
    {
        bridge_input(peer, NULL, event);
        return;
    }
    struct comp_surface* root;
    wl_list_for_each(root, &peer->session.stack, stack_link)
    {
        struct comp_xdg_surface* xdg = root->xdg;
        struct bridge_window* window = xdg->native.window;
        if (window->picture.native.window != event->window)
        {
            continue;
        }
        switch (event->type)
        {
            case OK_WINDOW_EVENT_CONFIGURE:
                xdg->native.offered = event->serial;
                if (xdg->toplevel)
                {
                    window->attributes.state = event->values[2];
                    xdg->maximized = !!(event->values[2] & OK_WINDOW_STATE_MAXIMIZED);
                    xdg->minimized = !!(event->values[2] & OK_WINDOW_STATE_MINIMIZED);
                    picture_reclaim(&window->picture, peer->fd, xdg->minimized);
                    window->refused_size = 0;
                    gui_rect offer = {0, 0, event->values[0], event->values[1]};
                    if (window->picture.native.displayed_width && offer.width > 0 && offer.height > 0
                        && ((unsigned)offer.width > OK_WINDOW_MAX_EDGE || (unsigned)offer.height > OK_WINDOW_MAX_EDGE
                            || !resize_room(root, offer.width, offer.height, offer)))
                    {
                        reoffer(window);
                        break;
                    }
                }
                else if (xdg->popup)
                {
                    int x = event->values[2], y = event->values[3];
                    if (xdg->configured_once)
                    {
                        if (x != xdg->popup_x || y != xdg->popup_y || xdg->positioner.width != event->values[0]
                            || xdg->positioner.height != event->values[1])
                        {
                            dismiss(root);
                        }
                        break;
                    }
                    xdg->popup_x = x;
                    xdg->popup_y = y;
                }
                int width = event->values[0], height = event->values[1];
                gui_native_fit(&width, &height, peer->bridge->max_pixels);
                comp_xdg_request_size(root, width, height, 0);
                break;
            case OK_WINDOW_EVENT_CLOSE:
                comp_xdg_close(root);
                break;
            case OK_WINDOW_EVENT_DISMISSED:
                if (xdg->popup && xdg->native.grab_serial)
                {
                    peer->dismissal = 1;
                    peer->outside = event->serial;
                    /* A parent dismissal also retires its grabbed descendants. */
                    if (!peer->dismissing || peer->dismissing->xdg->parent == root)
                    {
                        peer->dismissing = root;
                    }
                    peer->press = 0;
                }
                else if (xdg->popup)
                {
                    dismiss(root);
                }
                break;
            case OK_WINDOW_EVENT_FRAME:
            case OK_WINDOW_EVENT_BUFFER_RELEASED:
                if (gui_native_event(&window->picture.native, event) == GUI_NATIVE_FRAME)
                {
                    finish_callbacks(&window->presenting, 1, event->milliseconds);
                }
                else if (event->type == OK_WINDOW_EVENT_BUFFER_RELEASED)
                {
                    picture_reclaim(&window->picture, peer->fd, xdg->minimized);
                }
                break;
            default:
                bridge_input(peer, root, event);
                break;
        }
        return;
    }
}
