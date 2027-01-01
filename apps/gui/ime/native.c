/* A connection has one field. Only the window service can certify it. */
#include "ime_native.h"

#include <string.h>

_Static_assert(IME_PAGE == TI_ROWS && IME_INPUT == TI_LETTERS, "pinyin limits");
_Static_assert(IME_TEXT <= TI_CANDIDATE && IME_COMMIT <= sizeof(((struct ti_reply*)0)->commit), "pinyin strings");

static void fill_page(ime_engine* engine, struct ti_reply* reply)
{
    reply->chinese = engine->chinese;
    ime_engine_preedit(engine, reply->preedit, sizeof(reply->preedit));
    int first = engine->selected / IME_PAGE * IME_PAGE;
    int count = ime_engine_candidates(engine) - first;
    reply->selected = (uint32_t)(engine->selected - first);
    reply->rows = (uint32_t)(count > IME_PAGE ? IME_PAGE : count);
    for (unsigned i = 0; i < reply->rows; ++i)
    {
        ime_engine_candidate(engine, first + (int)i, reply->candidates[i]);
    }
}

void ime_answer(ime_engine* engine, const struct ti_request* r, gui_key key, struct ti_reply* reply)
{
    memset(reply, 0, sizeof(*reply));
    reply->tag = r->tag;
    reply->tag.kind = TI_PROPOSAL;
    reply->tag.size = sizeof(*reply);
    if (!r->terminal && !ime_engine_composing(engine))
    {
        uint32_t start = r->caret < r->mark ? r->caret : r->mark;
        char before = start ? r->text[start - 1] : 0;
        engine->digit_before = before >= '0' && before <= '9';
    }
    int row = key.utf8[0] - '1';
    int page = engine->selected / IME_PAGE * IME_PAGE;
    if (engine->length == IME_INPUT && key.sym == GUI_KEY_CHAR
        && ((key.utf8[0] >= 'a' && key.utf8[0] <= 'z') || key.utf8[0] == '\''))
    {
        ime_engine_commit_letters(engine, reply->commit);
        /* A separator at the limit has no following syllable. Pass it through. */
        if (key.utf8[0] != '\'')
        {
            char unused[IME_COMMIT];
            reply->taken = ime_engine_key(engine, &key, unused);
        }
    }
    else if (
        ime_engine_composing(engine)
        && (gui_edit_command(&key) != GUI_EDIT_NONE || (key.sym >= GUI_KEY_F1 && key.sym <= GUI_KEY_F12)
            || (key.mods & GUI_MOD_SHIFT && (key.sym == GUI_KEY_PAGE_UP || key.sym == GUI_KEY_PAGE_DOWN)))
    )
    {
        ime_engine_commit_letters(engine, reply->commit);
    }
    else if (
        ime_engine_composing(engine) && key.sym == GUI_KEY_CHAR && key.utf8[0] >= '0' && key.utf8[0] <= '9'
        && (row < 0 || row >= IME_PAGE || page + row >= ime_engine_candidates(engine))
    )
    {
        /* An unassigned digit is ordinary typing. Finish the spelling first. */
        ime_engine_commit_letters(engine, reply->commit);
        engine->digit_before = 1;
    }
    else
    {
        reply->taken = ime_engine_key(engine, &key, reply->commit);
    }
    fill_page(engine, reply);
}

/* Search scratch can be shared. The candidate list and learned words cannot. */
static ime_engine* prepare(struct ime_service* s)
{
    s->trial = s->engine;
    s->trial.candidates = s->candidates;
    memcpy(s->candidates, s->engine.candidates, s->engine.count * sizeof(*s->candidates));
    s->learning = *s->engine.learn;
    s->learning.changed = 0;
    s->learning.scratch = s->entries;
    s->trial.learn = &s->learning;
    s->tentative = 1;
    return &s->trial;
}

static void confirm(struct ime_service* s)
{
    if (!s->tentative)
    {
        return;
    }
    s->tentative = 0;
    ime_learn* live = s->engine.learn;
    if (s->learning.changed)
    {
        if (!s->learning.count)
        {
            ime_learn_clear(live);
        }
        memcpy(live->entries, s->entries, s->learning.count * sizeof(*s->entries));
        live->changed = 1;
        live->count = s->learning.count;
        live->clock = s->learning.clock;
    }
    s->trial.learn = live;
    s->trial.candidates = s->engine.candidates;
    memcpy(s->trial.candidates, s->candidates, s->trial.count * sizeof(*s->candidates));
    s->engine = s->trial;
}

