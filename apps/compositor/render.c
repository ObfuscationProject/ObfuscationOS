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
#include "compositor.h"

#include <errno.h>
#include <time.h>

#include <string.h>

/* Rendering */

/* Everything here that needs memory returns 0 without it, and the caller goes
 * on: comp_repaint keeps the damage then and draws all of it again later. The
 * target has a clip inside the output, which the fills need. */
static int fill(pixman_image_t* target, uint32_t rgb, int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0)
    {
        return 1;
    }
    pixman_color_t colour = {
        .red = (uint16_t)(((rgb >> 16) & 0xff) * 0x101),
        .green = (uint16_t)(((rgb >> 8) & 0xff) * 0x101),
        .blue = (uint16_t)((rgb & 0xff) * 0x101),
        .alpha = 0xffff,
    };
    pixman_box32_t box = {x, y, x + width, y + height};
    return pixman_image_fill_boxes(PIXMAN_OP_SRC, target, &colour, 1, &box);
}

/* Walk in reverse paint order. Only XRGB promises to hide every pixel. */
static void cover_tree(struct comp_surface* surface, pixman_region32_t* remaining, int* valid)
{
    struct comp_subsurface* sub;
    wl_list_for_each_reverse(sub, &surface->children, link)
    {
        if (sub->above && sub->surface->mapped)
        {
            cover_tree(sub->surface, remaining, valid);
        }
    }
    if (surface->image)
    {
        pixman_region32_t* pixels = &surface->visible_pixels;
        pixman_region32_init(pixels);
        if (*valid && pixman_region32_not_empty(remaining))
        {
            *valid = pixman_region32_intersect_rect(
                pixels,
                remaining,
                surface->x,
                surface->y,
                (unsigned)surface->width,
                (unsigned)surface->height
            );
            if (*valid && pixman_image_get_format(surface->image) == PIXMAN_x8r8g8b8)
            {
                *valid = pixman_region32_subtract(remaining, remaining, pixels);
            }
        }
    }
    wl_list_for_each_reverse(sub, &surface->children, link)
    {
        if (!sub->above && sub->surface->mapped)
        {
            cover_tree(sub->surface, remaining, valid);
        }
    }
}

/* The fallback has one clip for the whole pass and no scratch regions. */
static int set_clip(pixman_image_t* target, pixman_region32_t* visible, int regions, int* valid)
{
    if (!regions)
    {
        return 1;
    }
    if (!*valid || !pixman_region32_not_empty(visible))
    {
        return 0;
    }
    *valid = pixman_image_set_clip_region32(target, visible);
    return *valid;
}

static void draw_tree(pixman_image_t* target, struct comp_surface* surface, int regions, int* valid)
{
    struct comp_subsurface* sub;
    wl_list_for_each(sub, &surface->children, link)
    {
        if (!sub->above && sub->surface->mapped)
        {
            draw_tree(target, sub->surface, regions, valid);
        }
    }
    if (surface->image)
    {
        if (set_clip(target, &surface->visible_pixels, regions, valid))
        {
            pixman_op_t op =
                pixman_image_get_format(surface->image) == PIXMAN_x8r8g8b8 ? PIXMAN_OP_SRC : PIXMAN_OP_OVER;
            pixman_image_composite32(
                op,
                surface->image,
                NULL,
                target,
                0,
                0,
                0,
                0,
                surface->x,
                surface->y,
                surface->width,
                surface->height
            );
        }
        if (regions)
        {
            pixman_region32_fini(&surface->visible_pixels);
        }
    }
    wl_list_for_each(sub, &surface->children, link)
    {
        if (sub->above && sub->surface->mapped)
        {
            draw_tree(target, sub->surface, regions, valid);
        }
    }
}

/* Coverage of a rounded corner's pixels, 0-255: the top-left quarter of a
 * disc of that radius, 8x8 samples per pixel. */
#define RADIUS_MAX OK_THEME_RADIUS_WINDOW

