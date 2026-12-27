/*
 * The random clients of repaint_tests.c: windows with and without a frame,
 * popups, nested subsurfaces, layer surfaces and cursors, which are made,
 * resized, moved, restacked, repainted in part, unmapped and destroyed in any
 * order the protocols allow.
 */
#define _GNU_SOURCE
#include "random_client.h"

#include "ok-shell-v1-client-protocol.h"
#include "wayland-client.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum kind
{
    WINDOW,
    POPUP,
    SUBSURFACE,
    LAYER,
    CURSOR
};

static const char* const kind_names[] = {"window", "popup", "subsurface", "layer", "cursor"};

enum
{
    SURFACES = 14,
    POOL_WIDTH = 600,
    POOL_HEIGHT = 500,
    /* A buffer destroyed between its attach and the commit is not attached. */
    BUFFERS_KEPT = 64
};

struct random_surface
{
    int used, configured, mapped, unacknowledged, close, argb;
    enum kind kind;
    int width, height, asked_width, asked_height;
    uint32_t serial;
    struct random_surface* parent; /* NULL: none, or gone */
    struct wl_surface* surface;
    struct xdg_surface* xdg;
    struct xdg_toplevel* toplevel;
    struct xdg_popup* popup;
    struct wl_subsurface* subsurface;
    struct zxdg_toplevel_decoration_v1* decoration;
    struct ok_layer_surface_v1* layer;
};

struct random_client
{
    struct wl_display* display;
    struct wl_compositor* compositor;
    struct wl_subcompositor* subcompositor;
    struct wl_shm* shm;
    struct xdg_wm_base* wm_base;
    struct zxdg_decoration_manager_v1* decorations;
    struct ok_shell_v1* shell;
    struct wl_seat* seat;
    struct wl_pointer* pointer;
    uint32_t enter_serial;
    int greeter;
    int width, height, done;
    struct ok_display_v1* modes;
    unsigned seconds, count;
    struct random_surface surfaces[SURFACES];
    struct wl_shm_pool* pool;
    uint32_t* pixels;
    struct wl_buffer* buffers[BUFFERS_KEPT];
    unsigned attached;
};

static random_source* next_random;

/* 0 .. limit-1 */
static int below(int limit)
{
    return (int)(next_random() % (unsigned)limit);
}

/* Events */

static void pointer_enter(
    void* data,
    struct wl_pointer* pointer,
    uint32_t serial,
    struct wl_surface* surface,
    wl_fixed_t x,
    wl_fixed_t y
)
{
    ((struct random_client*)data)->enter_serial = serial;
}

static void pointer_leave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface)
{
}

static void pointer_motion(void* data, struct wl_pointer* pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
}

static void pointer_button(
    void* data,
    struct wl_pointer* pointer,
    uint32_t serial,
    uint32_t time,
    uint32_t button,
    uint32_t state
)
{
}

static void pointer_axis(void* data, struct wl_pointer* pointer, uint32_t time, uint32_t axis, wl_fixed_t value)
{
}

static void pointer_frame(void* data, struct wl_pointer* pointer)
{
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
};

