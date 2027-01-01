/* A socket proposal is tentative until its ordered window decision. */
#include "textinput.h"
#include "textinput_protocol.h"

#include <errno.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

struct gui_text_input
{
    int (*state)(void*, gui_text_state*);
    void (*edit)(void*, const gui_text_edit*);
    void* user;
    gui_ui* ui;
    const gui_text_recipient* recipient;
    int windows, socket, focused;
    uint32_t window;
    pid_t peer;
    const void* owner;
    unsigned local;
    int64_t retry;
    struct ti_tag tag;
    struct ok_window_rectangle caret;
    struct ti_reply proposal;
    size_t used;
    uint32_t pending, dispatch, pressed[768];
    int rejected, composing, ended;
};

struct gui_text_input* gui_text_input_new(
    int (*state)(void*, gui_text_state*),
    void (*edit)(void*, const gui_text_edit*),
    void* user
)
{
    struct gui_text_input* input = calloc(1, sizeof(*input));
    if (input)
    {
        input->state = state;
        input->edit = edit;
        input->user = user;
        input->socket = input->windows = -1;
    }
    return input;
}

void gui_text_input_attach(struct gui_text_input* input, int windows, uint32_t window, gui_ui* ui)
{
    input->windows = windows;
    input->window = window;
    input->ui = ui;
}

void gui_text_input_recipient(struct gui_text_input* input, const gui_text_recipient* recipient)
{
    if (recipient && recipient->begin && recipient->reserve && recipient->cancel)
    {
        input->recipient = recipient;
    }
}

int gui_text_input_fd(const struct gui_text_input* input)
{
    return input->socket;
}

static const void* target(struct gui_text_input* input)
{
    gui_ui* ui = input->ui;
    /* A focused widget takes the place of the terminal's PTY field. */
    if (input->focused && input->recipient && (!ui || !gui_focused(ui)) && input->state && input->edit)
    {
        gui_text_state state = {0};
        if (!input->state(input->user, &state) || !state.terminal)
        {
            return NULL;
        }
        if (!input->owner)
        {
            /* The program changed since the last refusal. Ask again soon. */
            int64_t now = state.field != input->local ? ti_now() : -1;
            if (now >= 0 && input->retry > now + 50)
            {
                input->retry = now + 50;
            }
            input->local = state.field;
        }
        return state.field == input->local ? input->recipient : NULL;
    }
    if (!input->focused || !ui || ui->drag >= 0 || ui->menu_open >= 0 || !input->state || !input->edit)
    {
        return NULL;
    }
    gui_widget* w = gui_focused(ui);
    return w && w->visible && !w->disabled
                   && (w->kind == GUI_ENTRY || (w->kind == GUI_SCROLL && w->content_text_state && w->content_text_edit))
               ? w
               : NULL;
}

static int same(struct gui_text_input* input)
{
    return input->owner && target(input) == input->owner
           && (input->owner == input->recipient || input->ui->text_field == input->local);
}

static int current(struct gui_text_input* input)
{
    return ti_current(input->windows, input->window, input->tag.field, input->peer);
}

static gui_text_edit edit_of(const struct ti_reply* r)
{
    gui_text_edit edit = {
        .prepared = 1,
        .commit = r->commit,
        .commit_length = strlen(r->commit),
        .preedit = r->preedit,
        .preedit_length = strlen(r->preedit)
    };
    edit.begin = edit.end = (int)edit.preedit_length;
    return edit;
}

static int apply(struct gui_text_input* input)
{
    gui_text_edit edit = edit_of(&input->proposal);
    if (input->composing || edit.commit_length || edit.preedit_length)
    {
        input->composing = edit.preedit_length != 0;
        int applied = 0;
        edit.applied = &applied;
        input->edit(input->user, &edit);
        return applied;
    }
    return 1;
}

static void disconnect(struct gui_text_input* input)
{
    if (input->socket >= 0)
    {
        close(input->socket);
        input->socket = -1;
    }
}

