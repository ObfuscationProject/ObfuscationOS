#include "native_ime_dict.h"

#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct ime_service service;
static struct ti_request context = {.tag = {TI_VERSION, 11, UINT64_MAX, 1, sizeof(context), 0, TI_CONTEXT_READY}};
static int locked;

int ti_current(int fd, uint32_t window, uint64_t field, pid_t peer)
{
    return fd == service.windows && !locked && window == 11 && field == context.tag.field && peer == 22;
}

int ti_return(int fd, uint64_t field, uint32_t serial, uint32_t action)
{
    (void)fd;
    (void)field;
    (void)serial;
    (void)action;
    abort();
}

static struct ti_reply answer(uint32_t code, uint32_t mods)
{
    gui_key key;
    gui_key_translate(code, mods, 1, &key);
    struct ti_reply reply;
    ime_answer(&service.engine, &context, key, &reply);
    reply.tag.serial = 123;
    assert(ti_reply_valid(&reply, &context.tag));
    return reply;
}

static void binding(void)
{
    ti_event activation =
        {.size = sizeof(activation), .type = OK_WINDOW_EVENT_TEXT_FIELD, .window = 11, .field = context.tag.field};
    assert(ime_event(&service, &activation));
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    struct ime_stream a = {.peer = 23};
    assert(write(pair[0], &context, sizeof(context)) == sizeof(context));
    assert(!ime_receive(&service, &a, pair[1]));
    a.peer = 22;
    locked = 1;
    assert(write(pair[0], &context, sizeof(context)) == sizeof(context));
    assert(!ime_receive(&service, &a, pair[1]));
    locked = 0;
    assert(write(pair[0], &context, 5) == 5 && ime_receive(&service, &a, pair[1]) && a.used == 5);
    assert(write(pair[0], (char*)&context + 5, sizeof(context) - 5) == sizeof(context) - 5);
    assert(ime_receive(&service, &a, pair[1]) && service.owner == &a && service.ready);
    struct ime_stream b = {.peer = 22};
    assert(write(pair[0], &context, sizeof(context)) == sizeof(context));
    assert(!ime_receive(&service, &b, pair[1]));
    assert(write(pair[0], &context, sizeof(context)) == sizeof(context));
    assert(!ime_receive(&service, &a, pair[1]));
    activation.values[0] = 55;
    assert(ime_event(&service, &activation) && service.owner == &a);
    --activation.field;
    assert(ime_event(&service, &activation) && !service.owner && !service.ready);
    assert(write(pair[0], &context, sizeof(context)) == sizeof(context));
    assert(!ime_receive(&service, &b, pair[1]));
    close(pair[0]);
    close(pair[1]);
}

int main(void)
{
    ime_learn learn;
    assert(!ime_learn_init(&learn));
    assert(!ime_engine_init(&service.engine, &dictionary, &learn));
    binding();
    assert(!answer(49, 0).taken && answer(57, GUI_MOD_CTRL).chinese);
    const unsigned commands[] = {110, 111, 60, 63, 65, 68, 104, 109};
    for (unsigned i = 0; i < sizeof(commands) / sizeof(*commands); ++i)
    {
        assert(answer(49, 0).taken);
        struct ti_reply pass = answer(commands[i], GUI_MOD_SHIFT);
        assert(!pass.taken && !strcmp(pass.commit, "n") && !pass.preedit[0]);
    }
    assert(answer(49, 0).taken);
    struct ti_reply reply = answer(23, 0);
    assert(!strcmp(reply.preedit, "ni") && reply.rows == 1 && !strcmp(reply.candidates[0], "你"));
    assert(!strcmp(answer(57, 0).commit, "你") && learn.changed);
    for (int i = 0; i < TI_LETTERS; i++)
    {
        assert(answer(49, 0).taken);
    }
    reply = answer(49, 0);
    assert(strlen(reply.commit) == TI_LETTERS && !strcmp(reply.preedit, "n"));
    reply = answer(10, 0);
    assert(!reply.taken && !strcmp(reply.commit, "n"));
    for (int i = 0; i < TI_LETTERS; ++i)
    {
        assert(answer(49, 0).taken);
    }
    reply = answer(40, 0);
    assert(!reply.taken && strlen(reply.commit) == TI_LETTERS && !reply.preedit[0]);
    ti_context(&context, &(gui_text_state){.text = "3", .length = 1, .caret = 1, .mark = 1});
    assert(!answer(52, 0).taken);
    ti_context(&context, &(gui_text_state){.text = "x", .length = 1, .caret = 1, .mark = 1});
    assert(!strcmp(answer(52, 0).commit, "。"));
    for (int reverse = 0; reverse < 2; reverse++)
    {
        ti_context(&context, &(gui_text_state){.text = "x3", .length = 2, .caret = 1 + reverse, .mark = 2 - reverse});
        assert(!strcmp(answer(52, 0).commit, "。"));
    }
    service.engine.digit_before = 1;
    for (int i = 0; i < TI_LETTERS; ++i)
    {
        assert(answer(49, 0).taken);
    }
    reply = answer(40, 0);
    assert(!reply.taken && strlen(reply.commit) == TI_LETTERS && !reply.preedit[0]);
    ti_context(&context, &(gui_text_state){.text = "3", .length = 1, .caret = 0, .mark = 1});
    assert(!strcmp(answer(52, 0).commit, "。"));
    ime_engine_free(&service.engine);
    ime_learn_free(&learn);
    puts("native IME engine passed");
}
