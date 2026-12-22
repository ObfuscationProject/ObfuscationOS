/*
 * The damage-tracking pixman renderer and the software cursor plane.
 *
 * A repaint composes the scene only inside the damage: background, then every
 * toplevel (its server-side frame, its subsurfaces below it, itself, those
 * above it) and popup from the bottom of the stack. The damaged part of the
 * scene and the cursor's old and new rectangles are then copied to the
 * scanout and the cursor drawn on top, so the scene and its digests never
 * contain the cursor. Frame callbacks of a repaint are done at the vblank of
 * its present (comp_frame_presented).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <string.h>

#include "compositor.h"

/* Rendering */

static void fill(pixman_image_t *target, uint32_t rgb, int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0)
        return;
    pixman_color_t colour = {
        .red = (uint16_t)(((rgb >> 16) & 0xff) * 0x101),
        .green = (uint16_t)(((rgb >> 8) & 0xff) * 0x101),
        .blue = (uint16_t)((rgb & 0xff) * 0x101),
        .alpha = 0xffff,
    };
    pixman_image_t *solid = pixman_image_create_solid_fill(&colour);
    pixman_image_composite32(PIXMAN_OP_SRC, solid, NULL, target, 0, 0, 0, 0, x, y, width, height);
    pixman_image_unref(solid);
}

static void draw_tree(pixman_image_t *target, struct comp_surface *surface)
{
    struct comp_subsurface *sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        if (!sub->above && sub->surface->mapped)
            draw_tree(target, sub->surface);
    }
    if (surface->image) {
        pixman_op_t op = pixman_image_get_format(surface->image) == PIXMAN_x8r8g8b8 ? PIXMAN_OP_SRC : PIXMAN_OP_OVER;
        pixman_image_composite32(op, surface->image, NULL, target, 0, 0, 0, 0, surface->x, surface->y, surface->width,
                                 surface->height);
    }
    wl_list_for_each(sub, &surface->children, link)
    {
        if (sub->above && sub->surface->mapped)
            draw_tree(target, sub->surface);
    }
}

/* A server-side frame: border, title bar (focus colour) and a close box. */
static void draw_frame(struct comp_server *server, pixman_image_t *target, struct comp_surface *surface)
{
    int box[4];
    comp_window_box(surface, box);
    fill(target, COMP_BORDER_COLOUR, box[0], box[1], box[2], box[3]);
    uint32_t title = server->seat.keyboard_focus == surface ? COMP_TITLE_FOCUSED : COMP_TITLE_UNFOCUSED;
    fill(target, title, surface->x, surface->y - COMP_TITLE_HEIGHT, surface->width, COMP_TITLE_HEIGHT);
    if (surface->width > 24)
        fill(target, 0x00c04040u, surface->x + surface->width - 18, surface->y - COMP_TITLE_HEIGHT + 6, 12, 12);
}

static void clip_box(struct comp_server *server, int box[4])
{
    int x0 = box[0] < 0 ? 0 : box[0], y0 = box[1] < 0 ? 0 : box[1];
    int x1 = box[0] + box[2], y1 = box[1] + box[3];
    if (x1 > (int)server->width)
        x1 = (int)server->width;
    if (y1 > (int)server->height)
        y1 = (int)server->height;
    box[0] = x0;
    box[1] = y0;
    box[2] = x1 > x0 ? x1 - x0 : 0;
    box[3] = y1 > y0 ? y1 - y0 : 0;
}

static void cursor_image(struct comp_server *server, pixman_image_t **image, int *hx, int *hy)
{
    struct comp_seat *seat = &server->seat;
    if (seat->cursor_surface && seat->cursor_surface->image) {
        *image = seat->cursor_surface->image;
        *hx = seat->cursor_hotspot_x;
        *hy = seat->cursor_hotspot_y;
    } else {
        *image = server->default_cursor;
        *hx = 1;
        *hy = 1;
    }
}