static int corner_pixel(pixman_image_t* target, uint32_t rgb, int x, int y, int coverage)
{
    if (coverage <= 0)
    {
        return 1;
    }
    uint32_t alpha = (uint32_t)coverage * 0x101u;
    pixman_color_t colour = {
        .red = (uint16_t)(((rgb >> 16) & 0xff) * 0x101 * alpha / 0xffff),
        .green = (uint16_t)(((rgb >> 8) & 0xff) * 0x101 * alpha / 0xffff),
        .blue = (uint16_t)((rgb & 0xff) * 0x101 * alpha / 0xffff),
        .alpha = (uint16_t)alpha,
    };
    pixman_box32_t box = {x, y, x + 1, y + 1};
    return pixman_image_fill_boxes(PIXMAN_OP_OVER, target, &colour, 1, &box);
}

/* A rectangle with rounded top corners and, with `bottom`, bottom corners.
 * Corner pixels blend by coverage: the shapes stay flat, only their edge is
 * smooth. */
static int fill_round(pixman_image_t* target, uint32_t rgb, int x, int y, int width, int height, int radius, int bottom)
{
    static uint8_t coverage[RADIUS_MAX + 1][RADIUS_MAX][RADIUS_MAX];
    static uint8_t known[RADIUS_MAX + 1];
    if (radius > RADIUS_MAX)
    {
        radius = RADIUS_MAX;
    }
    if (width < 2 * radius || height < 2 * radius)
    {
        return fill(target, rgb, x, y, width, height);
    }
    if (!known[radius])
    {
        known[radius] = 1;
        for (int row = 0; row < radius; ++row)
        {
            for (int column = 0; column < radius; ++column)
            {
                int inside = 0;
                for (int sample = 0; sample < 64; ++sample)
                {
                    int dx = 16 * (radius - column) - 1 - 2 * (sample % 8),
                        dy = 16 * (radius - row) - 1 - 2 * (sample / 8);
                    inside += dx * dx + dy * dy <= 256 * radius * radius;
                }
                coverage[radius][row][column] = (uint8_t)(inside * 255 / 64);
            }
        }
    }
    int valid = fill(target, rgb, x + radius, y, width - 2 * radius, radius);
    valid &= fill(target, rgb, x, y + radius, width, height - radius - (bottom ? radius : 0));
    if (bottom)
    {
        valid &= fill(target, rgb, x + radius, y + height - radius, width - 2 * radius, radius);
    }
    for (int row = 0; row < radius; ++row)
    {
        for (int column = 0; column < radius; ++column)
        {
            int value = coverage[radius][row][column];
            valid &= corner_pixel(target, rgb, x + column, y + row, value);
            valid &= corner_pixel(target, rgb, x + width - 1 - column, y + row, value);
            if (bottom)
            {
                valid &= corner_pixel(target, rgb, x + column, y + height - 1 - row, value);
                valid &= corner_pixel(target, rgb, x + width - 1 - column, y + height - 1 - row, value);
            }
        }
    }
    return valid;
}

/* The hard shadow: the window's outline, offset, under it. */
static int draw_shadow(pixman_image_t* target, struct comp_surface* surface)
{
    int box[4];
    comp_window_box(surface, box);
    return fill_round(
        target,
        OK_THEME_SHADOW,
        box[0] + COMP_SHADOW,
        box[1] + COMP_SHADOW,
        box[2],
        box[3],
        surface->xdg->ssd ? OK_THEME_RADIUS_WINDOW : 0,
        0
    );
}

/* A server-side frame (theme.h, as okgui's client-side chrome): the ink
 * border, the aged title bar with the cinnabar focus line, a paper minimize
 * box, a cinnabar close box and the title in what is left of the bar. */
