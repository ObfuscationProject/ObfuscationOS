/*
 * The input-method engine's side: zwp_input_method_manager_v2 (version 1),
 * its keyboard grab and candidate popups, and zwp_virtual_keyboard_manager_v1
 * (version 1), through which the engine gives back the keys it does not use
 * (docs/plans/DESKTOP_CONTRACT.md, "Input method").
 *
 * A session has one engine; a second one gets `unavailable`. The engine is
 * active while text_input.c names an active text input; only then does its
 * grab take the seat's keys, and hear of the modifiers: what is typed into a
 * password field or at the lock screen never reaches it. The grab gets the
 * release of a key exactly when it got the press, whoever else has the key by
 * then, unless the session left the screen in between. Edits it commits for a text input that is gone
 * (a serial older than the activation) are dropped, so text composed for one
 * field never lands in the next. The virtual keyboard is the engine's alone:
 * another client's create_virtual_keyboard is `unauthorized`.
 *
 * Keys around a focus change: when the engine goes inactive it may still have
 * presses it is about to give back. They go to the surface with the focus by
 * then, once each, and later keys wait for them, so none is lost, doubled or
 * overtaken. The engine ends the wait with an empty commit that carries the
 * serial of the deactivation's done; one that does not is waited for
 * HOLD_MS, and what it gives back after that is dropped.
 *
 * A popup is a wl_surface role of its own, kept in session->input_popups and
 * drawn above everything but the lock layer.
 *
 * Markers carry sizes, never text:
 *   OK_COMPOSITOR input_method=ready|unavailable|gone session=N
 *   OK_COMPOSITOR input_method=grab|ungrab | input_method=late keys=N (no answer in time)
 *   OK_COMPOSITOR input_method=edit commit=BYTES preedit=BYTES delete=B,A | input_method=stale serial=N
 *   OK_COMPOSITOR input_popup=mapped|placed surface=S x=X y=Y width=W height=H caret=X,Y,WxH
 *   OK_COMPOSITOR input_popup=unmapped surface=S
 */
#define _GNU_SOURCE
#include "input-method-unstable-v2-server-protocol.h"
#include "text_input.h"
#include "virtual-keyboard-unstable-v1-server-protocol.h"

#include <unistd.h>

#include <stdlib.h>
#include <string.h>

#define HOLD_MS 1000
#define HOLD_KEYS 64

struct held_key
{
    unsigned device;
    uint32_t time_ms, code;
    int32_t value;
};

struct comp_input_method
{
    struct wl_resource* resource;
    struct comp_session* session;
    int active;
    uint32_t done, activation; /* done events sent; their count at the last activation */
    struct comp_text_edit pending;
    struct wl_resource* grab;
    uint8_t grab_keys[sizeof(((struct comp_seat*)0)->keys_down)]; /* pressed in the grab, one bit a code */
    uint8_t owed[sizeof(((struct comp_seat*)0)->keys_down)];      /* and not given back yet */
    int sent;                                                     /* a press since the activation */
    int holding;                                                  /* until `hold_done` is acknowledged */
    uint32_t hold_done;
    int unacknowledged, resetting;
    uint32_t deactivated;
    struct wl_event_source* hold_timer;
    struct held_key held[HOLD_KEYS];
    unsigned held_count;
    struct wl_list popups; /* input_popup.link */
};

struct input_popup
{
    struct wl_resource* resource;
    struct comp_input_method* method; /* NULL once the engine is gone */
    struct comp_surface* surface;     /* NULL once destroyed */
    struct wl_list link;
};