static void reset(struct ime_service* service)
{
#ifndef OK_IME_HEADLESS
    service->count = 0;
    ti_popup_close(&service->popup, service->windows);
#endif
    ime_engine_reset(&service->engine);
    service->engine.quote_open = service->engine.double_quote_open = 0;
    service->tentative = 0;
    service->owner = NULL;
    service->ready = service->waiting = service->claimed = 0;
    service->context = (struct ti_request){0};
    service->proposal = (struct ti_reply){0};
    service->key = (ti_event){0};
}

static int authorized(struct ime_service* s, struct ime_stream* stream)
{
    return ti_current(s->windows, s->window, s->active, stream->peer);
}

#ifndef OK_IME_HEADLESS
static void actions(struct ime_service* s)
{
    while (s->ready && s->owner && s->count)
    {
        struct ime_action action = s->actions[s->first];
        s->first = (s->first + 1) % OK_WINDOW_MAX_QUEUED;
        --s->count;
        if (action.field != s->active || action.generation != s->popup.generation
            || action.window != s->popup.live.window || s->popup.page.tag.field != s->active
            || !authorized(s, s->owner))
        {
            continue;
        }
        int choice = action.choice;
        ime_engine* trial = prepare(s);
        struct ti_reply* r = &s->proposal;
        *r = (struct ti_reply){.tag = s->context.tag, .taken = 1};
        r->tag.kind = TI_POINTER;
        r->tag.serial = action.serial;
        r->tag.size = sizeof(*r);
        if (choice > 0)
        {
            int first = s->engine.selected / IME_PAGE * IME_PAGE;
            ime_engine_choose(trial, first + choice - 1, r->commit);
        }
        else
        {
            ime_engine_turn(trial, choice == -1 ? -1 : 1);
        }
        fill_page(trial, r);
        s->ready = 0;
        if (!authorized(s, s->owner) || !ti_send(s->owner->fd, r, sizeof(*r)))
        {
            ime_drop(s, s->owner);
        }
    }
}
#endif

/* Letters being composed go to the field as they were typed, so the client has
 * to agree. A decision on its way comes first. */
static void switches(struct ime_service* s)
{
    if (!s->switching || s->waiting || s->tentative)
    {
        return;
    }
    if (!s->owner || !ime_engine_composing(&s->engine))
    {
        char unused[IME_COMMIT] = "";
        ime_engine_reset(&s->engine);
        ime_engine_toggle(&s->engine, unused);
        s->switching = 0;
        return;
    }
    if (!s->ready)
    {
        return;
    }
    struct ti_reply* r = &s->proposal;
    *r = (struct ti_reply){.tag = s->context.tag, .taken = 1};
    r->tag.kind = TI_POINTER;
    r->tag.serial = 0;
    r->tag.size = sizeof(*r);
    ime_engine* trial = prepare(s);
    ime_engine_toggle(trial, r->commit);
    fill_page(trial, r);
    s->ready = s->switching = 0;
    if (!authorized(s, s->owner) || !ti_send(s->owner->fd, r, sizeof(*r)))
    {
        ime_drop(s, s->owner);
    }
}

void ime_switch(struct ime_service* s, int count)
{
    s->switching = (s->switching + count) & 1;
    switches(s);
}

int ime_event(struct ime_service* s, const ti_event* e)
{
    if (e->size != sizeof(*e) || e->type == OK_WINDOW_EVENT_DESKTOP_ENDED)
    {
        return 0;
    }
#ifndef OK_IME_HEADLESS
    int choice = ti_popup_event(&s->popup, s->windows, e);
    if (choice && s->owner && s->popup.page.tag.field == s->active)
    {
        if (s->count == OK_WINDOW_MAX_QUEUED)
        {
            ime_drop(s, s->owner);
        }
        else
        {
            s->actions[(s->first + s->count++) % OK_WINDOW_MAX_QUEUED] = (struct ime_action){
                .window = e->window,
                .serial = e->serial,
                .field = s->active,
                .generation = s->popup.generation,
                .choice = choice
            };
            actions(s);
        }
    }
#endif
    if (e->type == OK_WINDOW_EVENT_SYNC_LOST)
    {
        reset(s);
        s->active = s->window = 0;
    }
    else if (e->type == OK_WINDOW_EVENT_TEXT_FIELD)
    {
        if (s->active != e->field || s->window != e->window)
        {
            reset(s);
            s->active = e->field;
            s->window = e->window;
        }
    }
    else if (
        e->type == OK_WINDOW_EVENT_KEY && e->values[1] && e->serial && s->active && s->active == e->field
        && s->window == e->window
    )
    {
        if (s->claimed && !s->owner)
        {
            ti_return(s->windows, e->field, e->serial, OK_WINDOW_KEY_FORWARD);
        }
        else
        {
            s->key = *e;
        }
    }
    return 1;
}