static void ping(void* data, struct xdg_wm_base* wm_base, uint32_t serial)
{
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {.ping = ping};

static void geometry(
    void* data,
    struct wl_output* output,
    int x,
    int y,
    int w,
    int h,
    int sub,
    const char* make,
    const char* model,
    int transform
)
{
}

static void mode(void* data, struct wl_output* output, uint32_t flags, int w, int h, int rate)
{
    struct random_client* client = data;
    assert(flags & WL_OUTPUT_MODE_CURRENT);
    client->width = w;
    client->height = h;
    client->done = 0;
}

static void done(void* data, struct wl_output* output)
{
    ((struct random_client*)data)->done = 1;
}

static void scale(void* data, struct wl_output* output, int factor)
{
    assert(factor == 1);
}
static const struct wl_output_listener output_events =
    {.geometry = geometry, .mode = mode, .done = done, .scale = scale};

void random_client_check_output(struct random_client* client, int width, int height)
{
    assert(client->done && client->width == width && client->height == height);
}

static void size_event(void* data, struct ok_display_v1* modes, uint32_t w, uint32_t h)
{
    struct random_client* client = data;
    assert(w && h);
    ++client->count;
}

static void state_event(
    void* data,
    struct ok_display_v1* modes,
    uint32_t active,
    int32_t hint,
    uint32_t status,
    uint32_t seconds
)
{
    struct random_client* client = data;
    assert(active < client->count && hint < (int)client->count);
    client->seconds = seconds;
}
static const struct ok_display_v1_listener mode_events = {.mode = size_event, .state = state_event};

struct ok_display_v1* random_client_modes(struct random_client* client)
{
    return client->modes;
}

unsigned random_client_seconds(struct random_client* client)
{
    return client->seconds;
}

static void global(void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
{
    struct random_client* client = data;

    const struct
    {
        const struct wl_interface* interface;
        void** object;
        uint32_t version;
    } wanted[] = {
        {&wl_compositor_interface, (void**)&client->compositor, 4},
        {&wl_subcompositor_interface, (void**)&client->subcompositor, 1},
        {&wl_shm_interface, (void**)&client->shm, 1},
        {&xdg_wm_base_interface, (void**)&client->wm_base, 1},
        {&zxdg_decoration_manager_v1_interface, (void**)&client->decorations, 1},
        {&ok_shell_v1_interface, (void**)&client->shell, 1},
        {&wl_seat_interface, (void**)&client->seat, 5},
    };

    if (!strcmp(interface, ok_display_v1_interface.name))
    {
        client->modes = wl_registry_bind(registry, name, &ok_display_v1_interface, 1);
        ok_display_v1_add_listener(client->modes, &mode_events, client);
    }
    if (!strcmp(interface, wl_output_interface.name))
    {
        struct wl_output* output = wl_registry_bind(registry, name, &wl_output_interface, 3);
        wl_output_add_listener(output, &output_events, client);
    }
    for (size_t i = 0; i < sizeof(wanted) / sizeof(wanted[0]); ++i)
    {
        if (!strcmp(interface, wanted[i].interface->name))
        {
            *wanted[i].object = wl_registry_bind(
                registry,
                name,
                wanted[i].interface,
                version < wanted[i].version ? version : wanted[i].version
            );
        }
    }
}

static void global_remove(void* data, struct wl_registry* registry, uint32_t name)
{
}

static const struct wl_registry_listener registry_listener = {.global = global, .global_remove = global_remove};

static void configured(struct random_surface* surface, uint32_t serial)
{
    surface->serial = serial;
    surface->configured = surface->unacknowledged = 1;
}

static void asked(struct random_surface* surface, int32_t width, int32_t height)
{
    surface->asked_width = width;
    surface->asked_height = height;
}

static void xdg_configure(void* data, struct xdg_surface* xdg, uint32_t serial)
{
    configured(data, serial);
}

static const struct xdg_surface_listener xdg_listener = {.configure = xdg_configure};

static void toplevel_configure(
    void* data,
    struct xdg_toplevel* toplevel,
    int32_t width,
    int32_t height,
    struct wl_array* states
)
{
    asked(data, width, height);
}

static void toplevel_close(void* data, struct xdg_toplevel* toplevel)
{
    ((struct random_surface*)data)->close = 1;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
};

static void popup_configure(void* data, struct xdg_popup* popup, int32_t x, int32_t y, int32_t width, int32_t height)
{
    asked(data, width, height);
}

static void popup_done(void* data, struct xdg_popup* popup)
{
    ((struct random_surface*)data)->close = 1;
}

static const struct xdg_popup_listener popup_listener = {.configure = popup_configure, .popup_done = popup_done};

static void layer_configure(
    void* data,
    struct ok_layer_surface_v1* layer,
    uint32_t serial,
    uint32_t width,
    uint32_t height
)
{
    asked(data, (int32_t)width, (int32_t)height);
    configured(data, serial);
}

static void layer_closed(void* data, struct ok_layer_surface_v1* layer)
{
    ((struct random_surface*)data)->close = 1;
}

static const struct ok_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .dismissed = layer_closed,
    .closed = layer_closed,
};

/* The connection */

void random_client_dispatch(struct random_client* client)
{
    if (wl_display_get_error(client->display))
    {
        return;
    }
    wl_display_dispatch_pending(client->display);
    wl_display_flush(client->display);
    if (wl_display_prepare_read(client->display) == 0)
    {
        struct pollfd ready = {.fd = wl_display_get_fd(client->display), .events = POLLIN};
        if (poll(&ready, 1, 0) > 0)
        {
            wl_display_read_events(client->display);
        }
        else
        {
            wl_display_cancel_read(client->display);
        }
    }
    wl_display_dispatch_pending(client->display);
    wl_display_flush(client->display);
}

int random_client_error(const struct random_client* client)
{
    return wl_display_get_error(client->display);
}

struct random_client* random_client_open(int fd, int greeter, random_exchange* exchange)
{
    struct random_client* client = calloc(1, sizeof(*client));
    assert(client);
    client->greeter = greeter;
    client->display = wl_display_connect_to_fd(fd);
    assert(client->display);
    struct wl_registry* registry = wl_display_get_registry(client->display);
    wl_registry_add_listener(registry, &registry_listener, client);
    /* Not dispatched by the exchange before the caller knows it. */
    for (int i = 0; i < 4; ++i)
    {
        random_client_dispatch(client);
        exchange();
    }
    random_client_dispatch(client);
    assert(client->compositor && client->subcompositor && client->shm && client->wm_base);
    assert(client->decorations && client->shell && client->seat);
    client->pointer = wl_seat_get_pointer(client->seat);
    wl_pointer_add_listener(client->pointer, &pointer_listener, client);
    xdg_wm_base_add_listener(client->wm_base, &wm_base_listener, client);
    const size_t size = (size_t)POOL_WIDTH * POOL_HEIGHT * sizeof(uint32_t);
    const int memory = memfd_create("random-client", MFD_CLOEXEC);
    assert(memory >= 0 && !ftruncate(memory, (off_t)size));
    client->pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, memory, 0);
    assert(client->pixels != MAP_FAILED);
    client->pool = wl_shm_create_pool(client->shm, memory, (int32_t)size);
    close(memory);
    return client;
}

