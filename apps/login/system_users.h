#ifndef OK_LOGIN_SYSTEM_USERS_H
#define OK_LOGIN_SYSTEM_USERS_H

#include "users.h"

/*
 * Users of the system's own programs. They have no password, no home and no
 * record in accounts.db or users.db; /etc/passwd names them for programs that
 * look a UID up. Ordinary users start at OK_USER_FIRST_UID, so neither the
 * allocator nor a users.db record can name one of these, and an account may
 * not take one of the names.
 */
enum
{
    OK_SYSTEM_DISPLAY_UID = 71,
    OK_SYSTEM_GREETER_UID = 72,
    OK_SYSTEM_AUDIO_UID = 73
};

_Static_assert(
    OK_SYSTEM_DISPLAY_UID < OK_USER_FIRST_UID && OK_SYSTEM_GREETER_UID < OK_USER_FIRST_UID
        && OK_SYSTEM_AUDIO_UID < OK_USER_FIRST_UID,
    "system users are outside the ordinary range"
);

/* Whether an account of this name may be created. Existing accounts are not
 * judged by it. */
int ok_account_name_available(const char* name);

#endif