static int draw_frame(struct comp_server* server, pixman_image_t* target, struct comp_surface* surface)
{
    int box[4];
    comp_window_box(surface, box);
    const int focused = server->seat.keyboard_focus == surface, square = surface->xdg->maximized;
    const int radius = square ? 0 : OK_THEME_RADIUS_WINDOW, inner = square ? 0 : radius - COMP_BORDER;
    const int x = box[0], y = box[1], width = box[2], height = box[3], size = OK_THEME_CLOSE_SIZE;
    int valid = fill_round(target, OK_THEME_INK, x, y, width, height, radius, 0);
    if (focused)
    {
        /* The focus line follows the outline's top edge; the sides stay ink. */
        const int below = square ? OK_THEME_FOCUS_LINE : radius;
        valid &= fill_round(target, OK_THEME_CINNABAR, x, y, width, COMP_TITLE_HEIGHT, radius, 0);
        valid &= fill(target, OK_THEME_INK, x, y + below, COMP_BORDER, COMP_TITLE_HEIGHT - below);
        valid &= fill(target, OK_THEME_INK, x + width - COMP_BORDER, y + below, COMP_BORDER, COMP_TITLE_HEIGHT - below);
    }
    const int line = focused ? OK_THEME_FOCUS_LINE : COMP_BORDER;
    const uint32_t bar = focused ? OK_THEME_AGED : OK_THEME_TITLE_INACTIVE;
    valid &=
        fill_round(target, bar, x + COMP_BORDER, y + line, width - 2 * COMP_BORDER, COMP_TITLE_HEIGHT - line, inner, 0);
    valid &= fill(target, OK_THEME_AGED_LINE, x + COMP_BORDER, y + COMP_TITLE_HEIGHT - 1, width - 2 * COMP_BORDER, 1);
    const int top = y + comp_frame_button_y(), close = x + comp_frame_close_x(width),
              minimize = x + comp_frame_minimize_x(width);
    if (minimize < x + COMP_BORDER + 8)
    {
        return valid; /* no room for the boxes */
    }
    valid &= comp_title_draw(
        server,
        target,
        surface->xdg,
        x + COMP_BORDER + 12,
        y,
        minimize - 12 - (x + COMP_BORDER + 12),
        focused ? OK_THEME_TEXT : OK_THEME_TITLE_INACTIVE_TEXT
    );
    valid &= fill_round(target, OK_THEME_INK, minimize, top, size, size, 4, 1);
    valid &= fill_round(target, OK_THEME_PAPER_HI, minimize + 1, top + 1, size - 2, size - 2, 3, 1);
    valid &= fill(target, OK_THEME_INK, minimize + 7, top + size - 9, size - 14, 2);
    valid &= fill_round(target, OK_THEME_CINNABAR, close, top, size, size, 4, 1);
    for (int step = 8; step < size - 9; ++step)
    {
        valid &= fill(target, OK_THEME_PAPER_HI, close + step, top + step, 2, 2);
        valid &= fill(target, OK_THEME_PAPER_HI, close + size - 2 - step, top + step, 2, 2);
    }
    return valid;
}

static int decorated(struct comp_surface* surface)
{
    return comp_window_shadow(surface) || (surface->role == COMP_ROLE_TOPLEVEL && surface->xdg->ssd);
}

static void draw_layers(struct comp_server* server, struct wl_list** layers, size_t count, int regions, int* valid)
{
    struct comp_surface* surface;
    for (size_t i = 0; i < count; ++i)
    {
        wl_list_for_each(surface, layers[i], stack_link)
        {
            if (!comp_surface_visible(surface))
            {
                continue;
            }
            if (decorated(surface))
            {
                if (set_clip(server->scene, &surface->visible_frame, regions, valid))
                {
                    if (comp_window_shadow(surface))
                    {
                        *valid &= draw_shadow(server->scene, surface);
                    }
                    if (surface->role == COMP_ROLE_TOPLEVEL && surface->xdg->ssd)
                    {
                        *valid &= draw_frame(server, server->scene, surface);
                    }
                }
                if (regions)
                {
                    pixman_region32_fini(&surface->visible_frame);
                }
            }
            draw_tree(server->scene, surface, regions, valid);
        }
    }
}