/* Content digests of surfaces whose content changed, from the scene. */
static void report_contents(struct comp_server *server)
{
    struct comp_surface *surface;
    wl_list_for_each(surface, &server->surfaces, link)
    {
        if (!surface->content_changed)
            continue;
        surface->content_changed = 0;
        if (!surface->mapped || surface->role == COMP_ROLE_CURSOR || !surface->image)
            continue;
        int box[4] = {surface->x, surface->y, surface->width, surface->height};
        clip_box(server, box);
        if (!box[2] || !box[3])
            continue;
        comp_log("OK_COMPOSITOR content surface=%u frame=%u rect=%d,%d,%dx%d digest=0x%08x\n", surface->id,
                 server->frame_serial, box[0], box[1], box[2], box[3],
                 frame_digest_rect(server->scene_pixels, server->width, (uint32_t)box[0], (uint32_t)box[1],
                                   (uint32_t)box[2], (uint32_t)box[3]));
    }
}

static uint32_t pending_damage_box[4], pending_damage_rects, pending_damage_digest, pending_frame_digest;
static int32_t pending_pointer[2];

void comp_repaint(struct comp_server *server)
{
    struct comp_surface *surface;
    int callbacks = 0;
    wl_list_for_each(surface, &server->surfaces, link)
    {
        if (!wl_list_empty(&surface->frames))
            callbacks = 1;
    }
    server->repaint_needed = 0;
    pixman_region32_intersect_rect(&server->damage, &server->damage, 0, 0, server->width, server->height);
    int scene_damaged = pixman_region32_not_empty(&server->damage);
    if (!scene_damaged && !server->cursor_changed && !callbacks)
        return;
    /* 1. The scene, inside the damage only. */
    if (scene_damaged) {
        pixman_image_set_clip_region32(server->scene, &server->damage);
        fill(server->scene, server->background, 0, 0, (int)server->width, (int)server->height);
        wl_list_for_each(surface, &server->stack, stack_link)
        {
            if (surface->role == COMP_ROLE_TOPLEVEL && surface->xdg && surface->xdg->ssd)
                draw_frame(server, server->scene, surface);
            draw_tree(server->scene, surface);
        }
        pixman_image_set_clip_region32(server->scene, NULL);
    }
    pixman_box32_t *extents = pixman_region32_extents(&server->damage);
    int count = 0;
    pixman_region32_rectangles(&server->damage, &count);
    pending_damage_rects = (uint32_t)count;
    pending_damage_box[0] = scene_damaged ? (uint32_t)extents->x1 : 0;
    pending_damage_box[1] = scene_damaged ? (uint32_t)extents->y1 : 0;
    pending_damage_box[2] = scene_damaged ? (uint32_t)(extents->x2 - extents->x1) : 0;
    pending_damage_box[3] = scene_damaged ? (uint32_t)(extents->y2 - extents->y1) : 0;
    pending_damage_digest =
        scene_damaged ? frame_digest_rect(server->scene_pixels, server->width, pending_damage_box[0],
                                          pending_damage_box[1], pending_damage_box[2], pending_damage_box[3])
                      : 0;
    pending_frame_digest = frame_digest_rect(server->scene_pixels, server->width, 0, 0, server->width, server->height);
    ++server->frame_serial;
    report_contents(server);
    /* 2. The scanout: damaged scene, the cursor's old and new rectangles, the cursor. */
    pixman_region32_t copy;
    pixman_region32_init(&copy);
    pixman_region32_copy(&copy, &server->damage);
    if (server->cursor_drawn)
        pixman_region32_union_rect(&copy, &copy, server->cursor_rect[0], server->cursor_rect[1],
                                   (unsigned)server->cursor_rect[2], (unsigned)server->cursor_rect[3]);
    pixman_image_t *cursor = NULL;
    int hx = 0, hy = 0;
    cursor_image(server, &cursor, &hx, &hy);
    int px = wl_fixed_to_int(server->seat.pointer_x), py = wl_fixed_to_int(server->seat.pointer_y);
    pending_pointer[0] = px;
    pending_pointer[1] = py;
    int show = cursor && !server->seat.cursor_hidden;
    int32_t rect[4] = {px - hx, py - hy, cursor ? pixman_image_get_width(cursor) : 0,
                       cursor ? pixman_image_get_height(cursor) : 0};
    if (show)
        pixman_region32_union_rect(&copy, &copy, rect[0], rect[1], (unsigned)rect[2], (unsigned)rect[3]);
    pixman_region32_intersect_rect(&copy, &copy, 0, 0, server->width, server->height);
    pixman_image_set_clip_region32(server->frame, &copy);
    pixman_image_composite32(PIXMAN_OP_SRC, server->scene, NULL, server->frame, 0, 0, 0, 0, 0, 0, (int)server->width,
                             (int)server->height);
    if (show)
        pixman_image_composite32(PIXMAN_OP_OVER, cursor, NULL, server->frame, 0, 0, 0, 0, rect[0], rect[1], rect[2],
                                 rect[3]);
    pixman_image_set_clip_region32(server->frame, NULL);
    pixman_region32_fini(&copy);
    server->cursor_drawn = show;
    memcpy(server->cursor_rect, rect, sizeof(rect));
    server->cursor_changed = 0;
    pixman_region32_clear(&server->damage);
    /* 3. Present; frame callbacks complete at its vblank. */
    wl_list_for_each(surface, &server->surfaces, link)
    {
        wl_list_insert_list(server->presenting.prev, &surface->frames);
        wl_list_init(&surface->frames);
    }
    server->present_pending = 1;
    if (backend_present(server) != 0) {
        comp_log("OK_COMPOSITOR fail=present errno=%d\n", errno);
        server->quit = 1;
    }
}