/* Surfaces */

static struct random_surface* new_surface(struct random_client* client, enum kind kind)
{
    for (int i = 0; i < SURFACES; ++i)
    {
        struct random_surface* surface = &client->surfaces[i];
        if (!surface->used)
        {
            memset(surface, 0, sizeof(*surface));
            surface->used = 1;
            surface->kind = kind;
            surface->surface = wl_compositor_create_surface(client->compositor);
            return surface;
        }
    }
    return NULL;
}

/* One of a kind (-1: of any), or NULL. */
static struct random_surface* pick(struct random_client* client, int kind)
{
    struct random_surface* found[SURFACES];
    int count = 0;
    for (int i = 0; i < SURFACES; ++i)
    {
        if (client->surfaces[i].used && (kind < 0 || (int)client->surfaces[i].kind == kind))
        {
            found[count++] = &client->surfaces[i];
        }
    }
    return count ? found[below(count)] : NULL;
}

static void destroy_surface(struct random_client* client, struct random_surface* surface)
{
    for (int i = 0; i < SURFACES; ++i)
    {
        struct random_surface* child = &client->surfaces[i];
        if (child->used && child->parent == surface)
        {
            if (child->kind == POPUP)
            {
                destroy_surface(client, child);
            }
            child->parent = NULL;
        }
    }
    if (surface->subsurface)
    {
        wl_subsurface_destroy(surface->subsurface);
    }
    if (surface->decoration)
    {
        zxdg_toplevel_decoration_v1_destroy(surface->decoration);
    }
    if (surface->popup)
    {
        xdg_popup_destroy(surface->popup);
    }
    if (surface->toplevel)
    {
        xdg_toplevel_destroy(surface->toplevel);
    }
    if (surface->xdg)
    {
        xdg_surface_destroy(surface->xdg);
    }
    if (surface->layer)
    {
        ok_layer_surface_v1_destroy(surface->layer);
    }
    wl_surface_destroy(surface->surface);
    memset(surface, 0, sizeof(*surface));
}

/* Attaches a picture; with `part` only a rectangle of it is damaged, when size
 * and format stay. The pool holds one picture at a time: the compositor copies
 * it when the commit arrives, before the next step. */
