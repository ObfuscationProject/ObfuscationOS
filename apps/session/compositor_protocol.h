#ifndef OK_COMPOSITOR_PROTOCOL_H
#define OK_COMPOSITOR_PROTOCOL_H

/*
 * sessiond's side of OKCOMP1, the compositor's control protocol
 * (docs/plans/DESKTOP_CONTRACT.md). Pure functions over caller memory.
 */

#include <stddef.h>
#include <stdint.h>

#ifndef CP_DIRECTORY
#define CP_DIRECTORY "/run/wayland"
#endif
#define CP_PATH CP_DIRECTORY "/control"
#define CP_LINE 160u

enum
{
    CP_DISPLAY = 108
};

enum cp_request
{
    CP_GREETER,
    CP_START,
    CP_LOCK,
    CP_UNLOCK,
    CP_END,
    CP_STATUS
};

enum cp_kind
{
    CP_INVALID,
    CP_OK,    /* display is empty except after GREETER and START */
    CP_ERROR, /* code */
    CP_STATUS_REPLY,
    CP_READY, /* event: id */
    CP_IDLE   /* event: seconds */
};

struct cp_message
{
    enum cp_kind kind;
    char display[CP_DISPLAY], code[32];
    uint32_t id, seconds;
    uint32_t active, sessions;
    int locked, greeter, ready;
};

/* The request line with its LF into out[CP_LINE + 1]; returns its length. */
size_t cp_encode(enum cp_request request, uint32_t id, uint32_t uid, char* out);
int cp_parse(const char* line, size_t size, struct cp_message* message);

#endif
