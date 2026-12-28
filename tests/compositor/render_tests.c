/* Exercise the actual renderer with memory surfaces, counting clipped pixels. */
#define _GNU_SOURCE
#include "compositor.h"

#include <errno.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int pixels, failures, present_error;
static pixman_image_t* reject;

static pixman_bool_t counted_clip(pixman_image_t* image, const pixman_region32_t* clip)
{
    if (clip && image == reject && failures)
    {
        --failures;
        return 0;
    }
    if (clip)
    {
        int count;
        const pixman_box32_t* boxes = pixman_region32_rectangles(clip, &count);
        for (int i = 0; i < count; ++i)
        {
            pixels += (boxes[i].x2 - boxes[i].x1) * (boxes[i].y2 - boxes[i].y1);
        }
    }
    return pixman_image_set_clip_region32(image, clip);
}

/* The fills of one repaint, and the one that never has memory (-1: none). */
static struct
{
    pixman_box32_t box;
    pixman_color_t colour;
} filled[1024];

static int fills, recording, short_fill = -1;

static pixman_bool_t counted_fill(
    pixman_op_t op,
    pixman_image_t* image,
    const pixman_color_t* colour,
    int count,
    const pixman_box32_t* box
)
{
    if (recording)
    {
        assert(count == 1 && fills < 1024);
        filled[fills].box = *box;
        filled[fills++].colour = *colour;
    }
    if (short_fill >= 0 && !memcmp(&filled[short_fill].box, box, sizeof(*box))
        && !memcmp(&filled[short_fill].colour, colour, sizeof(*colour)))
    {
        return 0;
    }
    return pixman_image_fill_boxes(op, image, colour, count, box);
}

void comp_damage_all(struct comp_server* server)
{
    pixman_region32_union_rect(&server->damage, &server->damage, 0, 0, server->width, server->height);
}

void comp_seat_client_presented(struct comp_server* server)
{
}

int comp_tracing;
static uint32_t clock_ms;
static int expired;

uint32_t comp_now_ms(void)
{
    return clock_ms;
}

void comp_seat_client_failed(struct comp_server* server, int error)
{
    assert(error == EBUSY);
    server->activation.busy = 0;
    ++expired;
}

static int reports, hashes, presents, acknowledgements;

void comp_log(const char* format, ...)
{
    ++reports;
}

int backend_present(struct comp_server* server)
{
    if (present_error)
    {
        errno = present_error;
        return -1;
    }
    ++presents;
    return 0;
}

void comp_control_presented(struct comp_server* server, uint32_t serial)
{
    ++acknowledgements;
}

#define wl_event_source_timer_update(source, delay) ((void)0)
#define frame_digest_rect(...) (++hashes, frame_digest_rect(__VA_ARGS__))
#define pixman_image_set_clip_region32 counted_clip
#define pixman_image_fill_boxes counted_fill
#include "../../apps/compositor/render.c"

int comp_surface_visible(struct comp_surface* surface)
{
    return surface->mapped;
}

int comp_window_shadow(struct comp_surface* surface)
{
    return surface->role == COMP_ROLE_TOPLEVEL;
}

void comp_window_box(struct comp_surface* surface, int box[4])
{
    box[0] = surface->x - COMP_BORDER;
    box[1] = surface->y - COMP_TITLE_HEIGHT;
    box[2] = surface->width + 2 * COMP_BORDER;
    box[3] = surface->height + COMP_TITLE_HEIGHT + COMP_BORDER;
}

int comp_frame_close_x(int width)
{
    return width - 30;
}

int comp_frame_minimize_x(int width)
{
    return width - 60;
}

int comp_frame_button_y(void)
{
    return 6;
}

static int titles, title_fails;

int comp_title_draw(
    struct comp_server* server,
    pixman_image_t* target,
    struct comp_xdg_surface* xdg,
    int x,
    int y,
    int width,
    uint32_t rgb
)
{
    ++titles;
    return !title_fails;
}