static int draw_scene(struct comp_server* server)
{
    struct comp_session* shown = server->shown;
    struct wl_list* layers[] = {
        shown ? &shown->layers[COMP_LAYER_BACKGROUND] : NULL,
        shown ? &shown->stack : NULL,
        shown ? &shown->layers[COMP_LAYER_PANEL] : NULL,
        shown ? &shown->layers[COMP_LAYER_OVERLAY] : NULL,
        shown ? &shown->input_popups : NULL,
        shown ? &shown->layers[COMP_LAYER_LOCK] : NULL
    };
    const size_t count = shown ? sizeof(layers) / sizeof(layers[0]) : 0;
    pixman_region32_t remaining;
    pixman_region32_init(&remaining);
    int valid = pixman_region32_copy(&remaining, &server->damage);
    struct comp_surface* surface;
    for (size_t i = count; i > 0; --i)
    {
        wl_list_for_each_reverse(surface, layers[i - 1], stack_link)
        {
            if (!comp_surface_visible(surface))
            {
                continue;
            }
            cover_tree(surface, &remaining, &valid);
            if (decorated(surface))
            {
                int box[4];
                comp_window_box(surface, box);
                pixman_region32_init(&surface->visible_frame);
                valid = valid
                        && pixman_region32_intersect_rect(
                            &surface->visible_frame,
                            &remaining,
                            box[0],
                            box[1],
                            (unsigned)(box[2] + COMP_SHADOW),
                            (unsigned)(box[3] + COMP_SHADOW)
                        );
            }
        }
    }
    if (set_clip(server->scene, &remaining, 1, &valid))
    {
        valid = fill(server->scene, server->background, 0, 0, (int)server->width, (int)server->height);
    }
    pixman_region32_fini(&remaining);
    /* Finish the walk even on failure to release every scratch region. */
    draw_layers(server, layers, count, 1, &valid);
    if (!valid)
    {
        comp_log("OK_COMPOSITOR repaint=retry-clip\n");
        valid = pixman_image_set_clip_region32(server->scene, &server->damage);
        if (valid)
        {
            valid = fill(server->scene, server->background, 0, 0, (int)server->width, (int)server->height);
            draw_layers(server, layers, count, 0, &valid);
        }
    }
    pixman_image_set_clip_region32(server->scene, NULL);
    return valid;
}

static void clip_box(struct comp_server* server, int box[4])
{
    int x0 = box[0] < 0 ? 0 : box[0], y0 = box[1] < 0 ? 0 : box[1];
    int x1 = box[0] + box[2], y1 = box[1] + box[3];
    if (x1 > (int)server->width)
    {
        x1 = (int)server->width;
    }
    if (y1 > (int)server->height)
    {
        y1 = (int)server->height;
    }
    box[0] = x0;
    box[1] = y0;
    box[2] = x1 > x0 ? x1 - x0 : 0;
    box[3] = y1 > y0 ? y1 - y0 : 0;
}

static void cursor_image(struct comp_server* server, pixman_image_t** image, int* hx, int* hy)
{
    struct comp_seat* seat = &server->seat;
    if (seat->cursor_surface && seat->cursor_surface->image)
    {
        *image = seat->cursor_surface->image;
        *hx = seat->cursor_hotspot_x;
        *hy = seat->cursor_hotspot_y;
    }
    else
    {
        *image = server->default_cursor;
        *hx = 1;
        *hy = 1;
    }
}

