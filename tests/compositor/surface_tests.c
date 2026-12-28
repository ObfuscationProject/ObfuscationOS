/* Exercise the real buffer copy with a single row or column of shm pixels. */
#define _GNU_SOURCE
#include "compositor.h"

#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>

static int buffer_width, buffer_height, errors, releases, refused;
static uint32_t data[32767];

static void buffer_error(struct wl_resource* resource, uint32_t code, const char* message, ...)
{
    assert(code == WL_SHM_ERROR_INVALID_STRIDE);
    ++errors;
}

static int reject_clip, reject_image; /* the image to fail, counted from the next one */

static pixman_image_t* create_image(pixman_format_code_t format, int width, int height, uint32_t* bits, int stride)
{
    return reject_image && !--reject_image ? NULL : pixman_image_create_bits(format, width, height, bits, stride);
}

static pixman_bool_t install_clip(pixman_image_t* image, const pixman_region32_t* clip)
{
    return !(clip && reject_clip) && pixman_image_set_clip_region32(image, clip);
}

#define pixman_image_set_clip_region32 install_clip
#define pixman_image_create_bits create_image
#define wl_resource_post_error buffer_error
#define wl_client_post_no_memory(client) (++refused)
#define wl_shm_buffer_get(resource) ((struct wl_shm_buffer*)data)
#define wl_shm_buffer_get_format(shm) WL_SHM_FORMAT_XRGB8888
#define wl_shm_buffer_get_width(shm) buffer_width
#define wl_shm_buffer_get_height(shm) buffer_height
#define wl_shm_buffer_get_stride(shm) (4 * buffer_width)
#define wl_shm_buffer_begin_access(shm) ((void)0)
#define wl_shm_buffer_get_data(shm) data
#define wl_shm_buffer_end_access(shm) ((void)0)
#define wl_buffer_send_release(resource) (++releases)
#include "../../apps/compositor/surface.c"

void test_buffers(void)
{
    struct comp_surface surface = {0};
    pixman_region32_t damage;
    pixman_region32_init(&damage);
    pixman_image_t* image = NULL;
    buffer_width = COMP_MAX_SIZE;
    buffer_height = 1;
    data[0] = 0xff112233;
    assert(!copy_buffer(&surface, NULL, &image, &damage));
    assert(image && pixman_image_get_data(image)[0] == data[0] && releases == 1);
    pixman_image_t* before = image;
    buffer_width = 32767;
    assert(copy_buffer(&surface, NULL, &image, &damage) < 0);
    buffer_width = 1;
    buffer_height = 32767;
    assert(copy_buffer(&surface, NULL, &image, &damage) < 0);
    assert(errors == 2 && image == before && releases == 1);
    buffer_width = COMP_MAX_SIZE;
    buffer_height = 1;
    reject_clip = 1;
    pixman_region32_clear(&damage);
    pixman_region32_union_rect(&damage, &damage, 1, 0, 1, 1);
    data[0] = data[1] = 0xffabcdef;
    assert(!copy_buffer(&surface, NULL, &image, &damage));
    assert(pixman_image_get_data(image)[0] == 0xff112233 && pixman_image_get_data(image)[1] == data[1]);
    reject_clip = 0;
    /* Without memory for the new image, or for the view of the client's, the
     * old one stays, still with the surface's reference. */
    before = pixman_image_ref(image);
    buffer_width = 1;
    for (int i = 1; i <= 2; ++i)
    {
        reject_image = i;
        assert(copy_buffer(&surface, NULL, &image, &damage) < 0);
        assert(refused == i && image == before && releases == 2);
    }
    assert(!pixman_image_unref(before));
    pixman_image_unref(image);
    pixman_region32_fini(&damage);
}

static void check_outer(struct comp_surface* surface)
{
    int box[4];
    comp_window_box(surface, box);
    pixman_box32_t outer = {box[0], box[1], box[0] + box[2] + COMP_SHADOW, box[1] + box[3] + COMP_SHADOW};
    assert(pixman_region32_contains_rectangle(&surface->server->damage, &outer) == PIXMAN_REGION_IN);
}

void test_resize(struct comp_server* server)
{
    struct comp_xdg_surface xdg = {.ssd = 1};
    struct comp_surface window = {
        .server = server,
        .session = server->shown,
        .role = COMP_ROLE_TOPLEVEL,
        .xdg = &xdg,
        .mapped = 1,
        .x = 5,
        .y = 36,
        .width = 82,
        .height = 32
    };
    wl_list_init(&window.children);
    window.image = pixman_image_create_bits(PIXMAN_x8r8g8b8, 82, 32, NULL, 0);
    const int widths[] = {40, 82, 82, 82};
    for (unsigned i = 0; i < 4; ++i)
    {
        if (i == 2)
        {
            xdg.ssd = 0;
        }
        struct comp_surface previous = window;
        pixman_region32_clear(&server->damage);
        pixman_region32_t damage;
        pixman_region32_init_rect(&damage, 0, 0, (unsigned)widths[i], 32);
        pixman_image_t* next =
            pixman_image_create_bits(i == 2 ? PIXMAN_a8r8g8b8 : PIXMAN_x8r8g8b8, widths[i], 32, NULL, 0);
        assert(next);
        apply_content(&window, next, &damage, 1);
        check_outer(&previous);
        check_outer(&window);
        assert(comp_window_shadow(&window) == (i != 2));
        pixman_region32_fini(&damage);
    }
    pixman_region32_clear(&server->damage);
    comp_window_set_maximized(&window, 1);
    assert(!comp_window_shadow(&window));
    check_outer(&window);
    pixman_image_unref(window.image);
}