static pixman_image_t* picture(int width, int height, pixman_format_code_t format, uint32_t colour)
{
    pixman_image_t* image = pixman_image_create_bits(format, width, height, NULL, 0);
    assert(image);
    for (int i = 0; i < width * height; ++i)
    {
        pixman_image_get_data(image)[i] = colour;
    }
    return image;
}

static void damage(struct comp_server* server, int x, int y, unsigned width, unsigned height)
{
    pixman_region32_clear(&server->damage);
    pixman_region32_union_rect(&server->damage, &server->damage, x, y, width, height);
    pixels = 0;
}

static void repaint(struct comp_server* server)
{
    server->retry_waiting = 0;
    comp_repaint(server);
}

/* A window with a frame and a shadow. Without memory for any one part of them
 * nothing is shown, and the damage waits for the next try. */
static void test_frame(void)
{
    enum
    {
        WIDTH = 160,
        HEIGHT = 100
    };

    struct comp_session session = {.kind = COMP_SESSION_USER};
    struct comp_server server = {.shown = &session, .width = WIDTH, .height = HEIGHT, .background = 0x203040};
    server.scene = picture(WIDTH, HEIGHT, PIXMAN_x8r8g8b8, 0);
    server.frame = picture(WIDTH, HEIGHT, PIXMAN_x8r8g8b8, 0);
    server.seat.cursor_hidden = 1;
    pixman_region32_init(&server.damage);
    wl_list_init(&server.surfaces);
    wl_list_init(&server.presenting);
    wl_list_init(&session.stack);
    wl_list_init(&session.input_popups);
    for (int i = 0; i < COMP_LAYERS; ++i)
    {
        wl_list_init(&session.layers[i]);
    }
    struct comp_xdg_surface xdg = {.ssd = 1};
    struct comp_surface window = {
        .role = COMP_ROLE_TOPLEVEL,
        .xdg = &xdg,
        .mapped = 1,
        .x = 20,
        .y = 40,
        .width = 110,
        .height = 40,
        .image = picture(110, 40, PIXMAN_x8r8g8b8, 0xffffffff)
    };
    wl_list_init(&window.children);
    wl_list_insert(&session.stack, &window.stack_link);
    server.seat.keyboard_focus = &window;
    static uint32_t good[WIDTH * HEIGHT];
    recording = 1;
    damage(&server, 0, 0, WIDTH, HEIGHT);
    repaint(&server);
    recording = 0;
    assert(server.present_pending && titles == 1);
    memcpy(good, pixman_image_get_data(server.frame), sizeof(good));
    const int count = fills, presented = presents;
    assert(count > 20);
    for (int i = 0; i <= count; ++i)
    {
        server.present_pending = 0;
        memset(pixman_image_get_data(server.scene), 0, sizeof(good));
        damage(&server, 0, 0, WIDTH, HEIGHT);
        short_fill = i < count ? i : -1;
        title_fails = i == count;
        repaint(&server);
        assert(!server.present_pending && server.retry_waiting && pixman_region32_not_empty(&server.damage));
        short_fill = -1;
        title_fails = 0;
        repaint(&server);
        assert(server.present_pending && !memcmp(good, pixman_image_get_data(server.frame), sizeof(good)));
        assert(presents == presented + i + 1);
    }
    pixman_region32_fini(&server.damage);
    pixman_image_unref(server.scene);
    pixman_image_unref(server.frame);
    pixman_image_unref(window.image);
}

