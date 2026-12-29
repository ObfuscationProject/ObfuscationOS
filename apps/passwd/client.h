#ifndef OK_PASSWD_CLIENT_H
#define OK_PASSWD_CLIENT_H

#include "gui.h"

enum pw_result
{
    PW_WAITING,
    PW_CHANGED,
    PW_POLICY,
    PW_MISMATCH,
    PW_DENIED,
    PW_UNKNOWN,
    PW_ACCOUNTS,
    PW_INTERRUPTED,
    PW_REQUIRED,
    PW_FAILED,
    PW_UNCERTAIN
};

struct pw_call
{
    int fd;
    char reply[64];
    size_t used;
};

enum
{
    PW_TIMEOUT_MS = 300000
};

/* Current, new, repeat. The caller wipes all three after this returns. */
enum pw_result pw_control(struct pw_call* call, const char* command, const gui_secret* secret);
enum pw_result pw_start(struct pw_call* call, const char* name, const gui_secret fields[3]);
enum pw_result pw_read(struct pw_call* call);
const char* pw_message(enum pw_result result);

#endif