static void cancel(struct gui_text_input* input)
{
    if (input->recipient && input->owner == input->recipient)
    {
        input->recipient->cancel(input->user);
    }
    else if (input->ui)
    {
        gui_ui_text_cancel(input->ui);
    }
}

static void retire(struct gui_text_input* input)
{
    cancel(input);
    if (input->tag.field)
    {
        ti_end(input->windows, input->window, input->tag.field);
        input->tag.field = 0;
    }
    disconnect(input);
    input->used = input->dispatch = input->pending = 0;
    input->proposal = (struct ti_reply){0};
    if (input->composing && same(input))
    {
        apply(input);
    }
    else if (input->composing && input->owner != input->recipient && input->ui && input->ui->text_field == input->local)
    {
        gui_ui_text_reset(input->ui);
    }
    input->composing = input->ended = 0;
    input->owner = NULL;
}

/* The kernel ends a field when the terminal's modes or foreground program
 * change, and the engine then hangs up. That is no failure of the engine. */
static int64_t next_try(int ended)
{
    return ti_now() + (ended ? 50 : 1000);
}

static uint32_t edge(int value)
{
    return value < 0 ? 0 : (uint32_t)value > OK_WINDOW_MAX_EDGE ? OK_WINDOW_MAX_EDGE : (uint32_t)value;
}

static int geometry(struct gui_text_input* input, gui_text_state* state)
{
    if (!same(input) || !input->state(input->user, state) || state->field != input->local)
    {
        return 0;
    }
    struct ok_window_rectangle caret = {edge(state->x), edge(state->y), edge(state->width), edge(state->height)};
    if (caret.width > OK_WINDOW_MAX_EDGE - caret.x)
    {
        caret.width = OK_WINDOW_MAX_EDGE - caret.x;
    }
    if (caret.height > OK_WINDOW_MAX_EDGE - caret.y)
    {
        caret.height = OK_WINDOW_MAX_EDGE - caret.y;
    }
    if (memcmp(&input->caret, &caret, sizeof(caret)))
    {
        if (!ti_update(input->windows, input->window, input->tag.field, caret))
        {
            return 0;
        }
        input->caret = caret;
    }
    return 1;
}

static int send_packet(struct gui_text_input* input, uint32_t kind, uint32_t serial)
{
    if (input->socket < 0 || !same(input) || !current(input) || input->tag.sequence == UINT32_MAX)
    {
        return 0;
    }
    struct ti_request packet = {0};
    if (kind == TI_REFRESH || kind == TI_CONTEXT_READY || kind == TI_POINTER_ACCEPTED || kind == TI_POINTER_REJECTED)
    {
        gui_text_state state = {0};
        if (!geometry(input, &state))
        {
            return 0;
        }
        ti_context(&packet, &state);
    }
    input->tag.kind = kind;
    input->tag.serial = serial;
    ++input->tag.sequence;
    packet.tag = input->tag;
    return current(input) && ti_send(input->socket, &packet, sizeof(packet));
}

static void start(struct gui_text_input* input, const void* owner)
{
    int64_t now = ti_now();
    if (now < 0 || now < input->retry)
    {
        return;
    }
    if (input->socket < 0)
    {
        input->socket = ti_socket(0);
        input->owner = owner;
        if (owner != input->recipient)
        {
            input->local = input->ui->text_field;
        }
    }
    /* A stopped listener can still complete connect. Stay direct until it answers. */
    char ready;
    ssize_t count = input->socket < 0 ? 0 : read(input->socket, &ready, 1);
    if (count < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return;
    }
    if (count == 1 && ready == 'R' && ti_peer(input->socket, &input->peer))
    {
        input->tag = (struct ti_tag){
            .version = TI_VERSION,
            .window = input->window,
            .size = sizeof(struct ti_request),
            .field = owner == input->recipient ? input->recipient->begin(input->user, input->windows, input->window)
                                               : ti_begin(input->windows, input->window)
        };
        if (input->tag.field)
        {
            input->caret = (struct ok_window_rectangle){0};
            if (send_packet(input, TI_CONTEXT_READY, 0))
            {
                return;
            }
        }
        else if (errno == EBUSY)
        {
            input->retry = now + 50;
            disconnect(input);
            return;
        }
    }
    int ended = input->tag.field && !current(input);
    retire(input);
    input->retry = next_try(ended);
}

