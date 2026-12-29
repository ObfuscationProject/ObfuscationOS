/* Private stream from one shell generation to the session service. Each
 * command is answered with one byte, '+' or '-', before the next one. */
#ifndef OK_SESSION_NATIVE_H
#define OK_SESSION_NATIVE_H

#include <stdint.h>

enum
{
    NATIVE_RUN = 1,
    NATIVE_LOCK,
    NATIVE_LOGOUT,
    NATIVE_REBOOT,
    NATIVE_SHUTDOWN
};

struct native_command
{
    uint32_t action, shot; /* nonzero only for a shell Print press */
    char exec[256];
};

#endif
