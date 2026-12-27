#include "native_ime_dict.h"

#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct ime_service service;
static uint64_t current = 10;
static int locked;

int ti_current(int fd, uint32_t window, uint64_t field, pid_t peer)
{
    return fd == service.windows && !locked && window == 11 && current == field && peer == 22;
}

static struct ti_reply answer(struct ime_stream* stream, uint32_t code, uint32_t mods)
{
    struct ti_request* r = &stream->request;
    r->tag = (struct ti_tag){TI_VERSION, 11, current, stream->last.sequence + 1, sizeof(*r)};
    r->code = code;
    r->mods = mods;
    r->pressed = 1;
    struct ti_reply reply;
    assert(ime_answer(&service, stream, &reply) && ti_reply_valid(&reply, &r->tag));
    return reply;
}

int main(void)
{
    ime_learn learn;
    assert(!ime_learn_init(&learn));
    assert(!ime_engine_init(&service.engine, &dictionary, &learn));
    struct ime_stream a = {.peer = 22};
    assert(!answer(&a, 49, 0).taken);
    assert(answer(&a, 57, GUI_MOD_CTRL).chinese);
    const unsigned commands[] = {110, 111, 60, 63, 65, 68, 104, 109};
    for (unsigned i = 0; i < sizeof(commands) / sizeof(*commands); ++i)
    {
        assert(answer(&a, 49, 0).taken);
        struct ti_reply pass = answer(&a, commands[i], GUI_MOD_SHIFT);
        assert(!pass.taken && !strcmp(pass.commit, "n") && !pass.preedit[0]);
    }
    assert(answer(&a, 49, 0).taken);
    struct ti_reply reply = answer(&a, 23, 0);
    assert(!strcmp(reply.preedit, "ni") && reply.rows == 1 && !strcmp(reply.candidates[0], "你"));
    assert(!ime_answer(&service, &a, &reply)); /* duplicate */
    struct ime_stream b = {.peer = 22, .request = a.request};
    b.request.tag.sequence = 1;
    assert(!ime_answer(&service, &b, &reply)); /* second stream */
    b.request.tag.field = ++current;
    b.peer = 33;
    assert(!ime_answer(&service, &b, &reply));
    b.peer = 22;
    b.request.tag.window = 12;
    assert(!ime_answer(&service, &b, &reply));
    b.request.tag.window = 11;
    locked = 1;
    assert(!ime_answer(&service, &b, &reply));
    locked = 0;
    assert(!strcmp(service.engine.input, "ni"));
    a.request.tag.sequence++;
    assert(!ime_answer(&service, &a, &reply)); /* old focus */
    assert(!strcmp(answer(&b, 35, 0).preedit, "h"));
    answer(&b, 30, 0);
    answer(&b, 24, 0);
    reply = answer(&b, 57, 0);
    assert(!strcmp(reply.commit, "好") && !reply.rows && !reply.preedit[0] && learn.changed);
    ti_context(&b.request, &(gui_text_state){.text = "3", .length = 1, .caret = 1, .mark = 1});
    assert(!answer(&b, 52, 0).taken);
    ti_context(&b.request, &(gui_text_state){.text = "x", .length = 1, .caret = 1, .mark = 1});
    assert(!strcmp(answer(&b, 52, 0).commit, "。"));
    answer(&b, 49, 0);
    reply = answer(&b, 57, GUI_MOD_CTRL);
    assert(reply.taken && !reply.chinese && !strcmp(reply.commit, "n"));

    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    struct ime_stream c = {.peer = 22};
    struct ti_request request = {.tag = {TI_VERSION, 11, ++current, 1, sizeof(request)}, .code = 30, .pressed = 1};
    assert(write(pair[0], &request, 5) == 5 && ime_receive(&service, &c, pair[1]) && c.used == 5);
    assert(write(pair[0], (char*)&request + 5, sizeof(request) - 5) == sizeof(request) - 5);
    assert(ime_receive(&service, &c, pair[1]) && !c.used);
    assert(read(pair[0], &reply, sizeof(reply)) == sizeof(reply) && ti_reply_valid(&reply, &request.tag));
    close(pair[0]);
    assert(!ime_receive(&service, &c, pair[1]));
    close(pair[1]);
    ime_engine_free(&service.engine);
    ime_learn_free(&learn);
    puts("native IME engine passed");
}
