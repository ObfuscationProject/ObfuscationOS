/* The lease holder owns the trial, the clock and the machine preference.
 * A client may disappear while its new size is unusable. */
#define _GNU_SOURCE
#include "../seat/present.h"
#include "compositor.h"
#include "ok-shell-v1-server-protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void send_state(struct comp_modes* modes, struct wl_resource* resource, uint32_t status, uint32_t now)
{
    unsigned seconds = 0;
    if (modes->owner == resource)
    {
        status = OK_DISPLAY_V1_STATUS_TRIAL;
        seconds = display_seconds(&modes->trial, now);
    }
    else if (modes->trial.phase != display_idle)
    {
        status = OK_DISPLAY_V1_STATUS_BUSY;
    }
    ok_display_v1_send_state(resource, modes->active, modes->suggested, status, seconds);
}

static void broadcast(struct comp_modes* modes, uint32_t status)
{
    struct wl_resource* resource;
    uint32_t now = comp_now_ms();
    wl_resource_for_each(resource, &modes->clients) send_state(modes, resource, status, now);
}

/* A clock while a trial, its return or somebody watching needs one. */
static void watch(struct comp_modes* modes)
{
    int delay = modes->owner ? display_wait(&modes->trial, comp_now_ms()) : 1000;
    if (!modes->owner && modes->trial.phase == display_idle && wl_list_empty(&modes->clients))
    {
        delay = 0;
    }
    else if (!delay)
    {
        delay = 1;
    }
    if (modes->timer)
    {
        wl_event_source_timer_update(modes->timer, delay);
    }
}

static void restore(struct comp_server* server, uint32_t now)
{
    struct comp_modes* modes = &server->modes;
    modes->owner = NULL;
    struct display_trial* trial = &modes->trial;
    trial->phase = display_returning;
    if (!server->lease_held)
    {
        broadcast(modes, OK_DISPLAY_V1_STATUS_BUSY);
        return;
    }
    int failed = backend_mode(server, trial->previous) || display_end(trial, modes->rollback);
    if (failed)
    {
        display_retry(trial, now, present_retryable(errno));
    }
    watch(modes);
    broadcast(modes, failed ? OK_DISPLAY_V1_STATUS_BUSY : OK_DISPLAY_V1_STATUS_REVERTED);
}

void comp_modes_cancel(struct comp_server* server)
{
    if (server->modes.owner)
    {
        restore(server, comp_now_ms());
    }
}

void comp_modes_changed(struct comp_server* server)
{
    if (server->modes.owner)
    {
        comp_modes_cancel(server);
    }
    else
    {
        broadcast(&server->modes, OK_DISPLAY_V1_STATUS_IDLE);
    }
}

static int rollback_path(struct comp_server* server)
{
    struct comp_modes* modes = &server->modes;
    if (!server->session_dir)
    {
        return -1;
    }
    int n = snprintf(modes->rollback, sizeof(modes->rollback), "%s/display-previous", server->session_dir);
    return n < 0 || (size_t)n >= sizeof(modes->rollback) ? -1 : 0;
}

void comp_modes_resume(struct comp_server* server)
{
    struct comp_modes* modes = &server->modes;
    struct display_trial* trial = &modes->trial;
    if (trial->phase != display_returning)
    {
        if (rollback_path(server))
        {
            return;
        }
        display_recover(trial, read_size(modes->rollback, modes->sizes, modes->count));
    }
    if (trial->phase == display_reading)
    {
        display_retry(trial, comp_now_ms(), 0);
        watch(modes);
        broadcast(modes, OK_DISPLAY_V1_STATUS_BUSY);
        return;
    }
    if (trial->phase == display_returning)
    {
        restore(server, comp_now_ms());
        return;
    }
    int saved = read_size(modes->path, modes->sizes, modes->count);
    if (saved >= 0 && (unsigned)saved != modes->active && backend_mode(server, (unsigned)saved))
    {
        comp_log("OK_COMPOSITOR saved-mode=unavailable\n");
    }
    broadcast(modes, OK_DISPLAY_V1_STATUS_IDLE);
}

static int allowed(struct comp_server* server, struct wl_client* client)
{
    struct comp_session* session = comp_session_of(client);
    return server->lease_held && session && session == server->shown && session->kind != COMP_SESSION_GREETER
           && !session->ending && !session->locked;
}