static void attach(struct random_client* client, struct random_surface* surface, int width, int height, int part)
{
    width = width > POOL_WIDTH ? POOL_WIDTH : width < 1 ? 1 : width;
    height = height > POOL_HEIGHT ? POOL_HEIGHT : height < 1 ? 1 : height;
    part = part && surface->mapped && width == surface->width && height == surface->height;
    if (!part)
    {
        surface->argb = below(2);
    }
    surface->width = width;
    surface->height = height;
    const uint32_t colour = next_random(), alpha = surface->argb ? next_random() % 256 : 255;
    const uint32_t value = alpha << 24 | (colour >> 16 & 255) * alpha / 255 << 16
                           | (colour >> 8 & 255) * alpha / 255 << 8 | (colour & 255) * alpha / 255;
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            client->pixels[y * width + x] = value ^ (surface->argb ? 0 : (uint32_t)(7 * x + 13 * y) & 0x3f);
        }
    }
    struct wl_buffer* buffer = wl_shm_pool_create_buffer(
        client->pool,
        0,
        width,
        height,
        4 * width,
        surface->argb ? WL_SHM_FORMAT_ARGB8888 : WL_SHM_FORMAT_XRGB8888
    );
    const int x = part ? below(width) : 0, y = part ? below(height) : 0;
    wl_surface_attach(surface->surface, buffer, 0, 0);
    wl_surface_damage_buffer(
        surface->surface,
        x,
        y,
        part ? 1 + below(width - x) : width,
        part ? 1 + below(height - y) : height
    );
    struct wl_buffer** kept = &client->buffers[client->attached++ % BUFFERS_KEPT];
    if (*kept)
    {
        wl_buffer_destroy(*kept);
    }
    *kept = buffer;
}

/* The steps */

static void new_window(struct random_client* client, char* what, size_t size)
{
    struct random_surface* surface = new_surface(client, WINDOW);
    if (!surface)
    {
        return;
    }
    surface->xdg = xdg_wm_base_get_xdg_surface(client->wm_base, surface->surface);
    xdg_surface_add_listener(surface->xdg, &xdg_listener, surface);
    surface->toplevel = xdg_surface_get_toplevel(surface->xdg);
    xdg_toplevel_add_listener(surface->toplevel, &toplevel_listener, surface);
    if (below(2))
    {
        surface->decoration =
            zxdg_decoration_manager_v1_get_toplevel_decoration(client->decorations, surface->toplevel);
        zxdg_toplevel_decoration_v1_set_mode(surface->decoration, 1 + (uint32_t)below(2));
    }
    xdg_toplevel_set_title(surface->toplevel, "A window");
    wl_surface_commit(surface->surface);
    snprintf(what, size, "a new window");
}

static void new_popup(struct random_client* client, char* what, size_t size)
{
    struct random_surface *parent = pick(client, below(3) ? WINDOW : POPUP), *surface;
    if (!parent || !parent->mapped || !(surface = new_surface(client, POPUP)))
    {
        return;
    }
    surface->parent = parent;
    struct xdg_positioner* positioner = xdg_wm_base_create_positioner(client->wm_base);
    xdg_positioner_set_size(positioner, 10 + below(100), 10 + below(100));
    xdg_positioner_set_anchor_rect(positioner, below(30), below(30), 10, 10);
    xdg_positioner_set_anchor(positioner, (uint32_t)below(9));
    xdg_positioner_set_gravity(positioner, (uint32_t)below(9));
    xdg_positioner_set_constraint_adjustment(positioner, (uint32_t)below(64));
    surface->xdg = xdg_wm_base_get_xdg_surface(client->wm_base, surface->surface);
    xdg_surface_add_listener(surface->xdg, &xdg_listener, surface);
    surface->popup = xdg_surface_get_popup(surface->xdg, parent->xdg, positioner);
    xdg_popup_add_listener(surface->popup, &popup_listener, surface);
    xdg_positioner_destroy(positioner);
    wl_surface_commit(surface->surface);
    snprintf(what, size, "a new popup of a %s", kind_names[parent->kind]);
}

static void new_subsurface(struct random_client* client, char* what, size_t size)
{
    struct random_surface *parent = pick(client, -1), *surface;
    if (!parent || parent->kind == CURSOR || !(surface = new_surface(client, SUBSURFACE)))
    {
        return;
    }
    surface->parent = parent;
    surface->subsurface = wl_subcompositor_get_subsurface(client->subcompositor, surface->surface, parent->surface);
    if (below(2))
    {
        wl_subsurface_set_desync(surface->subsurface);
    }
    wl_subsurface_set_position(surface->subsurface, below(120) - 60, below(120) - 60);
    attach(client, surface, 1 + below(90), 1 + below(90), 0);
    wl_surface_commit(surface->surface);
    surface->configured = surface->mapped = 1;
    if (below(2))
    {
        wl_surface_commit(parent->surface);
    }
    snprintf(what, size, "a new subsurface of a %s", kind_names[parent->kind]);
}

