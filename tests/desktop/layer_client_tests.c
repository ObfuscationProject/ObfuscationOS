/* The desktop must outlive a trial that needs too much shared memory. */
#define _GNU_SOURCE
#include "ok-shell-v1-client-protocol.h"
#include "wayland.h"

#include <assert.h>

static uint32_t acknowledged;

static int allocate_layer(struct gui_shm* pool, struct wl_shm* shm, int width, int height, int count, uint32_t format)
{
    (void)pool, (void)shm, (void)height, (void)count, (void)format;
    return width > 800 ? -1 : 0;
}

#define gui_shm_create allocate_layer
#define ok_layer_surface_v1_ack_configure(role, serial) ((void)(role), acknowledged = (serial))
#include "../../lib/gui/shell.c"

int main(void)
{
    gui_shell shell = {0};
    gui_layer layer = {.shell = &shell, .buffers = 2};
    layer_configure(&layer, NULL, 1, 800, 600);
    assert(layer.width == 800 && layer.redraw);
    layer_configure(&layer, NULL, 2, 1920, 1080);
    assert(acknowledged == 2 && !shell.quit && !layer.width && !layer.damage.count);
    layer_configure(&layer, NULL, 3, 800, 600);
    assert(acknowledged == 3 && layer.width == 800 && layer.height == 600 && layer.redraw);
    assert(layer.damage.count == 1 && layer.damage.rects[0].width == 800 && layer.damage.rects[0].height == 600);
}
