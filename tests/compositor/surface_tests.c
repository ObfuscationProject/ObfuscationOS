/* Exercise the real buffer copy with a single row or column of shm pixels. */
#define _GNU_SOURCE
#include "compositor.h"

#include <assert.h>

static int buffer_width, buffer_height, errors, releases;
static uint32_t data[32767];

static void buffer_error(struct wl_resource* resource, uint32_t code, const char* message, ...)
{
    assert(code == WL_SHM_ERROR_INVALID_STRIDE);
    ++errors;
}

static int reject_clip;

static pixman_bool_t install_clip(pixman_image_t* image, const pixman_region32_t* clip)
{
    return !(clip && reject_clip) && pixman_image_set_clip_region32(image, clip);
}

#define pixman_image_set_clip_region32 install_clip
#define wl_resource_post_error buffer_error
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
    pixman_image_unref(image);
    pixman_region32_fini(&damage);
}
