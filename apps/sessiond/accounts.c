#include "../login/home.h"
#include "../login/lock.h"
#include "../login/store.h"
#include "../login/system_users.h"
#include "../login/users_store.h"
#include "../seat/seat_transport.h"
#include "sessiond.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include <string.h>

enum
{
    WORKER_LOCK_MS = 30000,
    SERVER_LOCK_MS = 250,
    DENIAL_MS = 1000
};

/* The registry workspace is too large for a stack; each process uses one. */
static struct ok_account_store store = {.directory = -1};
static struct ok_users_store users = {.directory = -1};

static void close_stores(void)
{
    int saved = errno;
    (void)ok_users_store_close(&users);
    (void)ok_account_store_close(&store);
    errno = saved;
}

/* Both stores as one state. Without an administrator there are no users. */
static int open_stores(void)
{
    if (ok_account_store_open(&store) < 0)
    {
        return -1;
    }
    if (store.account.state != OK_ACCOUNT_UNCONFIGURED && ok_users_store_open(&users, store.account.name) < 0)
    {
        close_stores();
        return -1;
    }
    return 0;
}

int ac_state(int (*report)(void*, uint32_t, const char*), void* context, struct ac_failure* failure)
{
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    uint64_t start, end;
    int timed = failure && st_clock(&start) == 0;
    int result = ok_account_lock(&lock, SERVER_LOCK_MS);
    int saved = errno;
    if (failure)
    {
        failure->wait_ms = timed && st_clock(&end) == 0 && end >= start ? end - start : 0;
        failure->code = saved == ETIMEDOUT ? "lock-timeout" : "account-lock";
    }
    if (result < 0)
    {
        errno = saved;
        return -1;
    }

    const char* code = "account-store";
    result = ok_account_store_open(&store);
    if (!result && store.account.state != OK_ACCOUNT_UNCONFIGURED)
    {
        result = 1;
    }
    if (result == 1 && report)
    {
        code = "user-store";
        result = ok_users_store_open(&users, store.account.name);
        if (!result)
        {
            code = "send";
            result = report(context, 0, store.account.name);
            /* A staged addition is not a user yet. */
            for (uint32_t i = 0; !result && i < users.observed.count; ++i)
            {
                result = report(context, users.observed.entries[i].uid, users.observed.entries[i].name);
            }
            result = result < 0 ? -1 : 1;
        }
    }
    close_stores();
    ok_account_unlock(&lock);
    if (failure)
    {
        failure->code = code;
    }
    return result;
}

/* The credentials to check, as apps/login selects them. */
struct candidate
{
    int known, administrator, index, publish;
    uint32_t uid, gid;
    unsigned char salt[OK_PASSWORD_SALT_BYTES], verifier[OK_PASSWORD_VERIFIER_BYTES];
};

static int select_account(const char* name, struct candidate* c)
{
    *c = (struct candidate){.index = -1};
    if (open_stores() < 0)
    {
        return AC_FAILED;
    }
    if (store.account.state == OK_ACCOUNT_UNCONFIGURED)
    {
        return AC_UNCONFIGURED;
    }
    const int adding = users.recovering && users.recovery_kind == OK_USERS_ADD;
    c->index = ok_users_find(&users.users, name, strlen(name));
    if (c->index >= 0)
    {
        const struct ok_user* user = &users.users.entries[c->index];
        memcpy(c->salt, user->salt, sizeof(c->salt));
        memcpy(c->verifier, user->verifier, sizeof(c->verifier));
        c->uid = user->uid;
        c->gid = user->gid;
        /* An interrupted administrator transaction is the administrator's to finish first. */
        c->known = !adding && !store.recovering && store.account.state == OK_ACCOUNT_ACTIVE;
        c->publish = c->known && users.recovering && users.change_index == (uint32_t)c->index;
    }
    else
    {
        /* An unknown name costs the same derivation as the administrator's. */
        memcpy(c->salt, store.account.salt, sizeof(c->salt));
        memcpy(c->verifier, store.account.verifier, sizeof(c->verifier));
        c->administrator = c->known = !strcmp(name, store.account.name);
        c->publish = c->known && (adding || store.recovering || store.account.state == OK_ACCOUNT_PENDING);
    }
    return AC_GRANTED;
}

/* Recheck under lock after derivation, including when no rename is needed. */
static int finish_login(const char* name, const struct candidate* checked)
{
    struct candidate c;
    int result = -1;
    if (select_account(name, &c) == AC_GRANTED && c.known && c.index == checked->index && c.uid == checked->uid
        && c.gid == checked->gid && !memcmp(c.verifier, checked->verifier, sizeof(c.verifier))
        && !memcmp(c.salt, checked->salt, sizeof(c.salt)))
    {
        if (!c.publish)
        {
            result = c.administrator ? ok_account_store_confirm(&store) : ok_users_store_confirm(&users);
        }
        else if (!c.administrator)
        {
            result = ok_users_store_recover(&users);
        }
        else
        {
            result = store.recovering ? ok_account_store_recover(&store) : 0;
            if (!result && store.account.state == OK_ACCOUNT_PENDING)
            {
                struct ok_account active = store.account;
                active.state = OK_ACCOUNT_ACTIVE;
                result = ok_account_store_commit(&store, &active);
                ok_password_clear(&active, sizeof(active));
            }
            if (!result && users.recovering && users.recovery_kind == OK_USERS_ADD)
            {
                result = users.change_index < users.users.count && !ok_users_store_sync_add(&users)
                                 && !ok_login_home_prepare(&users.users.entries[users.change_index])
                             ? ok_users_store_recover(&users)
                             : -1;
            }
        }
    }
    close_stores();
    ok_password_clear(&c, sizeof(c));
    return result ? -1 : 0;
}

