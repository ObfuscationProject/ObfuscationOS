#ifndef OK_IME_NATIVE_H
#define OK_IME_NATIVE_H
#include "engine.h"
#include "textinput_popup.h"
#include "textinput_protocol.h"

struct ime_stream
{
    pid_t peer;
    int fd;
    struct ti_tag last;
    struct ti_request request;
    size_t used;
};

struct ime_service
{
    int windows;
    ime_engine engine;
    uint64_t active;
    uint32_t window;
    struct ime_stream* owner;
    ti_event key;
    ime_engine trial;
    ime_word candidates[IME_CANDIDATES];
    ime_learn learning;
    ime_learned entries[IME_LEARNED];
    int tentative;
#ifndef OK_IME_HEADLESS
    struct ti_popup popup;

    struct ime_action
    {
        uint32_t window, serial;
        uint64_t field, generation;
        int choice;
    } actions[OK_WINDOW_MAX_QUEUED];

    unsigned first, count;
#endif
    struct ti_request context;
    struct ti_reply proposal;
    int ready, waiting, claimed;
    int switching; /* the panel asked for the other script */
};

void ime_answer(ime_engine* engine, const struct ti_request* context, gui_key key, struct ti_reply* reply);
int ime_event(struct ime_service* service, const ti_event* event);
int ime_receive(struct ime_service* service, struct ime_stream* stream, int fd);
int ime_offer(struct ime_service* service, struct ime_stream* stream, int fd);
/* The panel asked `count` times for the other script. */
void ime_switch(struct ime_service* service, int count);
void ime_drop(struct ime_service* service, struct ime_stream* stream);
#endif
