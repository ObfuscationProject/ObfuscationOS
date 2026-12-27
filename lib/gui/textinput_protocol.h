/* One local stream per activation. See docs/NATIVE_IME.md. */
#ifndef OK_GUI_TEXTINPUT_PROTOCOL_H
#define OK_GUI_TEXTINPUT_PROTOCOL_H

#include "gui.h"

#include <sys/types.h>

#define TI_VERSION 1u
#define TI_CONTEXT 1536
#define TI_LETTERS 48
#define TI_ROWS 7
#define TI_CANDIDATE 145
#define TI_TIMEOUT_MS 50

struct ti_tag
{
    uint32_t version, window;
    uint64_t field;
    uint32_t sequence, size;
};

struct ti_request
{
    struct ti_tag tag;
    uint32_t code, mods, pressed, terminal;
    uint32_t length, caret, mark, reserved;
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

_Static_assert(sizeof(struct ti_request) == 1592, "native IME request");
_Static_assert(sizeof(struct ti_reply) == 1824, "native IME reply");

void ti_context(struct ti_request* request, const gui_text_state* state);
int ti_request_valid(const struct ti_request* request);
int ti_reply_valid(const struct ti_reply* reply, const struct ti_tag* request);
int ti_peer(int socket, pid_t* pid);
int ti_socket(int listen_for_clients);
int64_t ti_now(void);
int ti_exchange(int socket, const struct ti_request* request, struct ti_reply* reply);

/* Only textinput_field.c knows the window service's field operations. */
int ti_engine_open(void);
uint64_t ti_begin(int windows, uint32_t window);
void ti_end(int windows, uint32_t window, uint64_t field);
int ti_current(int windows, uint32_t window, uint64_t field, pid_t peer);

#endif