static struct wl_client* new_client(struct comp_server* server, int* peer)
{
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    struct wl_client* client = wl_client_create(server->display, pair[0]);
    assert(client);
    *peer = pair[1];
    return client;
}

static struct comp_surface* new_surface(struct comp_server* server, struct wl_client* client)
{
    struct wl_resource* compositor = wl_resource_create(client, &wl_compositor_interface, 5, 0);
    assert(compositor);
    wl_resource_set_implementation(compositor, &compositor_implementation, server, NULL);
    compositor_create_surface(client, compositor, 0);
    struct comp_surface* surface = wl_container_of(server->surfaces.next, surface, link);
    surface->session = server->shown;
    return surface;
}

static struct comp_subsurface* new_child(struct comp_surface* surface, struct comp_surface* parent)
{
    struct wl_client* client = wl_resource_get_client(surface->resource);
    struct wl_resource* subcompositor = wl_resource_create(client, &wl_subcompositor_interface, 1, 0);
    assert(subcompositor);
    subcompositor_get_subsurface(client, subcompositor, 0, surface->resource, parent->resource);
    assert(surface->sub);
    return surface->sub;
}

/* Attaches a buffer of that size (none for 0) and commits. */
static void commit(struct comp_surface* surface, int size)
{
    if (size)
    {
        struct wl_client* client = wl_resource_get_client(surface->resource);
        buffer_width = buffer_height = size;
        set_pending_buffer(surface, wl_resource_create(client, &wl_buffer_interface, 1, 0));
        surface->pending_attached = 1;
    }
    surface_commit(NULL, surface->resource);
}

/* A subsurface that stops being synchronized with a state still cached. */
void test_cache(struct comp_server* server)
{
    int peer;
    struct wl_client* client = new_client(server, &peer);
    for (int nested = 0; nested <= 1; ++nested)
    {
        struct comp_surface *top = new_surface(server, client), *middle = new_surface(server, client),
                            *child = new_surface(server, client);
        top->mapped = 1;
        struct comp_subsurface* between = new_child(middle, top);
        struct comp_subsurface* sub = new_child(child, middle);
        sub->sync = !nested;
        commit(middle, 8);
        commit(child, 20);
        commit(middle, 0);
        commit(top, 0);
        assert(child->mapped && child->width == 20 && !child->cached);
        /* A commit without a buffer caches the image the surface shows. */
        commit(child, 0);
        assert(child->cached && child->cached_image == child->image);
        if (nested)
        {
            subsurface_set_desync(NULL, between->resource);
        }
        else
        {
            wl_resource_destroy(sub->resource);
        }
        commit(child, 40);
        assert(!child->cached && !child->cached_image && child->width == 40);
        commit(middle, 0);
        if (nested)
        {
            /* The cached picture is older than the commit that finds it. */
            between->sync = 1;
            commit(child, 30);
            assert(child->cached && child->width == 40);
            between->sync = 0;
            commit(child, 0);
            assert(!child->cached && child->width == 30);
        }
    }
    wl_client_destroy(client);
    close(peer);
    assert(wl_list_empty(&server->surfaces));
}

/* The keyboard comes back from a layer surface to a window whose first
 * configure said activated: the frame changes although the state does not. */
void test_focus(struct comp_server* server)
{
    int peer;
    struct wl_client* client = new_client(server, &peer);
    struct comp_surface* window = new_surface(server, client);
    struct comp_xdg_surface xdg = {.ssd = 1, .activated = 1, .toplevel = window->resource, .surface = window};
    window->role = COMP_ROLE_TOPLEVEL;
    window->xdg = &xdg;
    window->mapped = 1;
    window->x = 5;
    window->y = 36;
    window->width = window->height = 32;
    pixman_region32_clear(&server->damage);
    comp_seat_focus_keyboard(server, window);
    check_outer(window);
    pixman_region32_clear(&server->damage);
    comp_seat_focus_keyboard(server, NULL);
    check_outer(window);
    window->image = pixman_image_create_bits(PIXMAN_x8r8g8b8, 32, 32, NULL, 0);
    assert(window->image);
    wl_list_insert(&window->session->stack, &window->stack_link);
    server->seat.pointer_x = wl_fixed_from_int(14);
    server->seat.pointer_y = wl_fixed_from_int(45);
    comp_seat_pointer_update(server, 1);
    assert(server->seat.pointer_focus == window);
    pixman_region32_t empty;
    pixman_region32_init(&empty);
    apply_input(window, &empty);
    assert(!server->seat.pointer_focus);
    int sx, sy;
    assert(!comp_surface_at(server, 14, 45, &sx, &sy));
    assert(comp_surface_at(server, 14, 35, &sx, &sy) == window);
    server->seat.pointer_focus = window;
    server->lease_presented = 1;
    for (int down = 1; down >= 0; --down)
    {
        comp_seat_input(server, 0, COMP_EV_KEY, COMP_BTN_LEFT, down, UINT64_MAX);
        comp_seat_input(server, 0, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
        assert(!server->seat.pointer_focus && !server->seat.button_grab);
    }
    pixman_region32_fini(&empty);
    wl_list_remove(&window->stack_link);
    wl_list_init(&window->stack_link);
    window->mapped = 0;
    window->role = COMP_ROLE_NONE;
    window->xdg = NULL;
    wl_client_destroy(client);
    close(peer);
}