void ime_drop(struct ime_service* s, struct ime_stream* stream)
{
    if (s->owner == stream)
    {
        uint32_t serial = s->key.serial;
        reset(s);
        s->claimed = 1;
        if (serial)
        {
            ti_return(s->windows, s->active, serial, OK_WINDOW_KEY_FORWARD);
        }
    }
}

int ime_offer(struct ime_service* s, struct ime_stream* stream, int fd)
{
    if (!s->ready || !s->key.serial || s->owner != stream)
    {
        return 1;
    }
    if (!authorized(s, stream))
    {
        return 0;
    }
    uint32_t mask = s->key.modifiers;
    uint32_t mods =
        (mask & OK_WINDOW_MODIFIER_SHIFT ? GUI_MOD_SHIFT : 0) | (mask & OK_WINDOW_MODIFIER_CONTROL ? GUI_MOD_CTRL : 0)
        | (mask & (OK_WINDOW_MODIFIER_ALT | OK_WINDOW_MODIFIER_ALT_GR | OK_WINDOW_MODIFIER_SUPER) ? GUI_MOD_ALT : 0)
        | (mask & OK_WINDOW_MODIFIER_CAPS_LOCK ? GUI_MOD_CAPS : 0);
    gui_key key;
    gui_key_translate(s->key.values[0], mods, 1, &key);
    ime_answer(prepare(s), &s->context, key, &s->proposal);
    s->proposal.tag.serial = s->key.serial;
    s->ready = 0;
    s->waiting = 1;
    return authorized(s, stream) && ti_send(fd, &s->proposal, sizeof(s->proposal));
}

int ime_receive(struct ime_service* s, struct ime_stream* stream, int fd)
{
    struct ti_request* r = &stream->request;
    if (!ti_read(fd, r, sizeof(*r), &stream->used))
    {
        return 0;
    }
    if (stream->used < sizeof(*r))
    {
        return 1;
    }
    stream->used = 0;
    struct ti_tag tag = r->tag;
    if (!ti_request_valid(r) || tag.sequence != stream->last.sequence + 1 || tag.field != s->active
        || tag.window != s->window || !authorized(s, stream))
    {
        return 0;
    }
    if (!stream->last.sequence)
    {
        if (s->claimed || tag.kind != TI_CONTEXT_READY || tag.serial)
        {
            return 0;
        }
        stream->fd = fd;
        s->owner = stream;
        s->claimed = 1;
    }
    if (s->owner == stream && tag.kind == TI_REFRESH && (s->ready || s->waiting))
    {
        /* The old proposal was never staged. Re-evaluate the held press. */
        stream->last = tag;
        s->context = *r;
        s->waiting = s->tentative = 0;
        s->ready = 1;
        return 1;
    }
    if (s->owner != stream || tag.serial != s->proposal.tag.serial)
    {
        return 0;
    }
    stream->last = tag;
    if (s->waiting)
    {
        if (tag.kind != TI_STAGED && tag.kind != TI_REJECTED)
        {
            return 0;
        }
        if (tag.kind == TI_REJECTED)
        {
            s->tentative = 0;
            fill_page(&s->engine, &s->proposal);
        }
        uint32_t action = tag.kind == TI_REJECTED || s->proposal.taken ? OK_WINDOW_KEY_CONSUME : OK_WINDOW_KEY_FORWARD;
        s->waiting = 0;
        s->key.serial = 0;
        return ti_return(s->windows, tag.field, tag.serial, action);
    }
    if (s->proposal.tag.kind == TI_POINTER && !s->ready)
    {
        if (tag.kind == TI_POINTER_REJECTED)
        {
            s->tentative = 0;
            fill_page(&s->engine, &s->proposal);
        }
        else if (tag.kind != TI_POINTER_ACCEPTED)
        {
            return 0;
        }
    }
    else if (s->ready || tag.kind != TI_CONTEXT_READY)
    {
        return 0;
    }
    confirm(s);
#ifndef OK_IME_HEADLESS
    /* Fresh context follows application of the previous decision. */
    char status[IME_STATUS];
    ime_engine_status(&s->engine, status);
    ti_popup_show(&s->popup, s->windows, &s->proposal, status);
#endif
    s->context = *r;
    s->ready = 1;
#ifndef OK_IME_HEADLESS
    actions(s);
#endif
    switches(s);
    return 1;
}
