/* A missing first frame needs a restart. A missing resize needs a retry. */
#define _GNU_SOURCE
#include "ok-shell-v1-client-protocol.h"
#include "wayland.h"

#include <assert.h>

static uint32_t acknowledged;
static uint64_t clock_ms;
static int limit = 800, attempts;

static int allocate_layer(struct gui_shm* pool, struct wl_shm* shm, int width, int height, int count, uint32_t format)
{
    (void)pool, (void)shm, (void)height, (void)count, (void)format;
    ++attempts;
    return width > limit ? -1 : 0;
}

/* End each loop after the redraw pass, without a Wayland connection. */
#define wl_display_prepare_read(display) (-1)
#define wl_display_dispatch_pending(display) (-1)
#include "../../lib/gui/gui.h"
#define gui_now_ms() clock_ms
#define gui_shm_create allocate_layer
#define ok_layer_surface_v1_ack_configure(role, serial) ((void)(role), acknowledged = (serial))
#include "../../lib/gui/shell.c"

int main(void)
{
    gui_shell shell = {0};
    gui_layer layer = {.shell = &shell, .buffers = 2};
    shell.layers = &layer;
    layer_configure(&layer, NULL, 1, 1024, 768);
    assert(acknowledged == 1 && shell.quit && shell.status && !layer.redraw);
    shell.quit = shell.status = 0;
    layer_configure(&layer, NULL, 2, 800, 600);
    assert(layer.width == 800 && layer.redraw);
    layer.frames = 1;
    layer_configure(&layer, NULL, 3, 1920, 1080);
    assert(acknowledged == 3 && !shell.quit && !layer.width && !layer.damage.count);
    assert(wait_ms(&shell) == 1000);
    gui_shell_set_timer(&shell, 50);
    assert(wait_ms(&shell) == 50);
    gui_shell_set_timer(&shell, 0);
    clock_ms = 999;
    assert(wait_ms(&shell) == 1 && attempts == 3);
    clock_ms = 1000;
    assert(wait_ms(&shell) == 0);
    assert(gui_shell_run(&shell) == 1);
    assert(attempts == 4 && wait_ms(&shell) == 1000 && !layer.width);
    limit = 1920;
    ++clock_ms;
    assert(gui_shell_run(&shell) == 1);
    assert(attempts == 4);
    clock_ms = 2000;
    assert(gui_shell_run(&shell) == 1);
    assert(attempts == 5 && layer.width == 1920 && layer.height == 1080 && layer.redraw);
    assert(acknowledged == 3 && wait_ms(&shell) < 0);
    limit = 800;
    layer_configure(&layer, NULL, 4, 1280, 720);
    layer_configure(&layer, NULL, 5, 800, 600);
    clock_ms += 1000;
    assert(gui_shell_run(&shell) == 1);
    assert(acknowledged == 5 && layer.width == 800 && layer.height == 600 && layer.redraw);
    assert(layer.damage.count == 1 && layer.damage.rects[0].width == 800 && layer.damage.rects[0].height == 600);
    assert(wait_ms(&shell) < 0);
}
