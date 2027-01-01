#include "../login/home.h"
#include "../login/lock.h"
#include "../login/store.h"
#include "../login/system_users.h"
#include "../login/users_store.h"
#include "../seat/seat_transport.h"
#include "../setupd/media.h"
#include "../setupd/protocol.h"
#include "sessiond.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

enum
{
    WORKER_LOCK_MS = 30000,
    SERVER_LOCK_MS = 250,
    DENIAL_MS = 1000
};

/* The registry workspace is too large for a stack; each process uses one. */
static struct ok_account_store store = {.directory = -1};
static struct ok_users_store users;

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

static void add_user(struct ac_result* snapshot, uint32_t uid, const char* name)
{
    snapshot->users[snapshot->count].uid = uid;
    memcpy(snapshot->users[snapshot->count++].name, name, strlen(name) + 1);
}

static int ac_state(struct ac_result* snapshot, int listing)
{
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    uint64_t start, end;
    int timed = snapshot && st_clock(&start) == 0;
    int result = ok_account_lock(&lock, SERVER_LOCK_MS);
    int saved = errno;
    const char* code = saved == ETIMEDOUT ? "lock-timeout" : "account-lock";
    if (timed && st_clock(&end) == 0 && end >= start)
    {
        snapshot->wait_ms = end - start;
    }
    if (!result)
    {
        code = "account-store";
        result = ok_account_store_open(&store);
        if (!result && store.account.state != OK_ACCOUNT_UNCONFIGURED)
        {
            result = 1;
            if (listing)
            {
                code = "user-store";
                if (ok_users_store_open(&users, store.account.name) < 0)
                {
                    result = -1;
                }
                else
                {
                    add_user(snapshot, 0, store.account.name);
                    /* A staged addition is not a user yet. */
                    for (uint32_t i = 0; i < users.observed.count; ++i)
                    {
                        add_user(snapshot, users.observed.entries[i].uid, users.observed.entries[i].name);
                    }
                }
            }
        }
        saved = errno;
        close_stores();
        ok_account_unlock(&lock);
    }
    if (result < 0 && snapshot)
    {
        snapshot->error = saved;
        memcpy(snapshot->reason, code, strlen(code) + 1);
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
        c->known = (!adding || users.change_index != (uint32_t)c->index) && !store.recovering
                   && store.account.state == OK_ACCOUNT_ACTIVE;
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

/* The parent may kill this child until it grants the whole transaction. */
static int output, permission;

static int may_commit(void)
{
    char answer;
    return write(output, "C", 1) == 1 && read(permission, &answer, 1) == 1 && answer == 'C';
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
        else if (!may_commit())
        {
            result = -1;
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
                result = ok_users_store_sync_add(&users);
                if (!result && users.change_index < users.users.count)
                {
                    const struct ok_user* addition = &users.users.entries[users.change_index];
                    if (!ok_login_home_prepare(addition))
                    {
                        result = ok_users_store_recover(&users);
                    }
                    else
                    {
                        result = errno == ENOSPC && !ok_login_home_confirm_absent(addition)
                                     ? ok_users_store_cancel_add(&users)
                                     : -1;
                    }
                }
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
    /* A console password change during derivation takes precedence. */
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

/* The first start makes two accounts: the administrator, always called root,
 * and the one the user works with. */
static const char administrator_name[] = "root";

/* Select the administrator only after the user record and home are
 * durable. Until then even a crash leaves an unconfigured system. Once
 * selected, authenticated recovery only needs to publish existing files. */
static int first_user(const char* name, const struct ok_account* administrator, struct ac_result* login)
{
    struct ok_user user = {0};
    int fresh = store.account.state == OK_ACCOUNT_UNCONFIGURED;
    int verdict = fresh ? AC_FAILED : AC_CONFIGURED;
    memcpy(user.name, name, strlen(name) + 1);
    /* Both begin with one password, and deriving it takes seconds: they share
     * its verifier until one of them is changed. */
    memcpy(user.salt, administrator->salt, sizeof(user.salt));
    memcpy(user.verifier, administrator->verifier, sizeof(user.verifier));
    if (!users.recovering && !users.observed_present && !users.users.count
        && ok_login_user_next_uid(&users.users, &user.uid) == 0)
    {
        user.gid = user.uid;
        if (ok_login_home_available(&user) == 0 && ok_users_store_stage_add(&users, &user) == 0
            && users.change_index < users.users.count
            && ok_login_home_prepare(&users.users.entries[users.change_index]) == 0
            && (!fresh || !ok_account_store_commit(&store, administrator)))
        {
            if (ok_users_store_recover(&users))
            {
                ok_password_clear(&user, sizeof(user));
                return AC_CONFIGURED;
            }
            verdict = AC_GRANTED;
            if (login)
            {
                login->uid = user.uid;
                login->gid = user.gid;
                memcpy(login->name, user.name, sizeof(login->name));
            }
        }
    }
    if (verdict != AC_GRANTED)
    {
        /* A failed barrier can follow a successful rename. Inspect both
         * protected names before deciding whether rollback is still legal. */
        close_stores();
        if (!ok_account_store_open(&store))
        {
            if (fresh && store.account.state == OK_ACCOUNT_UNCONFIGURED)
            {
                (void)ok_login_discard_first(&users);
            }
            else if (
                !fresh && !ok_users_store_open(&users, store.account.name) && users.recovering
                && users.recovery_kind == OK_USERS_ADD && users.change_index < users.users.count
                && !memcmp(&user, &users.users.entries[users.change_index], sizeof(user))
                && !ok_users_store_sync_add(&users) && !ok_login_home_discard(&user)
            )
            {
                (void)ok_users_store_cancel_add(&users);
            }
        }
    }
    ok_password_clear(&user, sizeof(user));
    return verdict;
}

/* The language of the first start is the system's, which the login screen and
 * new accounts use (docs/DESKTOP_SHELL.md). A setting that is there stays. An
 * account without it is worth more than none, so nothing here fails. */
static void first_language(const char* locale)
{
    static const char directory[] = "/etc/okgui", file[] = "/etc/okgui/settings.conf", next[] = "/etc/okgui/.first";
    char text[] = "locale = en\n";
    int fd = open(file, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0 || errno != ENOENT)
    {
        if (fd >= 0)
        {
            close(fd);
        }
        return;
    }
    memcpy(text + sizeof(text) - 4, locale, 2);
    if ((mkdir(directory, 0755) < 0 && errno != EEXIST) || chmod(directory, 0755) < 0)
    {
        return;
    }
    (void)unlink(next);
    fd = open(next, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
    {
        return;
    }
    const int whole =
        write(fd, text, sizeof(text) - 1) == (ssize_t)sizeof(text) - 1 && fchmod(fd, 0644) == 0 && fsync(fd) == 0;
    close(fd);
    if (!whole || renameat(AT_FDCWD, next, AT_FDCWD, file) < 0)
    {
        (void)unlink(next);
        return;
    }
    fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0)
    {
        (void)fsync(fd);
        close(fd);
    }
}

/* On installation, the first ADD can resume only for the original
 * principal with the same verifier as the administrator. */
static int resumable(const char* name)
{
    if (store.account.state != OK_ACCOUNT_ACTIVE || strcmp(store.account.name, administrator_name)
        || users.observed_present || users.observed.count)
    {
        return 0;
    }
    if (!store.recovering && !users.recovering && !users.users.count)
    {
        return 1;
    }
    struct stat marker;
    if (lstat(SETUP_FIRST, &marker) || marker.st_uid || !S_ISREG(marker.st_mode))
    {
        return 0;
    }
    if (!users.recovering)
    {
        return !users.users.count;
    }
    const struct ok_user* first = &users.users.entries[0];
    return users.recovery_kind == OK_USERS_ADD && users.users.count == 1 && !users.change_index
           && !strcmp(first->name, name) && !memcmp(first->salt, store.account.salt, sizeof(first->salt))
           && !memcmp(first->verifier, store.account.verifier, sizeof(first->verifier));
}

static int resume_enrollment(const char* name, const unsigned char* secret, size_t size, struct ac_result* login)
{
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    struct ok_account checked;
    if (ok_account_lock(&lock, WORKER_LOCK_MS) < 0)
    {
        return AC_FAILED;
    }
    int verdict = open_stores() < 0 ? AC_FAILED : resumable(name) ? AC_GRANTED : AC_CONFIGURED;
    checked = store.account;
    close_stores();
    ok_account_unlock(&lock);
    if (verdict == AC_GRANTED)
    {
        int verified = ok_password_verify(secret, size, checked.salt, checked.verifier);
        verdict = verified == 0 ? AC_DENIED : AC_FAILED;
        if (verified == 1 && ok_account_lock(&lock, WORKER_LOCK_MS) == 0 && open_stores() == 0)
        {
            if (!resumable(name))
            {
                verdict = AC_CONFIGURED;
            }
            else if (
                !memcmp(checked.salt, store.account.salt, sizeof(checked.salt))
                && !memcmp(checked.verifier, store.account.verifier, sizeof(checked.verifier)) && may_commit()
                && (store.recovering ? ok_account_store_recover(&store) : ok_account_store_confirm(&store)) == 0
            )
            {
                if (!users.recovering)
                {
                    verdict = first_user(name, &store.account, login);
                }
                else
                {
                    struct ok_user saved = users.users.entries[0];
                    if (!ok_users_store_sync_add(&users) && !ok_login_home_prepare(&saved)
                        && !ok_users_store_recover(&users))
                    {
                        login->uid = saved.uid;
                        login->gid = saved.gid;
                        memcpy(login->name, saved.name, sizeof(saved.name));
                        verdict = AC_GRANTED;
                    }
                    ok_password_clear(&saved, sizeof(saved));
                }
            }
        }
        close_stores();
        ok_account_unlock(&lock);
    }
    ok_password_clear(&checked, sizeof(checked));
    return verdict;
}

static int enroll(
    const char* name,
    const unsigned char* secret,
    size_t size,
    const char* locale,
    struct ac_result* login
)
{
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    struct ok_account next = {.state = OK_ACCOUNT_ACTIVE};
    int verdict = AC_FAILED;
    size_t used = 0;
    if (!ok_account_name_valid(name, strlen(name)) || !ok_account_name_available(name)
        || !strcmp(name, administrator_name))
    {
        return AC_NAME;
    }
    /* Refuse early; the check that counts is the one under the lock below. */
    int state = ac_state(0, 0);
    if (state == 1)
    {
        return login ? resume_enrollment(name, secret, size, login) : AC_CONFIGURED;
    }
    memcpy(next.name, administrator_name, sizeof(administrator_name));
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
        else if (may_commit() && !ok_login_discard_first(&users) && !ok_users_store_open(&users, next.name))
        {
            verdict = first_user(name, &next, login);
            if (verdict == AC_GRANTED && *locale)
            {
                first_language(locale); /* last: the accounts need the space more */
            }
        }
    }
    close_stores();
    ok_account_unlock(&lock);
    ok_password_clear(&next, sizeof(next));
    return verdict;
}

pid_t ac_start(
    enum ss_kind kind,
    const char* name,
    const unsigned char* secret,
    size_t size,
    const char* locale,
    int* descriptor,
    int* permit
)
{
    int channel[2];
    if (pipe2(channel, O_CLOEXEC | O_NONBLOCK) < 0)
    {
        return -1;
    }
    int gate[2];
    if (pipe2(gate, O_CLOEXEC) < 0)
    {
        close(channel[0]);
        close(channel[1]);
        return -1;
    }
    pid_t pid = fork();
    if (pid)
    {
        int error = errno;
        close(channel[1]);
        close(gate[0]);
        if (pid < 0)
        {
            close(channel[0]);
            close(gate[1]);
        }
        else
        {
            *descriptor = channel[0];
            *permit = gate[1];
        }
        errno = error;
        return pid;
    }
    /* No connection, no guard pipe: nothing of sessiond stays open in here. */
    users.directory = -1;
    output = channel[1];
    permission = gate[0];
    pr_close_from(output, permission);
    unsigned char copy[SS_SECRET];
    char account[SS_NAME] = {0}, language[3] = {0};
    struct ac_result result = {0};
    memcpy(copy, secret, size);
    memcpy(account, name, strlen(name));
    if (strlen(locale) < sizeof(language))
    {
        memcpy(language, locale, strlen(locale));
    }
    struct stat marker;
    if ((kind == SS_AUTHENTICATE || kind == SS_UNLOCK) && !strcmp(account, "live") && !lstat(SETUP_SESSION, &marker)
        && S_ISREG(marker.st_mode) && !marker.st_uid)
    {
        // Only the installation kernel creates this file on the new RAM mount.
        struct ok_user live = {.name = "live", .uid = OK_USER_FIRST_UID, .gid = OK_USER_FIRST_UID};
        result.verdict = ok_login_home_prepare(&live) ? AC_FAILED : AC_GRANTED;
        result.uid = result.gid = live.uid;
        memcpy(result.name, live.name, sizeof(live.name));
    }
    else if (kind == SS_STATE)
    {
        int state = ac_state(&result, 0);
        result.verdict = state < 0 ? AC_FAILED : state ? AC_CONFIGURED : AC_UNCONFIGURED;
    }
    else if (kind == SS_USERS)
    {
        result.verdict = ac_state(&result, 1) < 0 ? AC_FAILED : AC_GRANTED;
    }
    else if (kind == SS_ENROLL || kind == SS_ENROLL_LOGIN)
    {
        result.verdict = enroll(account, copy, size, language, kind == SS_ENROLL_LOGIN ? &result : 0);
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
