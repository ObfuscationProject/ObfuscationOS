#ifndef OK_LOGIN_HOME_H
#define OK_LOGIN_HOME_H

#include "users_store.h"

/* available and prepare belong to the ADD transaction: hold the account lock.
 * Fresh ADD checks absence before staging; prepare can resume only the exact
 * staged principal after administrator authentication. */
int ok_login_home_available(const struct ok_user* user);
/* Cancellation needs durable absence under the same lock. */
int ok_login_home_confirm_absent(const struct ok_user* user);
int ok_login_home_prepare(const struct ok_user* user);
/* Under the account lock, before publishing the first administrator.
 * Only an unpublished, single ADD can belong to unfinished setup. */
int ok_login_home_discard(const struct ok_user* user);

static inline int ok_login_discard_first(struct ok_users_store* users)
{
    if (ok_users_store_open(users, "root") < 0)
    {
        return -1;
    }
    int failed = users->observed_present || users->observed.count;
    if (!failed && users->recovering)
    {
        failed = users->recovery_kind != OK_USERS_ADD || users->users.count != 1 || users->change_index
                 || ok_users_store_sync_add(users) || ok_login_home_discard(&users->users.entries[0])
                 || ok_users_store_cancel_add(users);
    }
    return ok_users_store_close(users) || failed ? -1 : 0;
}

/* Retain the checked home, drop all GIDs then UIDs, verify, enter and close.
 * A failed drop is terminal for this login leader; callers must never retry. */
int ok_login_home_enter(const char* name, uint32_t uid, uint32_t gid);
/* Skip both configured numeric service identities and existing users. */
int ok_login_user_next_uid(const struct ok_users* users, uint32_t* uid);

#endif
