#include "system_users.h"

#include <string.h>

int ok_account_name_available(const char* name)
{
    /* Root remains available for administrator enrollment. */
#define OK_FIXED_USER(id, login, uid, fields)                                                                          \
    if (uid && !strcmp(name, login))                                                                                   \
    {                                                                                                                  \
        return 0;                                                                                                      \
    }
#include "system_users.def"
#undef OK_FIXED_USER
    return 1;
}