static void new_layer(struct random_client* client, char* what, size_t size)
{
    static const uint32_t anchors[] = {1, 2, 4, 8, 5, 9, 6, 10, 0, 13, 7};
    struct random_surface* surface = new_surface(client, LAYER);
    if (!surface)
    {
        return;
    }
    const uint32_t index = client->greeter ? OK_SHELL_V1_LAYER_LOCK : (uint32_t)below(3);
    surface->layer = ok_shell_v1_get_layer_surface(client->shell, surface->surface, index);
    ok_layer_surface_v1_add_listener(surface->layer, &layer_listener, surface);
    ok_layer_surface_v1_set_size(surface->layer, 10 + (uint32_t)below(200), 10 + (uint32_t)below(60));
    const int anchor = below(sizeof(anchors) / sizeof(anchors[0]));
    ok_layer_surface_v1_set_anchor(surface->layer, anchors[anchor]);
    if (anchor < 4 && below(2)) /* a zone needs one edge */
    {
        ok_layer_surface_v1_set_exclusive_zone(surface->layer, (uint32_t)below(50));
    }
    if (client->greeter || index == OK_SHELL_V1_LAYER_PANEL)
    {
        ok_layer_surface_v1_set_anchor(surface->layer, client->greeter ? 15 : 13);
        ok_layer_surface_v1_set_exclusive_zone(surface->layer, client->greeter ? 0 : 32);
        ok_layer_surface_v1_set_size(surface->layer, 0, client->greeter ? 0 : 32);
    }
    ok_layer_surface_v1_set_keyboard(surface->layer, (uint32_t)below(3));
    wl_surface_commit(surface->surface);
    snprintf(what, size, "a new layer surface on layer %u", index);
}

static void set_cursor(struct random_client* client, char* what, size_t size)
{
    if (!below(4))
    {
        wl_pointer_set_cursor(client->pointer, client->enter_serial, NULL, 0, 0);
        snprintf(what, size, "the cursor hidden");
        return;
    }
    struct random_surface* surface = pick(client, CURSOR);
    if (!surface && !(surface = new_surface(client, CURSOR)))
    {
        return;
    }
    surface->configured = 1;
    wl_pointer_set_cursor(client->pointer, client->enter_serial, surface->surface, below(40) - 10, below(40) - 10);
    snprintf(what, size, "a cursor");
}

static void change_subsurface(struct random_surface* surface)
{
    switch (below(5))
    {
        case 0:
            wl_subsurface_set_position(surface->subsurface, below(120) - 60, below(120) - 60);
            break;
        case 1:
            wl_subsurface_place_above(surface->subsurface, surface->parent->surface);
            break;
        case 2:
            wl_subsurface_place_below(surface->subsurface, surface->parent->surface);
            break;
        case 3:
            wl_subsurface_set_sync(surface->subsurface);
            break;
        default:
            wl_subsurface_set_desync(surface->subsurface);
            break;
    }
    if (below(2))
    {
        wl_surface_commit(surface->parent->surface);
    }
}

static void change_layer(struct random_surface* surface)
{
    switch (below(4))
    {
        case 0:
            ok_layer_surface_v1_set_margin(surface->layer, below(40), below(40), below(40), below(40));
            break;
        case 1:
            ok_layer_surface_v1_set_size(surface->layer, 100, 40);
            ok_layer_surface_v1_set_anchor(surface->layer, 1u << below(4));
            break;
        case 2:
            ok_layer_surface_v1_set_size(surface->layer, 100, 40);
            ok_layer_surface_v1_set_anchor(surface->layer, 1u << below(4));
            ok_layer_surface_v1_set_exclusive_zone(surface->layer, (uint32_t)below(50));
            break;
        default:
            ok_layer_surface_v1_set_size(surface->layer, 10 + (uint32_t)below(200), 10 + (uint32_t)below(60));
            break;
    }
    wl_surface_commit(surface->surface);
}

static void change_window(struct random_client* client, struct random_surface* surface)
{
    char title[32];
    const int choice = below(7);
    if (choice > 3 && !surface->decoration && !surface->mapped)
    {
        surface->decoration =
            zxdg_decoration_manager_v1_get_toplevel_decoration(client->decorations, surface->toplevel);
    }
    switch (choice)
    {
        case 0:
            xdg_toplevel_set_maximized(surface->toplevel);
            break;
        case 1:
            xdg_toplevel_unset_maximized(surface->toplevel);
            break;
        case 2:
            xdg_toplevel_set_minimized(surface->toplevel);
            break;
        case 3:
            snprintf(title, sizeof(title), "Title %d", below(1000));
            xdg_toplevel_set_title(surface->toplevel, title);
            break;
        case 4:
        case 5:
            if (surface->decoration)
            {
                zxdg_toplevel_decoration_v1_set_mode(surface->decoration, (uint32_t)choice - 3);
            }
            break;
        default:
            if (surface->decoration && below(2))
            {
                zxdg_toplevel_decoration_v1_destroy(surface->decoration);
                surface->decoration = NULL;
            }
            break;
    }
}

