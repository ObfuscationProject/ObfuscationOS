/* Private stream from one shell generation to the session service. Each
 * action gets '+' or '-'. A fixed launcher ID follows '!' for a fault
 * and '?' for the answer to an identity query. */
#ifndef OK_SESSION_NATIVE_H
#define OK_SESSION_NATIVE_H

#include <stdint.h>

enum
{
    NATIVE_RUN = 1,
    NATIVE_LOCK,
    NATIVE_LOGOUT,
    NATIVE_REBOOT,
    NATIVE_SHUTDOWN,
    NATIVE_IDENTIFY,
    NATIVE_DOCUMENT /* exec holds one absolute path, id selects the reader */
};

struct native_fault
{
    char tag, id[32];
};

struct native_command
{
    uint32_t action, shot; /* Print mode for RUN, kernel peer PID for IDENTIFY */
    char exec[256], id[32];
};

#endif