static int draw_scanout(struct comp_server* server)
{
    pixman_region32_t copy;
    pixman_region32_init(&copy);
    int valid = pixman_region32_copy(&copy, &server->damage);
    pixman_image_t* cursor = NULL;
    int hx = 0, hy = 0;
    cursor_image(server, &cursor, &hx, &hy);
    int px = wl_fixed_to_int(server->seat.pointer_x), py = wl_fixed_to_int(server->seat.pointer_y);
    /* Hotspots have the full signed protocol range. Clip before narrowing. */
    int64_t x = (int64_t)px - hx, y = (int64_t)py - hy;
    int64_t right = x + (cursor ? pixman_image_get_width(cursor) : 0);
    int64_t bottom = y + (cursor ? pixman_image_get_height(cursor) : 0);
    int show =
        cursor && !server->seat.cursor_hidden && x < server->width && y < server->height && right > 0 && bottom > 0;
    pixman_box32_t box = {0};
    if (show)
    {
        box.x1 = x < 0 ? 0 : (int32_t)x;
        box.y1 = y < 0 ? 0 : (int32_t)y;
        box.x2 = (int32_t)(right > server->width ? server->width : right);
        box.y2 = (int32_t)(bottom > server->height ? server->height : bottom);
    }
    int32_t rect[4] = {box.x1, box.y1, box.x2 - box.x1, box.y2 - box.y1};
    int update = server->cursor_changed || show != server->cursor_drawn
                 || (show
                     && (memcmp(rect, server->cursor_rect, sizeof(rect))
                         || pixman_region32_contains_rectangle(&server->damage, &box) != PIXMAN_REGION_OUT));
    if (update && server->cursor_drawn)
    {
        valid = valid
                && pixman_region32_union_rect(
                    &copy,
                    &copy,
                    server->cursor_rect[0],
                    server->cursor_rect[1],
                    (unsigned)server->cursor_rect[2],
                    (unsigned)server->cursor_rect[3]
                );
    }
    if (update && show)
    {
        valid =
            valid && pixman_region32_union_rect(&copy, &copy, rect[0], rect[1], (unsigned)rect[2], (unsigned)rect[3]);
    }
    if (!valid || !pixman_region32_intersect_rect(&copy, &copy, 0, 0, server->width, server->height)
        || !pixman_image_set_clip_region32(server->frame, &copy))
    {
        pixman_image_set_clip_region32(server->frame, NULL);
        pixman_region32_fini(&copy);
        return 0;
    }
    pixman_image_composite32(
        PIXMAN_OP_SRC,
        server->scene,
        NULL,
        server->frame,
        0,
        0,
        0,
        0,
        0,
        0,
        (int)server->width,
        (int)server->height
    );
    if (update && show)
    {
        pixman_image_composite32(
            PIXMAN_OP_OVER,
            cursor,
            NULL,
            server->frame,
            (int32_t)(box.x1 - x),
            (int32_t)(box.y1 - y),
            0,
            0,
            rect[0],
            rect[1],
            rect[2],
            rect[3]
        );
    }
    pixman_image_set_clip_region32(server->frame, NULL);
    pixman_region32_fini(&copy);
    server->cursor_drawn = show;
    memcpy(server->cursor_rect, rect, sizeof(rect));
    return 1;
}

/* Content digests of surfaces whose content changed, from the scene. */
static void report_contents(struct comp_server* server)
{
    struct comp_surface* surface;
    wl_list_for_each(surface, &server->surfaces, link)
    {
        if (!surface->content_changed || !comp_surface_visible(surface))
        {
            continue;
        }
        surface->content_changed = 0;
        if (!surface->mapped || surface->role == COMP_ROLE_CURSOR || !surface->image)
        {
            continue;
        }
        int box[4] = {surface->x, surface->y, surface->width, surface->height};
        clip_box(server, box);
        if (!box[2] || !box[3])
        {
            continue;
        }
        comp_trace(
            "OK_COMPOSITOR content surface=%u frame=%u rect=%d,%d,%dx%d digest=0x%08x\n",
            surface->id,
            server->frame_serial,
            box[0],
            box[1],
            box[2],
            box[3],
            frame_digest_rect(
                server->scene_pixels,
                server->width,
                (uint32_t)box[0],
                (uint32_t)box[1],
                (uint32_t)box[2],
                (uint32_t)box[3]
            )
        );
    }
}

static uint32_t pending_damage_box[4], pending_damage_rects, pending_damage_digest, pending_frame_digest;
static int32_t pending_pointer[2];
static int pending_trace;

/* Return the remaining wait even if client activity woke the loop early. */
static int activation_delay(struct comp_server* server, int busy)
{
    const uint32_t limit = 1000;
    uint32_t now = comp_now_ms();
    if (!server->retry_after)
    {
        server->activation_start = now;
    }
    uint32_t elapsed = now - server->activation_start;
    if (elapsed >= limit)
    {
        comp_seat_client_failed(server, EBUSY);
        return -1;
    }
    if (busy)
    {
        server->retry_after = elapsed + 25 < limit ? elapsed + 25 : limit;
    }
    return elapsed < server->retry_after ? (int)(server->retry_after - elapsed) : 0;
}