/* A new picture, of a size the role allows. */
static void repaint(struct random_client* client, struct random_surface* surface, char* what, size_t size)
{
    int width = surface->width, height = surface->height;
    if (surface->kind == LAYER)
    {
        if (surface->unacknowledged)
        {
            ok_layer_surface_v1_ack_configure(surface->layer, surface->serial);
            surface->unacknowledged = 0;
        }
        width = surface->asked_width;
        height = surface->asked_height;
        if (!width)
        {
            return;
        }
    }
    else
    {
        int resized = 0;
        if (surface->xdg && surface->unacknowledged && (!surface->mapped || below(4)))
        {
            xdg_surface_ack_configure(surface->xdg, surface->serial);
            surface->unacknowledged = 0;
            resized = surface->asked_width > 0;
        }
        if (surface->mapped && !below(surface->kind == SUBSURFACE ? 3 : 6))
        {
            wl_surface_commit(surface->surface);
            snprintf(what, size, "a commit of a %s without a buffer", kind_names[surface->kind]);
            return;
        }
        if (resized)
        {
            width = surface->asked_width;
            height = surface->asked_height;
        }
        else if (!surface->mapped || !below(4))
        {
            width = surface->kind == CURSOR ? 1 + below(40) : 20 + below(200);
            height = surface->kind == CURSOR ? 1 + below(40) : 10 + below(150);
        }
    }
    attach(client, surface, width, height, below(3));
    wl_surface_commit(surface->surface);
    surface->mapped = 1;
    snprintf(
        what,
        size,
        "a %s painted %dx%d%s",
        kind_names[surface->kind],
        surface->width,
        surface->height,
        surface->argb ? " with alpha" : ""
    );
}

void random_client_step(struct random_client* client, random_source* next, char* what, size_t size)
{
    next_random = next;
    if (wl_display_get_error(client->display))
    {
        return;
    }
    for (int i = 0; i < SURFACES; ++i)
    {
        struct random_surface* surface = &client->surfaces[i];
        if (surface->used && surface->close)
        {
            surface->close = 0;
            if (surface->kind == POPUP || below(2))
            {
                destroy_surface(client, surface);
            }
        }
    }
    int choice = below(100);
    if (choice < 6 && !client->greeter)
    {
        new_window(client, what, size);
        return;
    }
    if (choice < 11 && !client->greeter)
    {
        new_popup(client, what, size);
        return;
    }
    if (choice < 17)
    {
        new_subsurface(client, what, size);
        return;
    }
    if (choice < 21)
    {
        new_layer(client, what, size);
        return;
    }
    if (choice < 24 && client->enter_serial)
    {
        set_cursor(client, what, size);
        return;
    }
    struct random_surface* surface = pick(client, -1);
    if (!surface)
    {
        return;
    }
    const char* name = kind_names[surface->kind];
    choice = below(100);
    if (choice < 6 || (surface->kind == SUBSURFACE && !surface->parent))
    {
        snprintf(what, size, "a %s destroyed", name);
        destroy_surface(client, surface);
    }
    else if (choice < 30 && surface->kind == SUBSURFACE)
    {
        change_subsurface(surface);
        snprintf(what, size, "a subsurface changed");
    }
    else if (choice < 26 && surface->kind == LAYER)
    {
        change_layer(surface);
        snprintf(what, size, "a layer surface changed");
    }
    else if (choice < 34 && surface->kind == WINDOW && surface->configured)
    {
        change_window(client, surface);
        snprintf(what, size, "a window changed");
    }
    else if (choice < 38 && surface->mapped && (surface->kind == SUBSURFACE || surface->kind == LAYER))
    {
        wl_surface_attach(surface->surface, NULL, 0, 0);
        wl_surface_commit(surface->surface);
        surface->mapped = 0;
        snprintf(what, size, "a %s unmapped", name);
    }
    else if (surface->configured)
    {
        repaint(client, surface, what, size);
    }
}