void comp_frame_presented(struct comp_server *server, uint64_t sequence, uint32_t time_ms)
{
    ++server->presents;
    if (server->frame_serial <= 400 || server->frame_serial % 600 == 0)
        comp_log("OK_COMPOSITOR frame=%u sequence=%llu damage=%u,%u,%ux%u rects=%u damage_digest=0x%08x "
                 "frame_digest=0x%08x pointer=%d,%d\n",
                 server->frame_serial, (unsigned long long)sequence, pending_damage_box[0], pending_damage_box[1],
                 pending_damage_box[2], pending_damage_box[3], pending_damage_rects, pending_damage_digest,
                 pending_frame_digest, pending_pointer[0], pending_pointer[1]);
    struct wl_resource *callback, *next;
    wl_resource_for_each_safe(callback, next, &server->presenting)
    {
        wl_callback_send_done(callback, time_ms);
        wl_resource_destroy(callback);
    }
    server->present_pending = 0;
}

/* The cursor plane */

/* The built-in arrow: 12x18, a black outline around a white body, the hot
 * spot at (1,1). */
int comp_cursor_init(struct comp_server *server)
{
    static const char *shape[] = {
        "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ", "X....X      ",
        "X.....X     ", "X......X    ", "X.......X   ", "X........X  ", "X.........X ", "X......XXXXX",
        "X...X..X    ", "X..XX..X    ", "X.X  X..X   ", "XX   X..X   ", "X     X..X  ", "      XXXX  ",
    };
    pixman_image_t *image = pixman_image_create_bits(PIXMAN_a8r8g8b8, 12, 18, NULL, 0);
    if (!image)
        return -1;
    uint32_t *pixels = pixman_image_get_data(image);
    int stride = pixman_image_get_stride(image) / 4;
    for (int y = 0; y < 18; ++y)
        for (int x = 0; x < 12; ++x)
            pixels[y * stride + x] = shape[y][x] == 'X' ? 0xff000000u : shape[y][x] == '.' ? 0xffffffffu : 0;
    server->default_cursor = image;
    return 0;
}

void comp_cursor_changed(struct comp_server *server)
{
    pixman_image_t *image = NULL;
    int hx = 0, hy = 0;
    cursor_image(server, &image, &hx, &hy);
    int width = image ? pixman_image_get_width(image) : 0, height = image ? pixman_image_get_height(image) : 0;
    uint32_t digest = image ? frame_digest_rect(pixman_image_get_data(image), (uint32_t)pixman_image_get_stride(image) / 4,
                                                0, 0, (uint32_t)width, (uint32_t)height)
                            : 0;
    struct comp_seat *seat = &server->seat;
    int client = seat->cursor_surface && seat->cursor_surface->image;
    comp_log("OK_COMPOSITOR cursor=%s surface=%u size=%dx%d hotspot=%d,%d digest=0x%08x\n",
             seat->cursor_hidden ? "hidden" : client ? "surface" : "default",
             client ? seat->cursor_surface->id : 0, width, height, hx, hy, digest);
    server->cursor_changed = 1;
    comp_schedule_repaint(server);
}