static int retry_repaint(struct comp_server* server)
{
    if (server->retry_after)
    {
        comp_damage_all(server);
        return activation_delay(server, 1);
    }
    int delay = server->retry_ms ? 2 * server->retry_ms : 25;
    server->retry_ms = delay > 1000 ? 1000 : delay;
    server->retry_waiting = 1;
    wl_event_source_timer_update(server->present_watchdog, server->retry_ms);
    return -1;
}

int comp_repaint(struct comp_server* server)
{
    if (server->retry_after)
    {
        int delay = activation_delay(server, 0);
        if (delay)
        {
            return delay;
        }
    }
    struct comp_surface* surface;
    /* Those of a frame whose vblank never came go with this one. */
    int callbacks = !wl_list_empty(&server->presenting);
    wl_list_for_each(surface, &server->surfaces, link)
    {
        if (!wl_list_empty(&surface->frames) && comp_surface_visible(surface))
        {
            callbacks = 1;
        }
    }
    server->repaint_needed = 0;
    if (!pixman_region32_intersect_rect(&server->damage, &server->damage, 0, 0, server->width, server->height))
    {
        pixman_box32_t all = {0, 0, (int)server->width, (int)server->height};
        pixman_region32_reset(&server->damage, &all);
    }
    int scene_damaged = pixman_region32_not_empty(&server->damage);
    if (!scene_damaged && !server->cursor_changed && !callbacks)
    {
        return -1;
    }
    if ((scene_damaged && !draw_scene(server)) || !draw_scanout(server))
    {
        comp_log("OK_COMPOSITOR fail=repaint-clip\n");
        return retry_repaint(server);
    }
    /* Keep damage and callbacks until the display accepts the frame. */
    if (backend_present(server) != 0)
    {
        if (errno == EBUSY)
        {
            comp_damage_all(server);
            return activation_delay(server, 1);
        }
        if (errno == EAGAIN)
        {
            return retry_repaint(server);
        }
        if (errno != EACCES) /* Revocation has its own display event. */
        {
            comp_log("OK_COMPOSITOR fail=present errno=%d\n", errno);
            server->present_failed = 1;
            server->quit = 1;
        }
        return -1;
    }
    server->retry_after = 0;
    server->retry_ms = 0;
    pending_pointer[0] = wl_fixed_to_int(server->seat.pointer_x);
    pending_pointer[1] = wl_fixed_to_int(server->seat.pointer_y);
    pixman_box32_t* extents = pixman_region32_extents(&server->damage);
    int count = 0;
    pixman_region32_rectangles(&server->damage, &count);
    pending_damage_rects = (uint32_t)count;
    pending_damage_box[0] = scene_damaged ? (uint32_t)extents->x1 : 0;
    pending_damage_box[1] = scene_damaged ? (uint32_t)extents->y1 : 0;
    pending_damage_box[2] = scene_damaged ? (uint32_t)(extents->x2 - extents->x1) : 0;
    pending_damage_box[3] = scene_damaged ? (uint32_t)(extents->y2 - extents->y1) : 0;
    /* The greeter can show password dots. The session may change before vblank. */
    pending_trace = comp_tracing && (!server->shown || server->shown->kind != COMP_SESSION_GREETER);
    pending_damage_digest = scene_damaged && pending_trace ? frame_digest_rect(
                                                                 server->scene_pixels,
                                                                 server->width,
                                                                 pending_damage_box[0],
                                                                 pending_damage_box[1],
                                                                 pending_damage_box[2],
                                                                 pending_damage_box[3]
                                                             )
                                                           : 0;
    pending_frame_digest =
        pending_trace ? frame_digest_rect(server->scene_pixels, server->width, 0, 0, server->width, server->height) : 0;
    ++server->frame_serial;
    if (pending_trace)
    {
        report_contents(server);
    }
    server->cursor_changed = 0;
    pixman_region32_clear(&server->damage);
    wl_list_for_each(surface, &server->surfaces, link)
    {
        if (!comp_surface_visible(surface))
        {
            continue; /* a hidden client has nothing to draw for */
        }
        wl_list_insert_list(server->presenting.prev, &surface->frames);
        wl_list_init(&surface->frames);
    }
    server->present_pending = 1;
    return -1;
}