static int receive(struct gui_text_input* input)
{
    struct ti_reply* r = &input->proposal;
    if (input->pending)
    {
        /* Never overwrite an acknowledged edit on EOF or a second packet. */
        char extra;
        ssize_t count = read(input->socket, &extra, 1);
        return count < 0 && (errno == EAGAIN || errno == EINTR);
    }
    if (!ti_read(input->socket, r, sizeof(*r), &input->used))
    {
        return 0;
    }
    if (input->used < sizeof(*r))
    {
        return 1;
    }
    input->used = 0;
    /* A repeat can cross a proposal based on the preceding context. */
    if (input->tag.kind == TI_REFRESH && r->tag.kind == TI_PROPOSAL && r->tag.sequence < input->tag.sequence)
    {
        struct ti_tag old = input->tag;
        old.sequence = r->tag.sequence;
        return old.sequence && ti_reply_valid(r, &old);
    }
    if (!ti_reply_valid(r, &input->tag) || !same(input) || !current(input))
    {
        return 0;
    }
    gui_text_edit edit = edit_of(r);
    input->rejected = input->owner == input->recipient ? !input->recipient->reserve(input->user, &edit)
                                                       : !gui_ui_text_reserve(input->ui, &edit);
    if (r->tag.kind == TI_POINTER)
    {
        if (!current(input))
        {
            return 0;
        }
        int accepted = !input->rejected && apply(input);
        return send_packet(input, accepted ? TI_POINTER_ACCEPTED : TI_POINTER_REJECTED, r->tag.serial);
    }
    if (!send_packet(input, input->rejected ? TI_REJECTED : TI_STAGED, r->tag.serial))
    {
        return 0;
    }
    input->pending = r->tag.serial;
    return 1;
}

int gui_text_input_can_repeat(struct gui_text_input* input)
{
    if (input && input->tag.field)
    {
        return !input->pending && !input->dispatch && !input->used && !input->composing && same(input)
               && current(input);
    }
    return 1;
}

void gui_text_input_repeated(struct gui_text_input* input)
{
    if (input && input->tag.field && !send_packet(input, TI_REFRESH, 0))
    {
        disconnect(input);
        input->retry = ti_now() + 1000;
    }
}

int gui_text_input_timeout(struct gui_text_input* input)
{
    if (input && input->socket < 0 && !input->tag.field && target(input))
    {
        int64_t now = ti_now();
        if (now >= 0)
        {
            return input->retry > now ? (int)(input->retry - now) : 0;
        }
    }
    return -1;
}

void gui_text_input_sync(struct gui_text_input* input)
{
    const void* owner = target(input);
    if (input->owner && !same(input))
    {
        retire(input);
    }
    if (!input->tag.field)
    {
        if (owner)
        {
            start(input, owner);
        }
        return;
    }
    if (input->socket < 0)
    {
        return;
    }
    if (!receive(input))
    {
        /* The kernel may have queued the decision before the peer died. */
        disconnect(input);
        /* A retired field can still have recovered keys ahead of its reset. */
        int ended = !current(input);
        if (!input->pending && !ended)
        {
            retire(input);
        }
        input->ended = ended;
        input->retry = next_try(ended);
        return;
    }
    gui_text_state state = {0};
    if (!input->pending && !current(input))
    {
        /* The engine may still have the stream open. Stop reading it, but
         * retain the field for recovered keys ahead of the ordered reset. */
        disconnect(input);
        input->ended = 1;
    }
    else if (!input->pending && !geometry(input, &state))
    {
        retire(input);
    }
}

void gui_text_input_finish(struct gui_text_input* input)
{
    retire(input);
}

