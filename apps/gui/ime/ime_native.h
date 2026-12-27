#ifndef OK_IME_NATIVE_H
#define OK_IME_NATIVE_H

#include "engine.h"
#include "textinput_protocol.h"

struct ime_stream
{
    pid_t peer;
    struct ti_tag last;
    struct ti_request request;
    size_t used;
};

struct ime_service
{
    int windows;
    pid_t writer;
    ime_engine engine;
    uint64_t active;
};

/* One nonblocking read. False retires this stream only. */
int ime_receive(struct ime_service* service, struct ime_stream* stream, int fd);
int ime_answer(struct ime_service* service, struct ime_stream* stream, struct ti_reply* reply);

#endif
