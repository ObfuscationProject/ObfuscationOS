#define _GNU_SOURCE
#include <ok/uapi/window.h>
#include "textinput_protocol.h"

#include <errno.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int forge;

int __real_getsockopt(int, int, int, void*, socklen_t*);

int __wrap_getsockopt(int fd, int level, int option, void* value, socklen_t* size)
{
#ifdef MODEL_SOCKETS
    assert(fd >= 0 && level == SOL_SOCKET && option == SO_PEERCRED && *size == sizeof(struct ucred));
    *(struct ucred*)value = (struct ucred){.pid = getpid(), .uid = geteuid()};
    int result = 0;
#else
    int result = __real_getsockopt(fd, level, option, value, size);
#endif
    if (!result && forge)
    {
        struct ucred* cred = value;
        if (forge == 1)
        {
            ++cred->uid;
        }
        else
        {
            --*size;
        }
    }
    return result;
}

static void context(struct ti_request* r)
{
    char text[3072];
    for (size_t i = 0; i < sizeof(text); i += 3)
    {
        memcpy(text + i, "你", 3);
    }
    gui_text_state state = {.text = text, .length = sizeof(text), .caret = 1800, .mark = 900};
    ti_context(r, &state);
    assert(r->length == 1410 && r->caret == 1155 && r->mark == 255 && ti_request_valid(r));
    state.mark = 0;
    ti_context(r, &state);
    assert(r->length == 510 && r->caret == r->mark && r->mark == 255);
    ++r->caret;
    assert(!ti_request_valid(r));
    state.caret = SIZE_MAX;
    ti_context(r, &state);
    assert(!r->length && !r->text[0]);
    state.caret = 0;
    state.terminal = 1;
    ti_context(r, &state);
    assert(!r->length && r->terminal);
    r->length = 3;
    assert(!ti_request_valid(r));
    state.terminal = 0;
    text[1] = 0;
    ti_context(r, &state);
    assert(!r->length);
    r->length = TI_CONTEXT + 1;
    assert(!ti_request_valid(r));
    r->length = 0;
    r->tag.field = 0;
    assert(!ti_request_valid(r));
    r->tag.field = UINT64_MAX;
    assert(ti_request_valid(r));
}

static void stream(struct ti_request* r)
{
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    int client = pair[0], engine = pair[1];
    pid_t pid;
    assert(ti_peer(engine, &pid) && pid == getpid() && ti_peer(client, &pid));
    for (forge = 1; forge <= 2; ++forge)
    {
        assert(!ti_peer(engine, &pid) && !ti_peer(client, &pid));
    }
    forge = 0;
    struct ti_reply reply = {.tag = r->tag, .chinese = 1, .taken = 1, .preedit = "ni", .rows = 1, .candidates = {"你"}},
                    answer;
    reply.tag.size = sizeof(reply);
    reply.tag.kind = TI_PROPOSAL;
    assert(!ti_reply_valid(&reply, &r->tag));
    reply.tag.serial = 19;
    assert(ti_reply_valid(&reply, &r->tag));
    strcpy(reply.commit, "\n");
    assert(!ti_reply_valid(&reply, &r->tag));
    reply.commit[0] = 0;
    size_t used = 0;
    assert(ti_read(client, &answer, sizeof(answer), &used) && !used);
    assert(ti_send(engine, &reply, 7));
    assert(ti_read(client, &answer, sizeof(answer), &used) && used == 7);
    assert(ti_send(engine, (char*)&reply + 7, sizeof(reply) - 7));
    assert(ti_read(client, &answer, sizeof(answer), &used) && used == sizeof(answer));
    assert(!memcmp(&reply, &answer, sizeof(reply)));
    ++reply.tag.sequence;
    assert(!ti_reply_valid(&reply, &r->tag));
    --reply.tag.sequence;
    reply.tag.field--;
    assert(!ti_reply_valid(&reply, &r->tag));
    reply.tag.field++;
    reply.rows = TI_ROWS + 1;
    assert(!ti_reply_valid(&reply, &r->tag));
    reply.rows = 1;
    reply.candidates[0][0] = (char)0xff;
    assert(!ti_reply_valid(&reply, &r->tag));
    strcpy(reply.candidates[0], "你");
    memset(reply.commit, 'a', sizeof(reply.commit));
    reply.rows = 0;
    reply.preedit[0] = 0;
    assert(!ti_reply_valid(&reply, &r->tag));
    used = 0;
    close(engine);
    assert(!ti_read(client, &answer, sizeof(answer), &used));
    close(client);
}

#ifndef MODEL_SOCKETS
static void pathname(void)
{
    int listener = ti_socket(1);
    assert(listener >= 0);
    int client = ti_socket(0);
    assert(client >= 0);
    int engine = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    pid_t pid;
    assert(engine >= 0 && ti_peer(engine, &pid) && ti_peer(client, &pid));
    close(engine);
    close(client);
    close(listener);
    listener = ti_socket(1);
    assert(listener >= 0);
    close(listener);
}

#endif
int main(void)
{
    struct ti_request request = {
        .tag = {TI_VERSION, 20, 13, 1, sizeof(request), 0, TI_CONTEXT_READY},
    };
    context(&request);
    stream(&request);
#ifndef MODEL_SOCKETS
    pathname();
#endif
    assert(!chmod(getenv("XDG_RUNTIME_DIR"), 0755));
    assert(ti_socket(1) < 0);
#if !TI_ENABLED
    assert(ti_engine_open() == -1 && errno == ENOTSUP);
    assert(!ti_begin(1, 1) && !ti_current(1, 1, 1, getpid()));
#endif
    puts("native IME protocol passed");
}