int gui_text_input_event(struct gui_text_input* input, const ti_event* event)
{
    if (event->type == OK_WINDOW_EVENT_TEXT_FIELD || event->type == OK_WINDOW_EVENT_SYNC_LOST
        || event->type == OK_WINDOW_EVENT_DESKTOP_ENDED)
    {
        if (event->type == OK_WINDOW_EVENT_TEXT_FIELD)
        {
            if (input->tag.field && !event->field)
            {
                if (input->socket < 0)
                {
                    input->retry = next_try(input->ended);
                }
                retire(input);
            }
            return 1;
        }
        retire(input);
        memset(input->pressed, 0, sizeof(input->pressed));
        input->focused = event->type == OK_WINDOW_EVENT_SYNC_LOST && event->window == input->window;
    }
    if (event->window != input->window)
    {
        return 0;
    }
    if (event->type == OK_WINDOW_EVENT_FOCUS)
    {
        retire(input);
        input->focused = !!event->values[0];
        input->retry = 0;
    }
    if (event->type == OK_WINDOW_EVENT_BUTTON || event->type == OK_WINDOW_EVENT_WHEEL
        || event->type == OK_WINDOW_EVENT_CLOSE)
    {
        retire(input);
        input->retry = 0;
    }
    int consumed = event->type == OK_WINDOW_EVENT_KEY_CONSUMED;
    if (event->type != OK_WINDOW_EVENT_KEY && !consumed)
    {
        return 0;
    }
    uint32_t code = event->values[0];
    if (!consumed && !event->values[1])
    {
        if (code >= 768 || input->pressed[code] != event->serial)
        {
            return 1;
        }
        input->pressed[code] = 0;
        return 0;
    }
    if (event->field)
    {
        if (input->tag.field != event->field || !same(input))
        {
            return 1;
        }
        if (event->values[2])
        {
            if (!consumed && !input->pending && event->values[2] == OK_WINDOW_KEY_FORWARD)
            {
                /* A plain pass needs no socket proposal. */
                input->dispatch = event->serial;
                if (code < 768)
                {
                    input->pressed[code] = event->serial;
                }
                return 0;
            }
            if ((uint32_t)event->values[2] != (consumed ? OK_WINDOW_KEY_CONSUME : OK_WINDOW_KEY_FORWARD)
                || input->pending != event->serial || !event->serial
                || (consumed && !input->rejected && !input->proposal.taken))
            {
                retire(input);
                return 1;
            }
            if (!consumed && input->proposal.taken && !input->rejected)
            {
                /* Failure before STAGED reached the engine can turn a consume into a pass. */
                disconnect(input);
                input->rejected = 1;
            }
            if (input->rejected)
            {
                cancel(input);
                input->proposal = (struct ti_reply){0};
            }
            input->pending = 0;
            input->dispatch = event->serial;
            if (!(consumed && input->rejected) && (!apply(input) || !same(input)))
            {
                retire(input);
                return 1;
            }
        }
        else
        {
            input->pending = 0;
            cancel(input);
            disconnect(input);
            input->proposal = (struct ti_reply){0};
            apply(input);
            input->ended = !current(input);
            input->retry = next_try(input->ended);
        }
    }
    else if (code == 15)
    {
        retire(input);
        input->retry = 0;
    }
    if (!consumed && code < 768)
    {
        input->pressed[code] = event->serial;
    }
    return consumed;
}

void gui_text_input_dispatched(struct gui_text_input* input)
{
    if (!input->tag.field)
    {
        return;
    }
    if (!same(input))
    {
        retire(input);
        return;
    }
    uint32_t serial = input->dispatch;
    if (serial)
    {
        input->dispatch = 0;
        if (!current(input))
        {
            return;
        }
        if (!send_packet(input, TI_CONTEXT_READY, serial)
            || !ti_return(input->windows, input->tag.field, serial, OK_WINDOW_KEY_DISPATCHED))
        {
            retire(input);
        }
    }
}

void gui_text_input_free(struct gui_text_input* input)
{
    if (input)
    {
        gui_text_input_finish(input);
        free(input);
    }
}
