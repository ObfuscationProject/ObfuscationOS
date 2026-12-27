/* One local stream per activation. See docs/NATIVE_IME.md. */
#ifndef OK_GUI_TEXTINPUT_PROTOCOL_H
#define OK_GUI_TEXTINPUT_PROTOCOL_H

#include <ok/uapi/window.h>
#include "gui.h"

#include <sys/types.h>

#if defined(OK_WINDOW_UAPI_VERSION_2) && OK_WINDOW_INPUT_METHOD_VERSION == 1
#define TI_ENABLED 1
typedef struct ok_window_event_v2 ti_event;
#define TI_WINDOW_VERSION OK_WINDOW_UAPI_VERSION_2
_Static_assert(sizeof(ti_event) == 56 && sizeof(struct ok_window_event) == 48, "window events");
_Static_assert(sizeof(((ti_event*)0)->field) == 8 && sizeof(struct ok_window_create) == 48, "window records");
_Static_assert(sizeof(struct ok_window_text_field) == 40 && sizeof(struct ok_window_return_key) == 24, "field records");
#else
#define TI_ENABLED 0
typedef struct ok_window_event ti_event;
#define TI_WINDOW_VERSION OK_WINDOW_UAPI_VERSION
#endif

#define TI_VERSION 3u
#define TI_CONTEXT 1536
#define TI_LETTERS 48
#define TI_ROWS 7
#define TI_CANDIDATE 145

enum ti_kind
{
    TI_CONTEXT_READY = 1,
    TI_STAGED,
    TI_REJECTED,
    TI_PROPOSAL,
    TI_POINTER,
    TI_POINTER_ACCEPTED,
    TI_POINTER_REJECTED,
    TI_REFRESH
};

struct ti_tag
{
    uint32_t version, window;
    uint64_t field;
    uint32_t sequence, size, serial, kind;
};

struct ti_request
{
    struct ti_tag tag;
    uint32_t length, caret, mark, terminal;
    char text[TI_CONTEXT];
};

struct ti_reply
{
    struct ti_tag tag;
    uint32_t taken, chinese, rows, selected;
    char commit[512], preedit[256];
    char candidates[TI_ROWS][TI_CANDIDATE];
    uint8_t reserved;
};

_Static_assert(sizeof(struct ti_request) == 1584, "native IME request");
_Static_assert(sizeof(struct ti_reply) == 1832, "native IME reply");

void ti_context(struct ti_request* request, const gui_text_state* state);
int ti_request_valid(const struct ti_request* request);
int ti_reply_valid(const struct ti_reply* reply, const struct ti_tag* request);
int ti_peer(int socket, pid_t* pid);
int ti_socket(int listen_for_clients);
int64_t ti_now(void);
int ti_read(int fd, void* packet, size_t length, size_t* used);
int ti_send(int fd, const void* packet, size_t length);

/* Only textinput_field.c knows the window service's field operations. */
int ti_engine_open(void);
int ti_engine_ready(void);
uint64_t ti_begin(int windows, uint32_t window);
#if TI_ENABLED
int ti_update(int windows, uint32_t window, uint64_t field, struct ok_window_rectangle caret);
int ti_return(int windows, uint64_t field, uint32_t serial, uint32_t action);
#endif
void ti_end(int windows, uint32_t window, uint64_t field);
int ti_current(int windows, uint32_t window, uint64_t field, pid_t peer);

#endif