static int authenticate(const char* name, const unsigned char* secret, size_t size, struct ac_result* result)
{
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    struct candidate c;
    if (ok_account_lock(&lock, WORKER_LOCK_MS) < 0)
    {
        return AC_FAILED;
    }
    int verdict = select_account(name, &c);
    close_stores();
    ok_account_unlock(&lock);
    if (verdict != AC_GRANTED)
    {
        return verdict;
    }
    int verified = ok_password_verify(secret, size, c.salt, c.verifier);
    verdict = verified < 0 ? AC_FAILED : verified == 1 && c.known ? AC_GRANTED : AC_DENIED;
    if (verdict == AC_GRANTED)
    {
        if (ok_account_lock(&lock, WORKER_LOCK_MS) < 0 || finish_login(name, &c) < 0)
        {
            verdict = AC_FAILED;
        }
        ok_account_unlock(&lock);
    }
    result->uid = c.uid;
    result->gid = c.gid;
    memcpy(result->name, name, strlen(name) + 1);
    ok_password_clear(&c, sizeof(c));
    return verdict;
}

static int enroll(const char* name, const unsigned char* secret, size_t size, struct ac_result* login)
{
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    struct ok_account next = {.state = OK_ACCOUNT_PENDING};
    int verdict = AC_FAILED;
    size_t used = 0;
    if (!ok_account_name_valid(name, strlen(name)) || !ok_account_name_available(name))
    {
        return AC_NAME;
    }
    /* Refuse early; the check that counts is the one under the lock below. */
    int state = ac_state(0, 0, 0);
    if (state == 1)
    {
        return AC_CONFIGURED;
    }
    memcpy(next.name, name, strlen(name) + 1);
    while (used < sizeof(next.salt))
    {
        ssize_t count = getrandom(next.salt + used, sizeof(next.salt) - used, 0);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            return AC_FAILED;
        }
        used += (size_t)count;
    }
    if (ok_password_derive(secret, size, next.salt, next.verifier) == 0 && ok_account_lock(&lock, WORKER_LOCK_MS) == 0
        && ok_account_store_open(&store) == 0)
    {
        if (store.account.state != OK_ACCOUNT_UNCONFIGURED)
        {
            verdict = AC_CONFIGURED;
        }
        else if (ok_account_store_commit(&store, &next) == 0)
        {
            next.state = OK_ACCOUNT_ACTIVE;
            if (ok_account_store_commit(&store, &next) == 0)
            {
                verdict = AC_GRANTED;
                if (login)
                {
                    /* A staged addition still needs normal authenticated recovery. */
                    if (ok_users_store_open(&users, next.name) < 0
                        || (users.recovering && users.recovery_kind == OK_USERS_ADD))
                    {
                        verdict = AC_CONFIGURED;
                    }
                    else
                    {
                        login->uid = login->gid = 0;
                        memcpy(login->name, next.name, sizeof(login->name));
                    }
                }
            }
        }
    }
    close_stores();
    ok_account_unlock(&lock);
    ok_password_clear(&next, sizeof(next));
    return verdict;
}

pid_t ac_start(enum ss_kind kind, const char* name, const unsigned char* secret, size_t size, int* descriptor)
{
    int channel[2];
    if (pipe2(channel, O_CLOEXEC | O_NONBLOCK) < 0)
    {
        return -1;
    }
    pid_t pid = fork();
    if (pid)
    {
        int error = errno;
        close(channel[1]);
        if (pid < 0)
        {
            close(channel[0]);
        }
        else
        {
            *descriptor = channel[0];
        }
        errno = error;
        return pid;
    }
    /* No connection, no guard pipe: nothing of sessiond stays open in here. */
    pr_close_from(channel[1]);
    unsigned char copy[SS_SECRET];
    char account[SS_NAME] = {0};
    struct ac_result result = {0};
    memcpy(copy, secret, size);
    memcpy(account, name, strlen(name));
    if (kind == SS_ENROLL || kind == SS_ENROLL_LOGIN)
    {
        result.verdict = enroll(account, copy, size, kind == SS_ENROLL_LOGIN ? &result : 0);
    }
    else
    {
        result.verdict = authenticate(account, copy, size, &result);
    }
    ok_password_clear(copy, sizeof(copy));
    if (result.verdict == AC_DENIED)
    {
        const struct timespec delay = {.tv_sec = DENIAL_MS / 1000, .tv_nsec = DENIAL_MS % 1000 * 1000000L};
        nanosleep(&delay, 0);
    }
    (void)!write(channel[1], &result, sizeof(result));
    _Exit(0);
}
