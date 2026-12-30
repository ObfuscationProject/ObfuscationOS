#ifndef OK_LOGIN_SYSTEM_USERS_H
#define OK_LOGIN_SYSTEM_USERS_H

#include "users.h"

/* Service names are for UID lookup only. Keep all fixed IDs below the ordinary range. */
#define OK_FIXED_USER(id, name, uid, fields)                                                                           \
    enum                                                                                                               \
    {                                                                                                                  \
        OK_SYSTEM_##id##_UID = uid                                                                                     \
    };                                                                                                                 \
    _Static_assert(uid < OK_USER_FIRST_UID, "system users are outside the ordinary range");
#include "system_users.def"
#undef OK_FIXED_USER

/* Whether an account of this name may be created. Existing accounts are not
 * judged by it. */
int ok_account_name_available(const char* name);

#endif
