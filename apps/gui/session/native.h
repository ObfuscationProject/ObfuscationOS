/* Private stream from one shell generation to the session service. Each
 * command is answered with '+' or '-'. An unsolicited '!' and the fixed
 * launcher ID form one fault event, independent of the reply. */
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
    NATIVE_DOCUMENT /* exec holds one absolute path, id selects the reader */
};

struct native_fault
{
    char tag, id[32];
};

struct native_command
{
    uint32_t action, shot; /* nonzero only for a shell Print press */
    char exec[256], id[32];
};

#endif