static void try_mode(struct wl_client* client, struct wl_resource* resource, uint32_t index)
{
    struct comp_server* server = wl_resource_get_user_data(resource);
    struct comp_modes* modes = &server->modes;
    struct display_trial* trial = &modes->trial;
    if (!allowed(server, client) || index >= modes->count || rollback_path(server)
        || display_begin(trial, modes->rollback, modes->sizes, modes->count, modes->active))
    {
        send_state(modes, resource, OK_DISPLAY_V1_STATUS_FAILED, comp_now_ms());
        return;
    }
    int result = backend_mode(server, index);
    if (result)
    {
        if (result == display_unmapped || display_end(trial, modes->rollback))
        {
            restore(server, comp_now_ms());
        }
        else
        {
            send_state(modes, resource, OK_DISPLAY_V1_STATUS_FAILED, comp_now_ms());
        }
        return;
    }
    modes->owner = resource;
    trial->deadline = comp_now_ms() + display_trial_ms;
    watch(modes);
    broadcast(modes, OK_DISPLAY_V1_STATUS_TRIAL);
}

static void keep(struct wl_client* client, struct wl_resource* resource)
{
    struct comp_server* server = wl_resource_get_user_data(resource);
    struct comp_modes* modes = &server->modes;
    if (modes->owner != resource)
    {
        return;
    }
    if (!allowed(server, client) || display_left(&modes->trial, comp_now_ms()) <= 0
        || display_end(&modes->trial, modes->rollback))
    {
        restore(server, comp_now_ms());
        return;
    }
    modes->owner = NULL;
    int error = save_size(modes->path, modes->sizes[modes->active]);
    broadcast(modes, error ? OK_DISPLAY_V1_STATUS_UNSAVED : OK_DISPLAY_V1_STATUS_SAVED);
}

static void revert(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_server* server = wl_resource_get_user_data(resource);
    if (server->modes.owner == resource)
    {
        restore(server, comp_now_ms());
    }
}

static void gone(struct wl_resource* resource)
{
    wl_list_remove(wl_resource_get_link(resource));
    revert(NULL, resource);
}

static void destroy(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static const struct ok_display_v1_interface requests =
    {.destroy = destroy, .try_mode = try_mode, .keep = keep, .revert = revert};

static void bind_display(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct comp_server* server = data;
    struct comp_modes* modes = &server->modes;
    struct wl_resource* resource = wl_resource_create(client, &ok_display_v1_interface, version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &requests, server, gone);
    wl_list_insert(&modes->clients, wl_resource_get_link(resource));
    for (unsigned i = 0; i < modes->count; ++i)
    {
        ok_display_v1_send_mode(resource, modes->sizes[i].width, modes->sizes[i].height);
    }
    send_state(modes, resource, OK_DISPLAY_V1_STATUS_IDLE, comp_now_ms());
    watch(modes);
}

void comp_modes_tick(struct comp_server* server, uint32_t now)
{
    struct comp_modes* modes = &server->modes;
    if (!server->lease_held)
    {
        return;
    }
    if (modes->trial.phase != display_idle && display_left(&modes->trial, now) <= 0)
    {
        if (modes->trial.phase == display_reading)
        {
            comp_modes_resume(server);
        }
        else
        {
            restore(server, now);
        }
        return;
    }
    if (modes->owner)
    {
        send_state(modes, modes->owner, OK_DISPLAY_V1_STATUS_TRIAL, now);
    }
    if (!wl_list_empty(&modes->clients))
    {
        int hint = backend_suggestion(server);
        if (hint != modes->suggested)
        {
            modes->suggested = hint;
            broadcast(modes, OK_DISPLAY_V1_STATUS_IDLE);
        }
    }
}

static int tick(void* data)
{
    struct comp_server* server = data;
    comp_modes_tick(server, comp_now_ms());
    watch(&server->modes);
    return 0;
}

int comp_modes_init(struct comp_server* server)
{
    struct comp_modes* modes = &server->modes;
    modes->suggested = -1;
    wl_list_init(&modes->clients);
    modes->timer = wl_event_loop_add_timer(server->loop, tick, server);
    if (!modes->timer)
    {
        return -1;
    }
    return wl_global_create(server->display, &ok_display_v1_interface, 1, server, bind_display) ? 0 : -1;
}
