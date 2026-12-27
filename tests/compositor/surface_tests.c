/* Exercise the real buffer copy with a single row or column of shm pixels. */
#define _GNU_SOURCE
#include "compositor.h"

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