static void destroy_resource(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void edit_clear(struct comp_text_edit* edit)
{
    free(edit->commit);
    free(edit->preedit);
    memset(edit, 0, sizeof(*edit));
}

/* Popups */

static int clamp(int value, int low, int high)
{
    return value > high ? (high < low ? low : high) : value < low ? low : value;
}

static void popup_unmap(struct comp_surface* surface)
{
    if (!surface->mapped)
    {
        return;
    }
    comp_surface_damage_tree(surface);
    surface->mapped = 0;
    wl_list_remove(&surface->stack_link);
    wl_list_init(&surface->stack_link);
    comp_trace("OK_COMPOSITOR input_popup=unmapped surface=%u\n", surface->id);
    comp_seat_pointer_update(surface->server, comp_now_ms());
}

/* Shows the popup at the caret of the active text input: under it, or above
 * it when the output ends below. Without a known caret it goes to the bottom
 * left corner of the focused surface. */
static void popup_place(struct input_popup* popup)
{
    struct comp_surface* surface = popup->surface;
    if (!surface)
    {
        return;
    }
    struct comp_input_method* method = popup->method;
    struct comp_text_input* input = method && method->active ? comp_text_input_active(method->session) : NULL;
    if (!input || !surface->image)
    {
        popup_unmap(surface);
        return;
    }
    const struct comp_surface* owner = input->surface;
    const struct comp_server* server = surface->server;
    int caret[4] = {owner->x, owner->y + owner->height, 0, 0};
    if (input->current.rect_known)
    {
        /* A caret outside its surface is held at the edge. */
        caret[0] = owner->x + clamp(input->current.rect[0], 0, owner->width);
        caret[1] = owner->y + clamp(input->current.rect[1], 0, owner->height);
        caret[2] = clamp(input->current.rect[2], 0, owner->width);
        caret[3] = clamp(input->current.rect[3], 0, owner->height);
    }
    int x = clamp(caret[0], 0, (int)server->width - surface->width);
    int y = caret[1] + caret[3];
    if (y + surface->height > (int)server->height)
    {
        y = caret[1] - surface->height;
    }
    y = clamp(y, 0, (int)server->height - surface->height);
    const int appears = !surface->mapped;
    if (!appears && x == surface->x && y == surface->y)
    {
        return;
    }
    if (!appears)
    {
        comp_surface_damage_tree(surface);
    }
    surface->x = x;
    surface->y = y;
    if (appears)
    {
        surface->mapped = 1;
        surface->content_changed = 1;
        wl_list_insert(method->session->input_popups.prev, &surface->stack_link);
    }
    comp_surface_reposition(surface);
    comp_surface_damage_tree(surface);
    zwp_input_popup_surface_v2_send_text_input_rectangle(
        popup->resource,
        caret[0] - x,
        caret[1] - y,
        caret[2],
        caret[3]
    );
    comp_trace(
        "OK_COMPOSITOR input_popup=%s surface=%u x=%d y=%d width=%d height=%d caret=%d,%d,%dx%d\n",
        appears ? "mapped" : "placed",
        surface->id,
        x,
        y,
        surface->width,
        surface->height,
        caret[0],
        caret[1],
        caret[2],
        caret[3]
    );
    comp_seat_pointer_update(surface->server, comp_now_ms());
}

static void place_popups(struct comp_input_method* method)
{
    struct input_popup* popup;
    wl_list_for_each(popup, &method->popups, link) popup_place(popup);
}

void comp_input_popup_place(struct comp_session* session)
{
    if (session->input_method)
    {
        place_popups(session->input_method);
    }
}

static struct input_popup* popup_of(struct comp_surface* surface)
{
    struct input_popup* popup;
    struct comp_input_method* method = surface->session ? surface->session->input_method : NULL;
    if (method)
    {
        wl_list_for_each(popup, &method->popups, link)
        {
            if (popup->surface == surface)
            {
                return popup;
            }
        }
    }
    return NULL;
}

void comp_input_popup_commit(struct comp_surface* surface)
{
    struct input_popup* popup = popup_of(surface);
    if (popup)
    {
        popup_place(popup);
    }
    else
    {
        popup_unmap(surface);
    }
}

void comp_input_popup_surface_gone(struct comp_surface* surface)
{
    struct input_popup* popup = popup_of(surface);
    popup_unmap(surface);
    if (popup)
    {
        popup->surface = NULL;
    }
}

static const struct zwp_input_popup_surface_v2_interface popup_implementation = {.destroy = destroy_resource};

static void popup_resource_destroyed(struct wl_resource* resource)
{
    struct input_popup* popup = wl_resource_get_user_data(resource);
    if (popup->surface)
    {
        popup_unmap(popup->surface);
    }
    wl_list_remove(&popup->link);
    free(popup);
}

/* The keyboard grab */

static const struct zwp_input_method_keyboard_grab_v2_interface grab_implementation = {.release = destroy_resource};

static void grab_send_modifiers(struct comp_input_method* method)
{
    const struct comp_seat* seat = &method->session->server->seat;
    zwp_input_method_keyboard_grab_v2_send_modifiers(
        method->grab,
        wl_display_next_serial(method->session->server->display),
        seat->depressed,
        seat->latched,
        seat->locked,
        seat->group
    );
}

static void grab_resource_destroyed(struct wl_resource* resource)
{
    struct comp_input_method* method = wl_resource_get_user_data(resource);
    if (!method || method->grab != resource)
    {
        return;
    }
    method->grab = NULL;
    comp_trace("OK_COMPOSITOR input_method=ungrab\n");
    if (method->active)
    {
        comp_seat_sync_modifiers(method->session->server);
    }
}

int comp_input_method_key(
    struct comp_server* server,
    uint32_t time_ms,
    uint32_t code,
    uint32_t state,
    int modifiers_changed
)
{
    struct comp_input_method* method = server->shown ? server->shown->input_method : NULL;
    if (!method || method->resetting || !method->grab || code >= 8 * sizeof(method->grab_keys))
    {
        return 0;
    }
    uint8_t* keys = &method->grab_keys[code / 8];
    const uint8_t bit = (uint8_t)(1u << (code % 8));
    const int press = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    /* The release of a key the grab got stays the grab's after a deactivation. */
    const int take = press ? method->active : (*keys & bit) != 0;
    *keys = (uint8_t)(press && take ? *keys | bit : *keys & ~bit);
    if (press && take)
    {
        method->owed[code / 8] |= bit;
        method->sent = 1;
    }
    if (take)
    {
        zwp_input_method_keyboard_grab_v2_send_key(
            method->grab,
            wl_display_next_serial(server->display),
            time_ms,
            code,
            state
        );
    }
    if (modifiers_changed && method->active)
    {
        grab_send_modifiers(method);
    }
    /* Without an active text input the client follows the modifiers itself;
     * the engine is told of them when it is active again. */
    return take && method->active;
}

/* Keys held back around a deactivation */

static void hold_begin(struct comp_input_method* method)
{
    if (!method->sent || !method->grab)
    {
        return;
    }
    method->sent = 0;
    method->holding = 1;
    method->hold_done = method->done;
    wl_event_source_timer_update(method->hold_timer, HOLD_MS);
}

/* What the engine had to give back is here: the keys behind it follow. */
static void hold_end(struct comp_input_method* method)
{
    if (!method->holding)
    {
        return;
    }
    struct held_key held[HOLD_KEYS];
    const unsigned count = method->held_count;
    memcpy(held, method->held, count * sizeof(held[0]));
    method->holding = 0;
    method->held_count = 0;
    memset(method->owed, 0, sizeof(method->owed));
    wl_event_source_timer_update(method->hold_timer, 0);
    for (unsigned index = 0; index < count; ++index)
    {
        comp_seat_key(
            method->session->server,
            held[index].device,
            held[index].time_ms,
            held[index].code,
            held[index].value
        );
    }
}

static int hold_timeout(void* data)
{
    struct comp_input_method* method = data;
    comp_trace("OK_COMPOSITOR input_method=late keys=%u\n", method->held_count);
    hold_end(method);
    return 0;
}

int comp_input_method_hold(struct comp_server* server, unsigned device, uint32_t time_ms, uint32_t code, int32_t value)
{
    struct comp_input_method* method = server->shown ? server->shown->input_method : NULL;
    if (!method || !method->holding)
    {
        return 0;
    }
    if (method->held_count == HOLD_KEYS)
    {
        hold_end(method);
        return 0;
    }
    method->held[method->held_count++] = (struct held_key){device, time_ms, code, value};
    return 1;
}

void comp_input_method_forget(struct comp_server* server, int device)
{
    struct comp_input_method* method = server->shown ? server->shown->input_method : NULL;
    if (method)
    {
        if (method->active)
        {
            comp_input_method_update(method->session, NULL, 0);
        }
        /* A timeout releases the queue, but the reply can still arrive. */
        method->resetting = method->unacknowledged;
        unsigned kept = 0;
        for (unsigned i = 0; device >= 0 && i < method->held_count; ++i)
        {
            if (method->held[i].device != (unsigned)device)
            {
                method->held[kept++] = method->held[i];
            }
        }
        method->held_count = kept;
        hold_end(method);
        method->sent = 0;
        memset(method->grab_keys, 0, sizeof(method->grab_keys));
        memset(method->owed, 0, sizeof(method->owed));
        edit_clear(&method->pending);
    }
}

/* zwp_input_method_v2 */

static struct comp_input_method* method_of(struct wl_resource* resource)
{
    return wl_resource_get_user_data(resource); /* NULL: unavailable */
}

static void set_text(struct wl_client* client, char** field, const char* text)
{
    free(*field);
    *field = strdup(text);
    if (!*field)
    {
        wl_client_post_no_memory(client);
    }
}

static void method_commit_string(struct wl_client* client, struct wl_resource* resource, const char* text)
{
    struct comp_input_method* method = method_of(resource);
    if (method)
    {
        set_text(client, &method->pending.commit, text);
    }
}

static void method_set_preedit_string(
    struct wl_client* client,
    struct wl_resource* resource,
    const char* text,
    int32_t cursor_begin,
    int32_t cursor_end
)
{
    struct comp_input_method* method = method_of(resource);
    if (!method)
    {
        return;
    }
    set_text(client, &method->pending.preedit, text);
    method->pending.cursor_begin = cursor_begin;
    method->pending.cursor_end = cursor_end;
}

static void method_delete_surrounding_text(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t before_length,
    uint32_t after_length
)
{
    (void)client;
    struct comp_input_method* method = method_of(resource);
    if (!method)
    {
        return;
    }
    method->pending.before = before_length;
    method->pending.after = after_length;
}

static void method_commit(struct wl_client* client, struct wl_resource* resource, uint32_t serial)
{
    (void)client;
    struct comp_input_method* method = method_of(resource);
    if (!method)
    {
        return;
    }
    if (method->unacknowledged && (int32_t)(serial - method->deactivated) >= 0 && (int32_t)(method->done - serial) >= 0)
    {
        method->unacknowledged = 0;
    }
    if (method->resetting)
    {
        /* Virtual keys have no serial. The deactivation ack fences old replies. */
        method->resetting = method->unacknowledged;
        if (!method->resetting && method->active && method->grab && method->session->server->shown == method->session)
        {
            /* The seat may have changed modifiers behind the fence. */
            grab_send_modifiers(method);
        }
        comp_trace("OK_COMPOSITOR input_method=stale serial=%u\n", serial);
        edit_clear(&method->pending);
        return;
    }
    const struct comp_text_edit* pending = &method->pending;
    const int answers = method->holding && (int32_t)(serial - method->hold_done) >= 0;
    if (answers)
    {
        hold_end(method);
    }
    if (!pending->commit && !pending->preedit && !pending->before && !pending->after
        && (answers || (!method->active && serial == method->done)))
    {
        return; /* an acknowledgement edits nothing */
    }
    struct comp_text_input* input = method->active ? comp_text_input_active(method->session) : NULL;
    if (!input || (int32_t)(serial - method->activation) < 0)
    {
        comp_trace("OK_COMPOSITOR input_method=stale serial=%u\n", serial);
    }
    else
    {
        const struct comp_text_edit* edit = &method->pending;
        comp_trace(
            "OK_COMPOSITOR input_method=edit commit=%lu preedit=%lu delete=%u,%u\n",
            edit->commit ? (unsigned long)strlen(edit->commit) : 0,
            edit->preedit ? (unsigned long)strlen(edit->preedit) : 0,
            edit->before,
            edit->after
        );
        comp_text_input_send(input, edit);
    }
    edit_clear(&method->pending);
}

static void method_get_input_popup_surface(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t id,
    struct wl_resource* surface_resource
)
{
    struct comp_input_method* method = method_of(resource);
    struct comp_surface* surface = comp_surface_from_resource(surface_resource);
    if (popup_of(surface))
    {
        /* The end of a surface is told to one popup. */
        wl_resource_post_error(resource, ZWP_INPUT_METHOD_V2_ERROR_ROLE, "the surface already has a popup");
        return;
    }
    if (comp_surface_set_role(surface, COMP_ROLE_INPUT_POPUP, resource, ZWP_INPUT_METHOD_V2_ERROR_ROLE) != 0)
    {
        return;
    }
    struct input_popup* popup = calloc(1, sizeof(*popup));
    if (!popup
        || !(
            popup->resource =
                wl_resource_create(client, &zwp_input_popup_surface_v2_interface, wl_resource_get_version(resource), id)
        ))
    {
        free(popup);
        wl_client_post_no_memory(client);
        return;
    }
    wl_list_init(&popup->link);
    wl_resource_set_implementation(popup->resource, &popup_implementation, popup, popup_resource_destroyed);
    if (!method)
    {
        return;
    }
    popup->method = method;
    popup->surface = surface;
    wl_list_insert(method->popups.prev, &popup->link);
}

static void method_grab_keyboard(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_input_method* method = method_of(resource);
    struct wl_resource* grab =
        wl_resource_create(client, &zwp_input_method_keyboard_grab_v2_interface, wl_resource_get_version(resource), id);
    if (!grab)
    {
        wl_client_post_no_memory(client);
        return;
    }
    /* A second grab of the engine is inert. */
    const int valid = method && !method->grab;
    wl_resource_set_implementation(grab, &grab_implementation, valid ? method : NULL, grab_resource_destroyed);
    if (!valid)
    {
        return;
    }
    struct comp_server* server = method->session->server;
    method->grab = grab;
    memset(method->grab_keys, 0, sizeof(method->grab_keys));
    int fd = comp_seat_keymap_fd(server);
    if (fd >= 0)
    {
        zwp_input_method_keyboard_grab_v2_send_keymap(
            grab,
            WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
            fd,
            (uint32_t)server->seat.keymap_size
        );
        close(fd);
    }
    zwp_input_method_keyboard_grab_v2_send_repeat_info(grab, server->seat.repeat_rate, server->seat.repeat_delay);
    if (method->active)
    {
        grab_send_modifiers(method);
    }
    comp_trace("OK_COMPOSITOR input_method=grab\n");
}

static const struct zwp_input_method_v2_interface method_implementation = {
    .commit_string = method_commit_string,
    .set_preedit_string = method_set_preedit_string,
    .delete_surrounding_text = method_delete_surrounding_text,
    .commit = method_commit,
    .get_input_popup_surface = method_get_input_popup_surface,
    .grab_keyboard = method_grab_keyboard,
    .destroy = destroy_resource,
};

static void method_resource_destroyed(struct wl_resource* resource)
{
    struct comp_input_method* method = method_of(resource);
    if (!method)
    {
        return;
    }
    struct comp_session* session = method->session;
    struct input_popup *popup, *next;
    wl_list_for_each_safe(popup, next, &method->popups, link)
    {
        if (popup->surface)
        {
            popup_unmap(popup->surface);
        }
        popup->method = NULL;
        popup->surface = NULL;
        wl_list_remove(&popup->link);
        wl_list_init(&popup->link);
    }
    if (method->grab)
    {
        wl_resource_set_user_data(method->grab, NULL);
    }
    session->input_method = NULL;
    hold_end(method); /* nobody else gives a key back */
    wl_event_source_remove(method->hold_timer);
    comp_log("OK_COMPOSITOR input_method=gone session=%u\n", session->id);
    /* What it was composing goes with it. */
    struct comp_text_input* input = method->active ? comp_text_input_active(session) : NULL;
    if (input)
    {
        const struct comp_text_edit nothing = {0};
        comp_text_input_send(input, &nothing);
        if (method->grab)
        {
            comp_seat_sync_modifiers(session->server);
        }
    }
    edit_clear(&method->pending);
    free(method);
}

void comp_input_method_update(struct comp_session* session, struct comp_text_input* input, int restarted)
{
    struct comp_input_method* method = session->input_method;
    if (!method || (!input && !method->active))
    {
        return;
    }
    /* A copied popup belongs to one activation, even across a resize. */
    if (!input || restarted || !method->active)
    {
        struct input_popup* popup;
        wl_list_for_each(popup, &method->popups, link)
        {
            struct comp_surface* surface = popup->surface;
            if (surface && surface->image)
            {
                popup_unmap(surface);
                pixman_image_unref(surface->image);
                surface->image = NULL;
                surface->width = surface->height = 0;
            }
        }
    }
    if (!input)
    {
        method->active = 0;
        zwp_input_method_v2_send_deactivate(method->resource);
        zwp_input_method_v2_send_done(method->resource);
        ++method->done;
        method->deactivated = method->done;
        method->unacknowledged = 1;
        if (method->grab)
        {
            comp_seat_sync_modifiers(session->server);
        }
        hold_begin(method);
        return;
    }
    const struct comp_text_state* state = &input->current;
    const int activated = restarted || !method->active;
    if (activated)
    {
        method->active = 1;
        method->activation = method->done + 1;
        zwp_input_method_v2_send_activate(method->resource);
    }
    if (state->surrounding)
    {
        zwp_input_method_v2_send_surrounding_text(
            method->resource,
            state->surrounding,
            (uint32_t)state->cursor,
            (uint32_t)state->anchor
        );
    }
    zwp_input_method_v2_send_text_change_cause(method->resource, state->cause);
    zwp_input_method_v2_send_content_type(method->resource, state->hint, state->purpose);
    zwp_input_method_v2_send_done(method->resource);
    ++method->done;
    if (activated && method->grab)
    {
        grab_send_modifiers(method);
    }
    place_popups(method);
}

/* zwp_input_method_manager_v2 */

static void manager_get_input_method(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* seat,
    uint32_t id
)
{
    (void)seat;
    struct comp_session* session = comp_session_of(client);
    struct wl_resource* created =
        wl_resource_create(client, &zwp_input_method_v2_interface, wl_resource_get_version(resource), id);
    if (!created || !session)
    {
        wl_client_post_no_memory(client);
        return;
    }
    const int allowed = session->kind != COMP_SESSION_GREETER && !session->input_method;
    struct comp_input_method* method = allowed ? calloc(1, sizeof(*method)) : NULL;
    wl_resource_set_implementation(created, &method_implementation, method, method_resource_destroyed);
    if (method && !(method->hold_timer = wl_event_loop_add_timer(session->server->loop, hold_timeout, method)))
    {
        wl_resource_set_user_data(created, NULL);
        free(method);
        method = NULL;
    }
    if (!method)
    {
        comp_log("OK_COMPOSITOR input_method=unavailable session=%u\n", session->id);
        zwp_input_method_v2_send_unavailable(created);
        return;
    }
    method->resource = created;
    method->session = session;
    wl_list_init(&method->popups);
    session->input_method = method;
    comp_log("OK_COMPOSITOR input_method=ready session=%u\n", session->id);
    struct comp_text_input* active = comp_text_input_active(session);
    if (active)
    {
        comp_input_method_update(session, active, 1);
    }
}

static const struct zwp_input_method_manager_v2_interface manager_implementation = {
    .get_input_method = manager_get_input_method,
    .destroy = destroy_resource,
};

static void bind_manager(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &zwp_input_method_manager_v2_interface, (int)version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &manager_implementation, data, NULL);
}

