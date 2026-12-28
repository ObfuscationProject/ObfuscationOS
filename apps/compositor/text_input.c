/*
 * zwp_text_input_manager_v3 (version 1): the applications' side of the input
 * method (docs/plans/DESKTOP_CONTRACT.md, "Input method").
 *
 * The text-input focus is the keyboard focus: enter and leave follow it. An
 * application enables a text input for a text field and commits its state
 * (surrounding text, content type, caret); the engine's edits come back as
 * preedit, commit and delete events closed by done. A password field (its
 * purpose or hints) never becomes active, whatever the application asks for.
 *
 * Markers carry sizes, never text:
 *   OK_COMPOSITOR text_input=enter|leave surface=S
 *   OK_COMPOSITOR text_input=active|inactive surface=S
 *   OK_COMPOSITOR text_input=refused surface=S purpose=P hint=0xH
 */
#define _GNU_SOURCE
#include "text_input.h"

#include "text-input-unstable-v3-server-protocol.h"

#include <stdlib.h>
#include <string.h>

#define SECRET_HINTS (ZWP_TEXT_INPUT_V3_CONTENT_HINT_HIDDEN_TEXT | ZWP_TEXT_INPUT_V3_CONTENT_HINT_SENSITIVE_DATA)

static void state_clear(struct comp_text_state* state)
{
    free(state->surrounding);
    memset(state, 0, sizeof(*state));
}

static void pending_clear(struct comp_text_input* input)
{
    state_clear(&input->pending);
    input->pending_enable = input->pending_disable = 0;
    input->pending_surrounding = input->pending_content = input->pending_rect = 0;
}

static int secret(const struct comp_text_input* input)
{
    return input->current.purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD
           || input->current.purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PIN || (input->current.hint & SECRET_HINTS);
}

struct comp_text_input* comp_text_input_active(struct comp_session* session)
{
    struct comp_text_input* input;
    if (!session || session->kind == COMP_SESSION_GREETER)
    {
        return NULL;
    }
    wl_list_for_each(input, &session->text_inputs, link)
    {
        if (input->surface && input->enabled && !secret(input))
        {
            return input;
        }
    }
    return NULL;
}

/* The state of `input` changed from `was` (it was the active one). */
static void changed(struct comp_text_input* input, int was, int restarted)
{
    struct comp_session* session = input->session;
    struct comp_text_input* active = comp_text_input_active(session);
    if (active != input && !was)
    {
        return;
    }
    if ((active == input) != was)
    {
        comp_trace(
            "OK_COMPOSITOR text_input=%s surface=%u\n",
            active == input ? "active" : "inactive",
            input->surface ? input->surface->id : 0
        );
    }
    comp_input_method_update(session, active, restarted || !was);
}

static void leave(struct comp_text_input* input)
{
    const int was = comp_text_input_active(input->session) == input;
    struct comp_surface* surface = input->surface;
    if (!surface)
    {
        return;
    }
    if (!surface->destroying)
    {
        zwp_text_input_v3_send_leave(input->resource, surface->resource);
    }
    comp_trace("OK_COMPOSITOR text_input=leave surface=%u\n", surface->id);
    input->enabled = 0;
    state_clear(&input->current);
    pending_clear(input);
    if (was)
    {
        changed(input, 1, 0);
    }
    input->surface = NULL;
}

static void enter(struct comp_text_input* input, struct comp_surface* surface)
{
    input->surface = surface;
    zwp_text_input_v3_send_enter(input->resource, surface->resource);
    comp_trace("OK_COMPOSITOR text_input=enter surface=%u\n", surface->id);
}

void comp_text_input_focus(struct comp_server* server, struct comp_surface* surface)
{
    struct comp_session* session;
    struct comp_text_input* input;
    wl_list_for_each(session, &server->sessions, link)
    {
        wl_list_for_each(input, &session->text_inputs, link)
        {
            if (input->surface != surface)
            {
                leave(input);
            }
        }
    }
    if (!surface || !surface->session || surface->session->kind == COMP_SESSION_GREETER)
    {
        return;
    }
    wl_list_for_each(input, &surface->session->text_inputs, link)
    {
        if (!input->surface && wl_resource_get_client(input->resource) == wl_resource_get_client(surface->resource))
        {
            enter(input, surface);
        }
    }
}

void comp_text_input_send(struct comp_text_input* input, const struct comp_text_edit* edit)
{
    zwp_text_input_v3_send_preedit_string(
        input->resource,
        edit->preedit ? edit->preedit : "",
        edit->cursor_begin,
        edit->cursor_end
    );
    if (edit->commit && edit->commit[0])
    {
        zwp_text_input_v3_send_commit_string(input->resource, edit->commit);
    }
    if (edit->before || edit->after)
    {
        zwp_text_input_v3_send_delete_surrounding_text(input->resource, edit->before, edit->after);
    }
    zwp_text_input_v3_send_done(input->resource, input->commits);
}

/* zwp_text_input_v3 */

static struct comp_text_input* from_resource(struct wl_resource* resource)
{
    return wl_resource_get_user_data(resource);
}

