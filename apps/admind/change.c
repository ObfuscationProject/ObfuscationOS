#include "change.h"

#include "../login/lock.h"
#include "../login/password_policy.h"
#include "../login/store.h"
#include "../login/users_store.h"

#include <string.h>

_Static_assert(AD_SECRET == OK_PASSWORD_MAX && AD_NAME == OK_ACCOUNT_NAME_MAX + 1, "login limits");

enum
{
    LOCK_MS = 30000
};
static struct ok_account_store admin = {.directory = -1};
static struct ok_users_store users;

enum
{
    INTERRUPTED = -2 /* a change that only its account's login can finish */
};

static void release(struct ok_account_lock* lock)
{
    (void)ok_users_store_close(&users);
    (void)ok_account_store_close(&admin);
    ok_account_unlock(lock);
}

/* Login owns recovery. Never supersede a staged password or a pending addition. */
static int select_user(struct ok_account_lock* lock, uint32_t uid, const char* name, struct ok_user* user)
{
    if (ok_account_lock(lock, LOCK_MS) < 0 || ok_account_store_open(&admin) < 0
        || admin.account.state != OK_ACCOUNT_ACTIVE)
    {
        return -1;
    }
    if (admin.recovering)
    {
        return INTERRUPTED;
    }
    if (ok_users_store_open(&users, admin.account.name) < 0)
    {
        return -1;
    }
    if (users.recovering)
    {
        return INTERRUPTED;
    }
    for (uint32_t i = 0; i < users.users.count; ++i)
    {
        const struct ok_user* entry = &users.users.entries[i];
        if (name ? !strcmp(entry->name, name) : entry->uid == uid)
        {
            *user = *entry;
            return 1;
        }
    }
    /* As in login, an unknown principal still costs one verification. */
    memcpy(user->name, admin.account.name, sizeof(user->name));
    memcpy(user->salt, admin.account.salt, sizeof(user->salt));
    memcpy(user->verifier, admin.account.verifier, sizeof(user->verifier));
    return name ? !strcmp(name, admin.account.name) : !uid;
}

static const char* rotate(uint32_t uid, const struct ad_message* m)
{
    const char* name = m->kind == AD_RESET ? m->name : NULL;
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    struct ok_user checked = {0}, current = {0}, next = {0};
    const char* error = "accounts";
    if ((uid && (name || uid < OK_USER_FIRST_UID)) || (name && !ok_account_name_valid(name, strlen(name))))
    {
        return "permission";
    }
    if (!ok_password_typable(m->secret, m->secret_size))
    {
        return "policy";
    }
    users.directory = -1;
    int known = select_user(&lock, uid, name, &checked);
    release(&lock);
    if (known < 0)
    {
        error = known == INTERRUPTED ? "interrupted" : error;
        goto done;
    }
    /* Only a root peer can reset by name. admin has already authenticated it. */
    if (!name)
    {
        int verified = ok_password_verify(m->current, m->current_size, checked.salt, checked.verifier);
        if (verified < 0)
        {
            goto done;
        }
        if (!known || !verified)
        {
            error = "denied";
            goto done;
        }
    }
    else if (!known)
    {
        error = "unknown";
        goto done;
    }
    next = checked;
    if (login_salt(next.salt) < 0 || ok_password_derive(m->secret, m->secret_size, next.salt, next.verifier) < 0)
    {
        goto done;
    }
    /* Neither derivation holds up login. A concurrent change wins. */
    if (select_user(&lock, uid, name, &current) != 1 || current.uid != checked.uid || current.gid != checked.gid
        || strcmp(current.name, checked.name) || memcmp(current.salt, checked.salt, sizeof(current.salt))
        || memcmp(current.verifier, checked.verifier, sizeof(current.verifier)))
    {
        goto done;
    }
    if (next.uid)
    {
        if (ok_users_store_confirm(&users) == 0)
        {
            int result = ok_users_store_rotate(&users, &next);
            error = !result ? NULL : result == OK_USERS_STORE_UNCERTAIN ? "uncertain" : "accounts";
        }
    }
    else if (ok_account_store_confirm(&admin) == 0)
    {
        struct ok_account account = admin.account;
        memcpy(account.salt, next.salt, sizeof(account.salt));
        memcpy(account.verifier, next.verifier, sizeof(account.verifier));
        int result = ok_account_store_rotate(&admin, &account);
        ok_password_clear(&account, sizeof(account));
        error = !result ? NULL : result == OK_ACCOUNT_STORE_UNCERTAIN ? "uncertain" : "accounts";
    }
done:
    release(&lock);
    ok_password_clear(&checked, sizeof(checked));
    ok_password_clear(&current, sizeof(current));
    ok_password_clear(&next, sizeof(next));
    return error;
}

const char* ad_change(uint32_t uid, struct ad_message* request)
{
    const char* error = rotate(uid, request);
    ok_password_clear(request, sizeof(*request));
    if (error && !strcmp(error, "denied") && login_delay() < 0)
    {
        return "failed";
    }
    return error;
}
