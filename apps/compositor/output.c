/*
 * The output: wl_output (version 3, the seat's display mode) and the present
 * watchdog that recovers a lost vblank.
 */
#define _GNU_SOURCE
#include "compositor.h"

/* wl_output, version 3: one output, the seat's display mode. */

static void output_release(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_output_interface output_implementation = {
    .release = output_release,
};

static void send_mode(struct comp_server* server, struct wl_resource* resource)
{
    int version = wl_resource_get_version(resource);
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
static void unbind_output(struct wl_resource* resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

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
        wl_resource_for_each(resource, &server->outputs)
        {
            send_mode(server, resource);
        }
    }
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
#ifdef OK_WAYLAND_BRIDGE
    wl_resource_set_implementation(resource, &output_implementation, server, unbind_output);
    wl_list_insert(&server->outputs, wl_resource_get_link(resource));
    if (!server->width || !server->height)
    {
        return;
    }
#else
    wl_resource_set_implementation(resource, &output_implementation, server, NULL);
#endif
    send_mode(server, resource);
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
        comp_schedule_repaint(server);
    }
    return 0;
}

int comp_output_init(struct comp_server* server)
{
#ifdef OK_WAYLAND_BRIDGE
    wl_list_init(&server->outputs);
#endif
    if (!wl_global_create(server->display, &wl_output_interface, 3, server, bind_output))
    {
        return -1;
    }
    server->present_watchdog = wl_event_loop_add_timer(server->loop, present_watchdog, server);
    return server->present_watchdog ? 0 : -1;
}
