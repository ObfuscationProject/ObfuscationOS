/* Private stream from one shell generation to the session service. */
#ifndef OK_SESSION_NATIVE_H
#define OK_SESSION_NATIVE_H

#include <stdint.h>

enum
{
    NATIVE_RUN = 1,
    NATIVE_LOCK,
    NATIVE_LOGOUT,
    /* Manager to owner only. */
    NATIVE_STARTING,
    NATIVE_BOUND
};

struct native_command
{
    uint32_t action, desktop;
    char exec[256];
};

#endif
