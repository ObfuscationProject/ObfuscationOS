/*
 * okgui text input: the application's side of the input method
 * (zwp_text_input_v3, docs/plans/DESKTOP_CONTRACT.md). The application's
 * text_state handler names the field that takes text; this file enables the
 * text input for it, keeps its surrounding text and caret up to date, and
 * hands the engine's edits to the text_edit handler, one per `done`.
 *
 * A new `field` number starts over: the engine drops what it was composing.
 */
#include "textinput.h"

#include "text-input-unstable-v3-client-protocol.h"

#include <stdlib.h>
#include <string.h>

/* Bytes of context on each side of the caret or selection, and the longest
 * selection told (a message holds 4000 bytes of text). */
#define CONTEXT 256u
#define SELECTION 1024u

struct told
{
    unsigned field;
    uint32_t text;
    int32_t cursor, anchor;
    int x, y, width, height;
};

struct gui_text_input
{
    struct zwp_text_input_manager_v3* manager;
    struct zwp_text_input_v3* proxy;
    int (*state)(void* user, gui_text_state* out);
    void (*edit)(void* user, const gui_text_edit* edit);
    void* user;
    int entered, enabled;
    uint32_t commits, enabled_at; /* commits sent; their count at the last enable */
    struct told told;
    /* the edit being received, applied at `done` */
    char *commit, *preedit;
    int32_t begin, end;
    uint32_t before, after;
    int refused;   /* a part of it was lost */
    int composing; /* the application shows a preedit */
};

static void clear(struct gui_text_input* input)
{
    free(input->commit);
    free(input->preedit);
    input->commit = input->preedit = NULL;
    input->begin = input->end = 0;
    input->before = input->after = 0;
    input->refused = 0;
}

static void apply(struct gui_text_input* input)
{
    if (input->refused)
    {
        /* Not the deletion without the text that was to replace it. */
        clear(input);
        input->refused = 1;
    }
    gui_text_edit edit = {
        .commit = input->commit ? input->commit : "",
        .preedit = input->preedit ? input->preedit : "",
        .begin = input->begin,
        .end = input->end,
        .before = input->before,
        .after = input->after,
        .refused = input->refused
    };
    edit.commit_length = strlen(edit.commit);
    edit.preedit_length = strlen(edit.preedit);
    if (edit.commit_length || edit.preedit_length || edit.before || edit.after || edit.refused || input->composing)
    {
        input->composing = edit.preedit_length != 0;
        input->edit(input->user, &edit);
    }
    clear(input);
}

static void text_enter(void* data, struct zwp_text_input_v3* proxy, struct wl_surface* surface)
{
    (void)proxy, (void)surface;
    ((struct gui_text_input*)data)->entered = 1;
}

static void text_leave(void* data, struct zwp_text_input_v3* proxy, struct wl_surface* surface)
{
    (void)proxy, (void)surface;
    struct gui_text_input* input = data;
    input->entered = input->enabled = 0;
    clear(input);
    apply(input); /* the preedit goes with the engine */
}

static void replace(struct gui_text_input* input, char** field, const char* text)
{
    free(*field);
    *field = text ? strdup(text) : NULL;
    input->refused |= text && !*field;
}

static void text_preedit(void* data, struct zwp_text_input_v3* proxy, const char* text, int32_t begin, int32_t end)
{
    (void)proxy;
    struct gui_text_input* input = data;
    replace(input, &input->preedit, text);
    input->begin = begin;
    input->end = end;
}

static void text_commit(void* data, struct zwp_text_input_v3* proxy, const char* text)
{
    (void)proxy;
    struct gui_text_input* input = data;
    replace(input, &input->commit, text);
}

static void text_delete(void* data, struct zwp_text_input_v3* proxy, uint32_t before, uint32_t after)
{
    (void)proxy;
    struct gui_text_input* input = data;
    input->before = before;
    input->after = after;
}

static void text_done(void* data, struct zwp_text_input_v3* proxy, uint32_t serial)
{
    (void)proxy;
    struct gui_text_input* input = data;
    if (input->enabled && (int32_t)(serial - input->enabled_at) >= 0)
    {
        apply(input);
    }
    else
    {
        clear(input); /* meant for the field before this one */
    }
}

static const struct zwp_text_input_v3_listener listener = {
    .enter = text_enter,
    .leave = text_leave,
    .preedit_string = text_preedit,
    .commit_string = text_commit,
    .delete_surrounding_text = text_delete,
    .done = text_done
};