int main(void)
{
    struct comp_session session = {0};
    struct comp_server server = {.shown = &session, .width = 10, .height = 8};
    server.scene = picture(10, 8, PIXMAN_x8r8g8b8, 0);
    server.frame = picture(10, 8, PIXMAN_x8r8g8b8, 0);
    uint32_t* scene = pixman_image_get_data(server.scene);
    uint32_t* frame = pixman_image_get_data(server.frame);
    pixman_region32_init(&server.damage);
    wl_list_init(&session.stack);
    wl_list_init(&session.input_popups);
    for (int i = 0; i < COMP_LAYERS; ++i)
    {
        wl_list_init(&session.layers[i]);
    }
    struct comp_surface base =
        {.width = 10, .height = 8, .mapped = 1, .image = picture(10, 8, PIXMAN_x8r8g8b8, 0xff0000ff)};
    struct comp_surface top =
        {.width = 6, .height = 8, .mapped = 1, .image = picture(6, 8, PIXMAN_x8r8g8b8, 0xffff0000)};
    struct comp_surface child =
        {.width = 2, .height = 2, .mapped = 1, .image = picture(2, 2, PIXMAN_x8r8g8b8, 0xff00ff00)};
    wl_list_init(&base.children);
    wl_list_init(&top.children);
    wl_list_init(&child.children);
    wl_list_insert(&session.stack, &base.stack_link);
    wl_list_insert(&base.stack_link, &top.stack_link);
    struct comp_subsurface sub = {.surface = &child, .parent = &top};
    wl_list_insert(&top.children, &sub.link);
    damage(&server, 0, 0, 10, 8);
    draw_scene(&server);
    assert(pixels == 80);
    for (int i = 0; i < 80; ++i)
    {
        assert(scene[i] == (i % 10 < 6 ? 0xffff0000 : 0xff0000ff));
    }
    sub.above = 1;
    damage(&server, 0, 0, 2, 2);
    draw_scene(&server);
    assert(pixels == 4 && scene[0] == 0xff00ff00 && scene[2] == 0xffff0000);
    child.mapped = 0;
    top.x = 4;
    damage(&server, 0, 0, 10, 8);
    draw_scene(&server);
    assert(pixels == 80 && scene[0] == 0xff0000ff && scene[9] == 0xffff0000);
    pixman_image_unref(top.image);
    top.image = picture(6, 8, PIXMAN_a8r8g8b8, 0x80800000);
    damage(&server, 0, 0, 10, 8);
    draw_scene(&server);
    assert(pixels == 128 && (scene[9] & 0xffffff) == 0x80007f);
    server.default_cursor = picture(2, 2, PIXMAN_a8r8g8b8, 0x80008000);
    server.seat.pointer_x = server.seat.pointer_y = wl_fixed_from_int(1);
    draw_scanout(&server);
    uint32_t blended = frame[0];
    assert(blended != scene[0]);
    damage(&server, 9, 7, 1, 1);
    draw_scanout(&server);
    assert(pixels == 1 && frame[0] == blended);
    damage(&server, 0, 0, 1, 1);
    draw_scanout(&server);
    assert(pixels == 4 && frame[0] == blended && frame[1] == blended);
    server.seat.pointer_x = wl_fixed_from_int(2);
    damage(&server, 0, 0, 0, 0);
    draw_scanout(&server);
    assert(pixels == 6 && frame[0] == scene[0] && frame[2] == blended);
    server.seat.cursor_hidden = 1;
    pixels = 0;
    draw_scanout(&server);
    assert(pixels == 4 && !memcmp(frame, scene, 80 * 4));
    struct comp_surface pointer = {.image = picture(2, 2, PIXMAN_a8r8g8b8, 0)};
    pixman_image_get_data(pointer.image)[3] = 0xffffffff;
    server.seat.cursor_surface = &pointer;
    server.seat.cursor_hidden = 0;
    server.seat.cursor_hotspot_x = 3;
    server.seat.cursor_hotspot_y = 2;
    draw_scanout(&server);
    assert(frame[0] == 0xffffffff && server.cursor_rect[2] == 1 && server.cursor_rect[3] == 1);
    const int limits[] = {INT32_MIN, INT32_MAX, 3 - INT32_MAX};
    for (int i = 0; i < 3; ++i)
    {
        server.seat.cursor_hotspot_x = limits[i];
        server.seat.cursor_hotspot_y = limits[i];
        draw_scanout(&server);
        assert(!server.cursor_drawn && !memcmp(frame, scene, 80 * 4));
    }
    server.seat.cursor_surface = NULL;
    server.seat.cursor_hidden = 1;
    pixman_image_unref(pointer.image);
    wl_list_init(&server.surfaces);
    wl_list_init(&server.presenting);
    wl_list_init(&base.frames);
    wl_list_insert(&server.surfaces, &base.link);
    server.scene_pixels = scene;
    comp_tracing = 1;
    for (int secret = 1; secret >= 0; --secret)
    {
        session.kind = secret ? COMP_SESSION_GREETER : COMP_SESSION_USER;
        base.content_changed = 1;
        damage(&server, 0, 0, 10, 8);
        comp_repaint(&server);
        session.kind = secret ? COMP_SESSION_USER : COMP_SESSION_GREETER;
        comp_frame_presented(&server, 1, 0);
        assert(hashes == (secret ? 0 : 3) && reports == (secret ? 0 : 2));
    }
    assert(presents == 2 && acknowledgements == 2);
    comp_tracing = 0;
    top.x = 2;
    pixman_image_unref(top.image);
    top.image = picture(6, 8, PIXMAN_x8r8g8b8, 0xffff0000);
    damage(&server, 0, 0, 10, 8);
    scene[0] = scene[9] = 0;
    reject = server.scene;
    failures = 1;
    comp_repaint(&server);
    assert(!failures && presents == 3 && frame[0] == 0xff0000ff && frame[2] == 0xffff0000 && frame[9] == 0xff0000ff);
    comp_frame_presented(&server, 2, 0);
    struct wl_list callback;
    wl_list_insert(&base.frames, &callback);
    damage(&server, 0, 0, 10, 8);
    failures = 2;
    comp_repaint(&server);
    assert(!failures && server.retry_waiting && !server.present_pending && pixman_region32_not_empty(&server.damage));
    assert(presents == 3 && acknowledgements == 3 && server.frame_serial == 3 && !wl_list_empty(&base.frames));
    server.retry_waiting = 0;
    reject = server.frame;
    failures = 1;
    comp_repaint(&server);
    assert(server.retry_waiting && presents == 3 && pixman_region32_not_empty(&server.damage));
    assert(!wl_list_empty(&base.frames) && acknowledgements == 3);
    server.retry_waiting = 0;
    for (int i = 0; i < 9; ++i)
    {
        present_error = i & 1 ? EAGAIN : EBUSY;
        repaint(&server);
        assert(!server.quit && server.retry_waiting && !server.present_pending);
        assert(!wl_list_empty(&base.frames) && pixman_region32_not_empty(&server.damage));
        assert(server.frame_serial == 3 && server.retry_ms <= 1000);
    }
    present_error = EAGAIN;
    repaint(&server);
    clock_ms = UINT32_MAX - 500;
    repaint(&server);
    present_error = EBUSY;
    repaint(&server);
    clock_ms += 999;
    repaint(&server);
    assert(!expired && server.retry_waiting);
    ++clock_ms;
    repaint(&server);
    assert(expired == 1 && !server.quit && !wl_list_empty(&base.frames));
    present_error = server.retry_waiting = 0;
    wl_list_remove(&callback);
    comp_repaint(&server);
    assert(presents == 4 && !pixman_region32_not_empty(&server.damage));
    pixman_region32_fini(&server.damage);
    pixman_image_unref(server.default_cursor);
    pixman_image_unref(server.scene);
    pixman_image_unref(server.frame);
    pixman_image_unref(base.image);
    pixman_image_unref(top.image);
    pixman_image_unref(child.image);
    test_frame();
    puts("renderer: opaque, alpha, subsurfaces, movement, cursor and frames without memory passed");
    return 0;
}