/* zwp_virtual_keyboard_v1. The user data is the server once a keymap was
 * set. The keymap itself is not used: the engine sends the seat's own codes. */

/* The shown session's engine, when this client is it. */
static struct comp_input_method* shown_engine(struct comp_server* server, struct wl_client* client)
{
    struct comp_input_method* method = server->shown ? server->shown->input_method : NULL;
    return method && !method->resetting && wl_resource_get_client(method->resource) == client ? method : NULL;
}

static void keyboard_keymap(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t format,
    int32_t fd,
    uint32_t size
)
{
    (void)format, (void)size;
    close(fd);
    struct comp_session* session = comp_session_of(client);
    if (session)
    {
        wl_resource_set_user_data(resource, session->server);
    }
}

static void keyboard_key(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t time,
    uint32_t key,
    uint32_t state
)
{
    struct comp_server* server = wl_resource_get_user_data(resource);
    if (!server)
    {
        wl_resource_post_error(resource, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_NO_KEYMAP, "no keymap was set");
        return;
    }
    struct comp_input_method* method = shown_engine(server, client);
    if (!method || key >= 8 * sizeof(method->owed))
    {
        return;
    }
    /* Inactive, it gives back a press its grab got, and any release. */
    uint8_t* owed = &method->owed[key / 8];
    const uint8_t bit = (uint8_t)(1u << (key % 8));
    if (state == WL_KEYBOARD_KEY_STATE_RELEASED || method->active || (*owed & bit))
    {
        comp_seat_virtual_key(server, time, key, state);
    }
    if (state != WL_KEYBOARD_KEY_STATE_RELEASED)
    {
        *owed &= (uint8_t)~bit;
    }
}