struct gui_text_input* gui_text_input_new(
    int (*state)(void* user, gui_text_state* out),
    void (*edit)(void* user, const gui_text_edit* edit),
    void* user
)
{
    struct gui_text_input* input = calloc(1, sizeof(*input));
    if (input)
    {
        input->state = state;
        input->edit = edit;
        input->user = user;
    }
    return input;
}

int gui_text_input_bind(
    struct gui_text_input* input,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface
)
{
    if (strcmp(interface, zwp_text_input_manager_v3_interface.name))
    {
        return 0;
    }
    if (input->state && input->edit && !input->manager)
    {
        input->manager = wl_registry_bind(registry, name, &zwp_text_input_manager_v3_interface, 1);
    }
    return 1;
}

void gui_text_input_seat(struct gui_text_input* input, struct wl_seat* seat)
{
    if (!input->manager)
    {
        return;
    }
    input->proxy = zwp_text_input_manager_v3_get_text_input(input->manager, seat);
    zwp_text_input_v3_add_listener(input->proxy, &listener, input);
}

/* The start of the character `offset` is in. */
static size_t character(const char* text, size_t offset)
{
    while (offset && ((unsigned char)text[offset] & 0xc0u) == 0x80u)
    {
        --offset;
    }
    return offset;
}

/* The part of the text around the caret and the selection, malloc'd, or NULL
 * when there is none to tell. */
static char* surrounding(const gui_text_state* state, int32_t* cursor, int32_t* anchor)
{
    if (!state->text)
    {
        return NULL;
    }
    size_t mark = state->mark, from = mark < state->caret ? mark : state->caret;
    size_t to = mark < state->caret ? state->caret : mark;
    if (to - from > SELECTION)
    {
        from = to = mark = state->caret;
    }
    from = character(state->text, from > CONTEXT ? from - CONTEXT : 0);
    to = state->length - to > CONTEXT ? character(state->text, to + CONTEXT) : state->length;
    if (memchr(state->text + from, 0, to - from))
    {
        return NULL; /* no Wayland string */
    }
    char* part = malloc(to - from + 1);
    if (!part)
    {
        return NULL;
    }
    memcpy(part, state->text + from, to - from);
    part[to - from] = 0;
    *cursor = (int32_t)(state->caret - from);
    *anchor = (int32_t)(mark - from);
    return part;
}

void gui_text_input_sync(struct gui_text_input* input)
{
    if (!input->proxy || !input->entered)
    {
        return;
    }
    gui_text_state state = {0};
    if (!input->state(input->user, &state) || state.terminal)
    {
        if (input->enabled)
        {
            zwp_text_input_v3_disable(input->proxy);
            zwp_text_input_v3_commit(input->proxy);
            ++input->commits;
            input->enabled = 0;
            input->composing = 0; /* the field that showed it is not the focus any more */
        }
        return;
    }
    struct told now;
    memset(&now, 0, sizeof(now)); /* compared as bytes */
    now.field = state.field;
    now.x = state.x, now.y = state.y, now.width = state.width, now.height = state.height;
    char* text = surrounding(&state, &now.cursor, &now.anchor);
    if (text)
    {
        now.text = gui_fnv1a(text, strlen(text));
    }
    const int enable = !input->enabled || state.field != input->told.field;
    if (enable || memcmp(&now, &input->told, sizeof(now)))
    {
        if (enable)
        {
            zwp_text_input_v3_enable(input->proxy);
            zwp_text_input_v3_set_content_type(
                input->proxy,
                ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE,
                state.terminal ? ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_TERMINAL : ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL
            );
            input->composing = 0;
        }
        if (text)
        {
            zwp_text_input_v3_set_surrounding_text(input->proxy, text, now.cursor, now.anchor);
        }
        zwp_text_input_v3_set_cursor_rectangle(input->proxy, now.x, now.y, now.width, now.height);
        zwp_text_input_v3_commit(input->proxy);
        ++input->commits;
        if (enable)
        {
            input->enabled_at = input->commits;
        }
        input->enabled = 1;
        input->told = now;
    }
    free(text);
}

void gui_text_input_free(struct gui_text_input* input)
{
    if (!input)
    {
        return;
    }
    clear(input);
    if (input->proxy)
    {
        zwp_text_input_v3_destroy(input->proxy);
    }
    if (input->manager)
    {
        zwp_text_input_manager_v3_destroy(input->manager);
    }
    free(input);
}
