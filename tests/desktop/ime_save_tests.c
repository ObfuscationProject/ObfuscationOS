/* Delayed presentation, failed pool growth and a full home directory. */
#define _GNU_SOURCE
#include <assert.h>
#include <wayland-client.h>
static int hits, unmapped, commits;
#define wl_surface_attach(s, b, x, y) ((void)(s), unmapped += (b) == NULL)
#define wl_surface_commit(s) (++commits)
#define wl_callback_destroy(c) ((void)(c))
#define gui_shm_create refuse_pool
#define ime_panel_size panel_size
#define ime_panel_hit panel_hit
#define main ime_main
#define gui_durable_write save_file
#include "../../apps/gui/ime/main.c"
#undef main

static int result;

int refuse_pool(struct gui_shm* pool, struct wl_shm* shm, int width, int height, int count, uint32_t format)
{
    errno = ENOMEM;
    return -1;
}

void panel_size(const ime_panel* panel, const ime_engine* engine, int* width, int* height)
{
    *width = 128;
    *height = 90;
}

int panel_hit(const ime_panel* panel, const ime_engine* engine, int width, int x, int y)
{
    hits++;
    return IME_HIT_NONE;
}

static void candidates(void)
{
    static struct ime client;
    client.engine.length = client.engine.chinese = client.active = client.shown = 1;
    client.engine.count = 10;
    client.pool_width = 128;
    client.pool_height = 200;
    pointer_button(&client, NULL, 0, 0, 0x110, 1);
    assert(hits == 1);
    pointer_axis(&client, NULL, 0, WL_POINTER_AXIS_VERTICAL_SCROLL, 1);
    assert(client.engine.selected == IME_PAGE && client.redraw);
    pointer_button(&client, NULL, 0, 0, 0x110, 1);
    assert(hits == 1);
    client.redraw = 0;
    client.frame = (struct wl_callback*)&client;
    presented(&client, (struct wl_callback*)&client.engine, 0);
    pointer_button(&client, NULL, 0, 0, 0x110, 1);
    assert(hits == 1);
    presented(&client, client.frame, 0);
    pointer_button(&client, NULL, 0, 0, 0x110, 1);
    assert(hits == 2);
    draw(&client);
    assert(!client.shown && client.draw_retry && unmapped == 1 && commits == 1 && client.pool_height == 200);
    client.active = 0;
    draw(&client);
    assert(!client.draw_retry && commits == 1);
}

int save_file(const char* path, const void* data, size_t length)
{
    return result;
}

int main(void)
{
    setenv("OKGUI_TRACE", "0", 1);
    candidates();
    static struct ime ime;
    ime_learned entry;
    ime.learn.entries = &entry;
    strcpy(ime.learned_path, "private");
    int messages[2];
    assert(pipe(messages) == 0 && dup2(messages[1], 1) == 1);
    close(messages[1]);
    ime.learn.changed = 1;
    learned_save(&ime);
    result = ENOSPC;
    ime.learn.changed = 1;
    learned_save(&ime);
    close(1);
    char expected[128], actual[128] = {0};
    int size = snprintf(expected, sizeof(expected), "OK_IME saved entries=0 result=%d\n", ENOSPC);
    assert(read(messages[0], actual, sizeof(actual)) == size && !strcmp(expected, actual));
    close(messages[0]);
    return 0;
}