static void text_input_destroy(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void text_input_enable(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_text_input* input = from_resource(resource);
    pending_clear(input);
    input->pending_enable = 1;
}

static void text_input_disable(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_text_input* input = from_resource(resource);
    pending_clear(input);
    input->pending_disable = 1;
}

/* A byte offset on a character boundary of `text`. */
static int boundary(const char* text, size_t length, int32_t offset)
{
    return offset >= 0 && (size_t)offset <= length && ((unsigned char)text[offset] & 0xc0u) != 0x80u;
}

static void text_input_set_surrounding_text(
    struct wl_client* client,
    struct wl_resource* resource,
    const char* text,
    int32_t cursor,
    int32_t anchor
)
{
    struct comp_text_input* input = from_resource(resource);
    size_t length = strlen(text);
    if (!boundary(text, length, cursor) || !boundary(text, length, anchor))
    {
        return; /* the protocol names no error for it: the state is not told */
    }
    char* copy = strdup(text);
    if (!copy)
    {
        wl_client_post_no_memory(client);
        return;
    }
    free(input->pending.surrounding);
    input->pending.surrounding = copy;
    input->pending.cursor = cursor;
    input->pending.anchor = anchor;
    input->pending_surrounding = 1;
}

static void text_input_set_text_change_cause(struct wl_client* client, struct wl_resource* resource, uint32_t cause)
{
    (void)client;
    from_resource(resource)->pending.cause = cause;
}

static void text_input_set_content_type(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t hint,
    uint32_t purpose
)
{
    (void)client;
    struct comp_text_input* input = from_resource(resource);
    input->pending.hint = hint;
    input->pending.purpose = purpose;
    input->pending_content = 1;
}

static void text_input_set_cursor_rectangle(
    struct wl_client* client,
    struct wl_resource* resource,
    int32_t x,
    int32_t y,
    int32_t width,
    int32_t height
)
{
    (void)client;
    struct comp_text_input* input = from_resource(resource);
    const int32_t rect[4] = {x, y, width, height};
    memcpy(input->pending.rect, rect, sizeof(rect));
    input->pending_rect = 1;
}

static void text_input_commit(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    struct comp_text_input* input = from_resource(resource);
    ++input->commits;
    if (!input->surface)
    { /* no focus: requests are ignored until enter */
        pending_clear(input);
        return;
    }
    const int was = comp_text_input_active(input->session) == input;
    int restarted = 0;
    if (input->pending_disable)
    {
        input->enabled = 0;
        state_clear(&input->current);
    }
    else if (input->pending_enable)
    {
        struct comp_text_input* active = comp_text_input_active(input->session);
        if (active && active != input)
        { /* one per seat: ignored */
            pending_clear(input);
            return;
        }
        state_clear(&input->current);
        input->enabled = 1;
        restarted = 1;
    }
    if (input->enabled)
    {
        struct comp_text_state *current = &input->current, *pending = &input->pending;
        if (input->pending_surrounding)
        {
            free(current->surrounding);
            current->surrounding = pending->surrounding;
            pending->surrounding = NULL;
            current->cursor = pending->cursor;
            current->anchor = pending->anchor;
        }
        current->cause = pending->cause;
        if (input->pending_content)
        {
            current->hint = pending->hint;
            current->purpose = pending->purpose;
        }
        if (input->pending_rect)
        {
            memcpy(current->rect, pending->rect, sizeof(current->rect));
            current->rect_known = 1;
        }
        if (restarted && secret(input))
        {
            comp_log(
                "OK_COMPOSITOR text_input=refused surface=%u purpose=%u hint=0x%x\n",
                input->surface->id,
                current->purpose,
                current->hint
            );
        }
    }
    pending_clear(input);
    changed(input, was, restarted);
}

static const struct zwp_text_input_v3_interface text_input_implementation = {
    .destroy = text_input_destroy,
    .enable = text_input_enable,
    .disable = text_input_disable,
    .set_surrounding_text = text_input_set_surrounding_text,
    .set_text_change_cause = text_input_set_text_change_cause,
    .set_content_type = text_input_set_content_type,
    .set_cursor_rectangle = text_input_set_cursor_rectangle,
    .commit = text_input_commit,
};

static void text_input_resource_destroyed(struct wl_resource* resource)
{
    struct comp_text_input* input = from_resource(resource);
    if (input->surface && input->enabled)
    {
        const int was = comp_text_input_active(input->session) == input;
        input->enabled = 0;
        changed(input, was, 0);
    }
    state_clear(&input->current);
    pending_clear(input);
    wl_list_remove(&input->link);
    free(input);
}

/* zwp_text_input_manager_v3 */

static void manager_get_text_input(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t id,
    struct wl_resource* seat
)
{
    (void)seat;
    struct comp_server* server = wl_resource_get_user_data(resource);
    struct comp_session* session = comp_session_of(client);
    struct comp_text_input* input = calloc(1, sizeof(*input));
    if (!input || !session
        || !(
            input->resource =
                wl_resource_create(client, &zwp_text_input_v3_interface, wl_resource_get_version(resource), id)
        ))
    {
        free(input);
        wl_client_post_no_memory(client);
        return;
    }
    input->session = session;
    wl_resource_set_implementation(input->resource, &text_input_implementation, input, text_input_resource_destroyed);
    wl_list_insert(session->text_inputs.prev, &input->link);
    struct comp_surface* focus = server->seat.keyboard_focus;
    if (focus && session->kind != COMP_SESSION_GREETER && wl_resource_get_client(focus->resource) == client)
    {
        enter(input, focus);
    }
}

static const struct zwp_text_input_manager_v3_interface manager_implementation = {
    .destroy = text_input_destroy,
    .get_text_input = manager_get_text_input,
};

static void bind_manager(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &zwp_text_input_manager_v3_interface, (int)version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    data = comp_session_of(client)->server;
#endif
    wl_resource_set_implementation(resource, &manager_implementation, data, NULL);
}

int comp_text_input_init(struct comp_server* server)
{
    return wl_global_create(server->display, &zwp_text_input_manager_v3_interface, 1, server, bind_manager) ? 0 : -1;
}
