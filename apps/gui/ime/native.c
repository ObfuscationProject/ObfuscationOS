/* A connection has one field. Only the window service can certify it. */
#include "ime_native.h"

#include <errno.h>
#include <sys/socket.h>

#include <string.h>

_Static_assert(IME_PAGE == TI_ROWS && IME_INPUT == TI_LETTERS, "pinyin limits");
_Static_assert(IME_TEXT <= TI_CANDIDATE && IME_COMMIT <= sizeof(((struct ti_reply*)0)->commit), "pinyin strings");

int ime_answer(struct ime_service* service, struct ime_stream* stream, struct ti_reply* reply)
{
    const struct ti_request* r = &stream->request;
    const struct ti_tag* tag = &r->tag;
    if (!ti_request_valid(r) || tag->sequence != stream->last.sequence + 1
        || !ti_current(service->windows, tag->window, tag->field, stream->peer))
    {
        return 0;
    }
    ime_engine* engine = &service->engine;
    if (!stream->last.sequence)
    {
        if (service->active == tag->field)
        {
            return 0;
        }
        service->active = tag->field;
        ime_engine_reset(engine);
        engine->quote_open = engine->double_quote_open = 0;
    }
    else if (service->active != tag->field || stream->last.window != tag->window || stream->last.field != tag->field)
    {
        return 0;
    }
    stream->last = *tag;
    memset(reply, 0, sizeof(*reply));
    reply->tag = *tag;
    reply->tag.size = sizeof(*reply);
    gui_key key;
    gui_key_translate(r->code, r->mods, (int)r->pressed, &key);
    if (r->caret && !ime_engine_composing(engine))
    {
        char before = r->text[r->caret - 1];
        engine->digit_before = before >= '0' && before <= '9';
    }
    int row = key.utf8[0] - '1';
    int page = engine->selected / IME_PAGE * IME_PAGE;
    if (ime_engine_composing(engine)
        && (gui_edit_command(&key) != GUI_EDIT_NONE || (key.sym >= GUI_KEY_F1 && key.sym <= GUI_KEY_F12)
            || (key.mods & GUI_MOD_SHIFT && (key.sym == GUI_KEY_PAGE_UP || key.sym == GUI_KEY_PAGE_DOWN))))
    {
        gui_key enter = {.sym = GUI_KEY_ENTER, .pressed = 1};
        ime_engine_key(engine, &enter, reply->commit);
    }
    else if (
        ime_engine_composing(engine) && key.sym == GUI_KEY_CHAR && key.utf8[0] >= '0' && key.utf8[0] <= '9'
        && (row < 0 || row >= IME_PAGE || page + row >= ime_engine_candidates(engine))
    )
    {
        /* An unassigned digit is ordinary typing. Finish the spelling first. */
        gui_key enter = {.sym = GUI_KEY_ENTER, .pressed = 1};
        ime_engine_key(engine, &enter, reply->commit);
        engine->digit_before = 1;
    }
    else
    {
        reply->taken = ime_engine_key(engine, &key, reply->commit);
    }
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
    return ti_current(service->windows, tag->window, tag->field, stream->peer);
}

int ime_receive(struct ime_service* service, struct ime_stream* stream, int fd)
{
    struct ti_request* r = &stream->request;
    ssize_t n = recv(fd, (char*)r + stream->used, sizeof(*r) - stream->used, 0);
    if (n <= 0)
    {
        return n < 0 && (errno == EINTR || errno == EAGAIN);
    }
    stream->used += (size_t)n;
    if (stream->used < sizeof(*r))
    {
        return 1;
    }
    struct ti_reply reply;
    int ok = ime_answer(service, stream, &reply);
    memset(r, 0, sizeof(*r));
    stream->used = 0;
    /* A slow reader must never hold the engine for the next field. */
    return ok && send(fd, &reply, sizeof(reply), MSG_NOSIGNAL) == sizeof(reply);
}
