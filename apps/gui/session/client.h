/*
 * The shell's side of sessiond's line protocol (OKSESS1,
 * docs/plans/DESKTOP_CONTRACT.md): requests, replies and one non-blocking
 * connection per request, so a slow password check never stops a frame.
 * Encoding and parsing are pure (tests/desktop/shell_tests.c).
 */
#ifndef OK_SESSION_CLIENT_H
#define OK_SESSION_CLIENT_H

#include "../../session/appearance.h"

#include <stddef.h>

#define SC_PATH "/run/sessiond.sock"
#define SC_LINE 512u
#define SC_NAME 32u /* an account name and its NUL */

enum sc_request
{
    SC_STATE,
    SC_USERS,
    SC_ENROLL_LOGIN,
    SC_AUTHENTICATE,
    SC_LOCK,
    SC_UNLOCK,
    SC_LOGOUT,
    SC_SHUTDOWN,
    SC_REBOOT,
    SC_WATCH,
    SC_APPEARANCE,
    SC_FAULT,
};

enum sc_kind
{
    SC_BAD, /* not a line of the protocol */
    SC_OK,
    SC_ERROR,      /* text: the code */
    SC_CREATED,    /* id */
    SC_STATE_LINE, /* unconfigured, active */
    SC_USER,       /* uid, text: the name */
    SC_END,
    SC_EVENT,  /* text: created, locked, unlocked, ended or shutdown; id */
    SC_OTHER,  /* a line this client does not need */
    SC_CLOSED, /* the connection ended (from sc_read) */
};

struct sc_reply
{
    enum sc_kind kind;
    unsigned id, uid;
    int unconfigured;
    unsigned active;
    char text[SC_NAME];
    char look[SS_LOOK_SIZE]; /* locked event only */
};

/* The request line with its LF: bytes, or 0 when an argument is not valid.
 * `value` is an account name or, for APPEARANCE, the three digits.
 * `secret` is raw bytes; the line then holds it as hex: wipe it after use. */
size_t sc_encode(
    enum sc_request request,
    const char* value,
    unsigned id,
    const void* secret,
    size_t secret_length,
    char* out,
    size_t capacity
);
/* One reply line without its LF. */
void sc_parse(const char* line, struct sc_reply* reply);
/* The rules of sessiond's account names. */
int sc_name_valid(const char* name);

struct sc_call
{
    int fd; /* -1: idle */
    enum sc_request request;
    char line[SC_LINE];
    size_t used;
};

/* Connect and send; 0 or an errno value. The secret is not kept. */
int sc_start(
    struct sc_call* call,
    const char* path,
    enum sc_request request,
    const char* value,
    unsigned id,
    const void* secret,
    size_t secret_length
);
/* The next reply when `fd` is readable: 1 and *reply, or 0 when no whole line
 * is there. SC_CLOSED ends the call (its fd is closed and -1). */
int sc_read(struct sc_call* call, struct sc_reply* reply);
/* Whether `reply` is the last one of the call's request. */
int sc_final(const struct sc_call* call, const struct sc_reply* reply);
void sc_stop(struct sc_call* call);

#endif