static void keyboard_modifiers(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t depressed,
    uint32_t latched,
    uint32_t locked,
    uint32_t group
)
{
    struct comp_server* server = wl_resource_get_user_data(resource);
    if (!server)
    {
        wl_resource_post_error(resource, ZWP_VIRTUAL_KEYBOARD_V1_ERROR_NO_KEYMAP, "no keymap was set");
        return;
    }
    struct comp_input_method* method = shown_engine(server, client);
    if (method && method->active)
    {
        comp_seat_virtual_modifiers(server, depressed, latched, locked, group);
    }
}

static const struct zwp_virtual_keyboard_v1_interface keyboard_implementation = {
    .keymap = keyboard_keymap,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .destroy = destroy_resource,
};

static void manager_create_virtual_keyboard(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* seat,
    uint32_t id
)
{
    (void)seat;
    struct comp_session* session = comp_session_of(client);
    if (!session || !session->input_method || wl_resource_get_client(session->input_method->resource) != client)
    {
        wl_resource_post_error(
            resource,
            ZWP_VIRTUAL_KEYBOARD_MANAGER_V1_ERROR_UNAUTHORIZED,
            "only the session's input method may create a virtual keyboard"
        );
        return;
    }
    struct wl_resource* keyboard =
        wl_resource_create(client, &zwp_virtual_keyboard_v1_interface, wl_resource_get_version(resource), id);
    if (!keyboard)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(keyboard, &keyboard_implementation, NULL, NULL);
}

static const struct zwp_virtual_keyboard_manager_v1_interface keyboard_manager_implementation = {
    .create_virtual_keyboard = manager_create_virtual_keyboard,
};

static void bind_keyboard_manager(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource =
        wl_resource_create(client, &zwp_virtual_keyboard_manager_v1_interface, (int)version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &keyboard_manager_implementation, data, NULL);
}

int comp_input_method_init(struct comp_server* server)
{
    return wl_global_create(server->display, &zwp_input_method_manager_v2_interface, 1, server, bind_manager)
                   && wl_global_create(
                       server->display,
                       &zwp_virtual_keyboard_manager_v1_interface,
                       1,
                       server,
                       bind_keyboard_manager
                   )
               ? 0
               : -1;
}
