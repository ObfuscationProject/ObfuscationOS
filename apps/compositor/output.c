/*
 * The output: wl_output (version 3, the seat's display mode) and the present
 * watchdog that recovers a lost vblank.
 */
#define _GNU_SOURCE
#include "compositor.h"
#include "text_input.h"

#include <stdlib.h>

/* wl_output, version 3: one output, the seat's display mode. */

static void output_release(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_output_interface output_implementation = {
    .release = output_release,
};

static void output_gone(struct wl_resource* resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

static void describe(struct comp_server* server, struct wl_resource* resource)
{
    uint32_t version = wl_resource_get_version(resource);
    wl_output_send_geometry(
        resource,
        0,
        0,
        0,
        0,
        WL_OUTPUT_SUBPIXEL_UNKNOWN,
        "ObfuscationOS",
        server->output_name,
        WL_OUTPUT_TRANSFORM_NORMAL
    );
    wl_output_send_mode(
        resource,
        WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
        (int32_t)server->width,
        (int32_t)server->height,
        (int32_t)server->refresh_mhz
    );
    if (version >= WL_OUTPUT_SCALE_SINCE_VERSION)
    {
        wl_output_send_scale(resource, 1);
    }
    if (version >= WL_OUTPUT_DONE_SINCE_VERSION)
    {
        wl_output_send_done(resource);
    }
}

#ifdef OK_WAYLAND_BRIDGE
void comp_output_resize(struct comp_server* server, unsigned width, unsigned height)
{
    if (width == server->width && height == server->height)
    {
        return;
    }
    server->width = width;
    server->height = height;
    if (width && height)
    {
        struct wl_resource* resource;
        wl_resource_for_each(resource, &server->outputs) describe(server, resource);
    }
}
#else
void comp_new_picture(struct comp_server* server)
{
    /* A vblank still in flight belongs to the departing picture. */
    comp_seat_discard_reports(server);
    server->picture_frame = server->frame_serial + 1;
    server->lease_presented = 0;
    if (server->present_pending)
    {
        wl_event_source_timer_update(server->present_watchdog, 1000);
    }
    comp_damage_all(server);
}

/* Keep the old pair intact if even the second image cannot be made. */
int comp_output_resize(
    struct comp_server* server,
    uint32_t width,
    uint32_t height,
    uint32_t pitch,
    uint32_t refresh,
    uint32_t* pixels
)
{
    uint32_t* storage = calloc((size_t)width * height, 4);
    pixman_image_t* scene =
        storage ? pixman_image_create_bits(PIXMAN_x8r8g8b8, (int)width, (int)height, storage, (int)width * 4) : NULL;
    pixman_image_t* frame =
        scene ? pixman_image_create_bits(PIXMAN_x8r8g8b8, (int)width, (int)height, pixels, (int)pitch) : NULL;
    if (!frame)
    {
        if (scene)
        {
            pixman_image_unref(scene);
        }
        free(storage);
        return -1;
    }
    uint32_t old_width = server->width, old_height = server->height;
    if (server->frame)
    {
        pixman_image_unref(server->frame);
    }
    if (server->scene)
    {
        pixman_image_unref(server->scene);
    }
    free(server->scene_pixels);
    server->width = width;
    server->height = height;
    server->pitch = pitch;
    server->refresh_mhz = refresh;
    server->scene_pixels = storage;
    server->frame_pixels = pixels;
    server->scene = scene;
    server->frame = frame;
    if (!server->present_watchdog)
    {
        return 0;
    }
    /* SET_MODE discards pending flips. Carry callbacks to the full repaint. */
    server->present_pending = server->retry_waiting = server->retry_ms = 0;
    wl_event_source_timer_update(server->present_watchdog, 0);
    server->cursor_drawn = 0;
    server->cursor_changed = 1;
    if (server->seat.grab != COMP_GRAB_NONE)
    {
        comp_window_grab_end(server, comp_now_ms());
    }
    struct wl_resource* output;
    wl_resource_for_each(output, &server->outputs) describe(server, output);
    struct comp_surface* surface;
    wl_list_for_each(surface, &server->surfaces, link)
    {
        if (surface->layer && surface->layer->configured_once)
        {
            comp_layer_resize(surface->layer);
        }
    }
    struct comp_session* session;
    wl_list_for_each(session, &server->sessions, link)
    {
        comp_session_layout(session);
        comp_input_popup_place(session);
    }
    comp_seat_resize(server, old_width, old_height);
    comp_damage_all(server);
    return 0;
}
#endif

static void bind_output(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct comp_server* server = data;
    struct wl_resource* resource = wl_resource_create(client, &wl_output_interface, version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &output_implementation, server, output_gone);
    wl_list_insert(&server->outputs, wl_resource_get_link(resource));
#ifdef OK_WAYLAND_BRIDGE
    if (!server->width || !server->height)
    {
        return;
    }
#endif
    describe(server, resource);
}

/* The same timer wakes a refused present or recovers a lost vblank. */
static int present_watchdog(void* data)
{
    struct comp_server* server = data;
    if (server->retry_waiting)
    {
        server->retry_waiting = 0;
        comp_schedule_repaint(server);
    }
    else if (server->present_pending)
    {
        comp_log("OK_COMPOSITOR present=watchdog frame=%u\n", server->frame_serial);
        server->present_pending = 0;
        /* The submitted frame consumed its damage, even on LOCK. */
        comp_damage_all(server);
    }
    return 0;
}

int comp_output_init(struct comp_server* server)
{
    wl_list_init(&server->outputs);
    if (!wl_global_create(server->display, &wl_output_interface, 3, server, bind_output))
    {
        return -1;
    }
    server->present_watchdog = wl_event_loop_add_timer(server->loop, present_watchdog, server);
    return server->present_watchdog ? 0 : -1;
}