void comp_frame_presented(struct comp_server* server, uint64_t sequence, uint32_t time_ms)
{
    if (!server->lease_presented && (int32_t)(server->frame_serial - server->picture_frame) >= 0)
    {
        /* Events already queued at the first vblank belong to the old picture. */
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        {
            server->quit = 1;
            return;
        }
        server->seat.input_after = (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
        server->lease_presented = 1;
    }
    ++server->presents;
    if (pending_trace && (server->frame_serial <= 400 || server->frame_serial % 600 == 0))
    {
        comp_trace(
            "OK_COMPOSITOR frame=%u sequence=%llu damage=%u,%u,%ux%u rects=%u damage_digest=0x%08x "
            "frame_digest=0x%08x pointer=%d,%d\n",
            server->frame_serial,
            (unsigned long long)sequence,
            pending_damage_box[0],
            pending_damage_box[1],
            pending_damage_box[2],
            pending_damage_box[3],
            pending_damage_rects,
            pending_damage_digest,
            pending_frame_digest,
            pending_pointer[0],
            pending_pointer[1]
        );
    }
    struct wl_resource *callback, *next;
    wl_resource_for_each_safe(callback, next, &server->presenting)
    {
        wl_callback_send_done(callback, time_ms);
        wl_resource_destroy(callback);
    }
    server->present_pending = 0;
    wl_event_source_timer_update(server->present_watchdog, 0);
    comp_seat_client_presented(server);
    comp_control_presented(server, server->frame_serial);
}

/* The cursor plane */

/* The built-in arrow: 12x18, a black outline around a white body, the hot
 * spot at (1,1). */
int comp_cursor_init(struct comp_server* server)
{
    static const char* shape[] = {
        "X           ",
        "XX          ",
        "X.X         ",
        "X..X        ",
        "X...X       ",
        "X....X      ",
        "X.....X     ",
        "X......X    ",
        "X.......X   ",
        "X........X  ",
        "X.........X ",
        "X......XXXXX",
        "X...X..X    ",
        "X..XX..X    ",
        "X.X  X..X   ",
        "XX   X..X   ",
        "X     X..X  ",
        "      XXXX  ",
    };
    pixman_image_t* image = pixman_image_create_bits(PIXMAN_a8r8g8b8, 12, 18, NULL, 0);
    if (!image)
    {
        return -1;
    }
    uint32_t* pixels = pixman_image_get_data(image);
    int stride = pixman_image_get_stride(image) / 4;
    for (int y = 0; y < 18; ++y)
    {
        for (int x = 0; x < 12; ++x)
        {
            pixels[y * stride + x] = shape[y][x] == 'X' ? 0xff000000u : shape[y][x] == '.' ? 0xffffffffu : 0;
        }
    }
    server->default_cursor = image;
    return 0;
}

void comp_cursor_changed(struct comp_server* server)
{
    pixman_image_t* image = NULL;
    int hx = 0, hy = 0;
    server->cursor_changed = 1;
    comp_schedule_repaint(server);
    if (!comp_tracing)
    {
        return;
    }
    cursor_image(server, &image, &hx, &hy);
    int width = image ? pixman_image_get_width(image) : 0, height = image ? pixman_image_get_height(image) : 0;
    uint32_t digest = image ? frame_digest_rect(
                                  pixman_image_get_data(image),
                                  (uint32_t)pixman_image_get_stride(image) / 4,
                                  0,
                                  0,
                                  (uint32_t)width,
                                  (uint32_t)height
                              )
                            : 0;
    struct comp_seat* seat = &server->seat;
    int client = seat->cursor_surface && seat->cursor_surface->image;
    comp_log(
        "OK_COMPOSITOR cursor=%s surface=%u size=%dx%d hotspot=%d,%d digest=0x%08x\n",
        seat->cursor_hidden ? "hidden"
        : client            ? "surface"
                            : "default",
        client ? seat->cursor_surface->id : 0,
        width,
        height,
        hx,
        hy,
        digest
    );
}
