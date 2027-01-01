#define SESSIOND_HOST_IMPLEMENTATION
#include "sessiond_host.h"

#include <ok/socket.h>
#include <ok/syscall.h>
#include "../../apps/init/native_control_client.h"
#include "../../apps/login/home.h"
#include "../../apps/login/lock.h"
#include "../../apps/login/store.h"
#include "../../apps/login/users_store.h"

#include <poll.h>
#include <sys/syscall.h>

#include <assert.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static const char* base(void)
{
    static char kept[128];
    if (!kept[0])
    {
        snprintf(kept, sizeof(kept), "%s", getenv("SESSIOND_HOST"));
    }
    return kept;
}

/* A guest path below the test's directory; /dev is the host's. */
static const char* in(const char* path)
{
    static char mapped[2][256];
    static unsigned turn;
    if (path[0] != '/' || !strncmp(path, "/dev/", 5))
    {
        return path;
    }
    turn ^= 1;
    snprintf(mapped[turn], sizeof(mapped[0]), "%s/root%s", base(), path);
    return mapped[turn];
}

/* The process and file owners the host cannot give: one record per ID. */
static uint32_t record(const char* kind, uint64_t key, const uint32_t* set)
{
    char path[256], text[16] = {0};
    snprintf(path, sizeof(path), "%s/%s/%llu", base(), kind, (unsigned long long)key);
    int fd = open(path, set ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0600);
    if (fd < 0)
    {
        return 0;
    }
    if (set)
    {
        dprintf(fd, "%u", *set);
    }
    else if (read(fd, text, sizeof(text) - 1) < 0)
    {
        text[0] = 0;
    }
    close(fd);
    return (uint32_t)strtoul(text, 0, 10);
}

int host_open(const char* path, int flags, ...)
{
    va_list list;
    va_start(list, flags);
    int mode = flags & O_CREAT ? va_arg(list, int) : 0;
    va_end(list);
    return open(!strcmp(path, "/proc") || !strncmp(path, "/proc/", 6) ? path : in(path), flags, mode);
}

int host_mkdir(const char* path, mode_t mode)
{
    return mkdir(in(path), mode);
}

int host_rmdir(const char* path)
{
    return rmdir(in(path));
}

int host_unlink(const char* path)
{
    return unlink(in(path));
}

int host_renameat(int from, const char* path, int to, const char* name)
{
    char source[512];
    snprintf(source, sizeof(source), "%s", *path == '/' ? in(path) : path); /* in() has one buffer */
    return renameat(from, source, to, *name == '/' ? in(name) : name);
}

int host_chdir(const char* path)
{
    return chdir(in(path));
}

int host_chmod(const char* path, mode_t mode)
{
    return chmod(in(path), mode);
}

int host_chown(const char* path, uid_t uid, gid_t gid)
{
    struct stat st;
    (void)gid;
    if (lstat(in(path), &st) < 0)
    {
        return -1;
    }
    record("owner", st.st_ino, &uid);
    return 0;
}

static int owned(int result, struct stat* st)
{
    if (!result)
    {
        st->st_uid = st->st_gid = record("owner", st->st_ino, 0);
    }
    return result;
}

int host_fstat(int fd, struct stat* st)
{
    return owned(fstat(fd, st), st);
}

int host_stat(const char* path, struct stat* st)
{
    return owned(stat(in(path), st), st);
}

int host_lstat(const char* path, struct stat* st)
{
    return owned(lstat(in(path), st), st);
}

int host_execve(const char* path, char* const arguments[], char* const environment[])
{
    return execve(in(path), arguments, environment);
}

int host_setresuid(uid_t r, uid_t e, uid_t s)
{
    if (r != e || e != s)
    {
        errno = EINVAL;
        return -1;
    }
    record("uid", (uint64_t)getpid(), &r);
    return 0;
}

int host_setresgid(gid_t r, gid_t e, gid_t s)
{
    if (r != e || e != s)
    {
        errno = EINVAL;
        return -1;
    }
    record("gid", (uint64_t)getpid(), &r);
    return 0;
}

int host_getresuid(uid_t* r, uid_t* e, uid_t* s)
{
    *r = *e = *s = record("uid", (uint64_t)getpid(), 0);
    return 0;
}

int host_getresgid(gid_t* r, gid_t* e, gid_t* s)
{
    *r = *e = *s = record("gid", (uint64_t)getpid(), 0);
    return 0;
}

ssize_t host_getdents64(int fd, void* buffer, size_t size)
{
    return syscall(SYS_getdents64, fd, buffer, size);
}

/* okcrt's sockets */

static struct sockaddr_un host_address(const struct ok_sockaddr_un* a)
{
    struct sockaddr_un h = {.sun_family = AF_UNIX};
    snprintf(h.sun_path, sizeof(h.sun_path), "%s", in(a->path));
    return h;
}

int ok_socket(int domain, int type, int protocol)
{
    (void)domain;
    return socket(
        AF_UNIX,
        SOCK_STREAM | (type & OK_SOCK_NONBLOCK ? SOCK_NONBLOCK : 0) | (type & OK_SOCK_CLOEXEC ? SOCK_CLOEXEC : 0),
        protocol
    );
}

int ok_socketpair(int domain, int type, int protocol, int descriptors[2])
{
    (void)domain;
    return socketpair(
        AF_UNIX,
        SOCK_STREAM | (type & OK_SOCK_NONBLOCK ? SOCK_NONBLOCK : 0) | (type & OK_SOCK_CLOEXEC ? SOCK_CLOEXEC : 0),
        protocol,
        descriptors
    );
}

int ok_bind(int fd, const struct ok_sockaddr_un* a, ok_socklen_t length)
{
    struct sockaddr_un h = host_address(a);
    (void)length;
    return bind(fd, (struct sockaddr*)&h, sizeof(h));
}

int ok_listen(int fd, int backlog)
{
    return listen(fd, backlog);
}

int ok_connect(int fd, const struct ok_sockaddr_un* a, ok_socklen_t length)
{
    struct sockaddr_un h = host_address(a);
    (void)length;
    return connect(fd, (struct sockaddr*)&h, sizeof(h));
}

int ok_accept4(int fd, struct ok_sockaddr_un* a, ok_socklen_t* length, int flags)
{
    (void)a;
    (void)length;
    (void)flags;
    return accept4(fd, 0, 0, SOCK_NONBLOCK | SOCK_CLOEXEC);
}

int ok_getsockopt(int fd, int level, int option, void* value, ok_socklen_t* length)
{
    struct ucred peer;
    socklen_t size = sizeof(peer);
    (void)level;
    (void)option;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) < 0)
    {
        return -1;
    }
    struct ok_ucred out = {.pid = peer.pid, .uid = record("uid", (uint64_t)peer.pid, 0)};
    out.gid = out.uid;
    memcpy(value, &out, sizeof(out));
    *length = sizeof(out);
    return 0;
}

int host_pipe_transport;
int host_send_result = -2;
int host_sends;

ssize_t ok_sendmsg(int fd, const struct ok_msghdr* m, int flags)
{
    const struct ok_iovec* v = (const struct ok_iovec*)m->vectors;
    (void)flags;
    if (host_send_result >= -1)
    {
        ++host_sends;
        errno = host_send_result < 0 ? EPIPE : ENOENT;
        return host_send_result;
    }
    if (host_pipe_transport)
    {
        return write(fd, (const void*)v->base, v->length);
    }
    return send(fd, (const void*)v->base, v->length, MSG_DONTWAIT | MSG_NOSIGNAL);
}

ssize_t ok_recvmsg(int fd, struct ok_msghdr* m, int flags)
{
    const struct ok_iovec* v = (const struct ok_iovec*)m->vectors;
    (void)flags;
    m->flags = 0;
    m->control_length = 0;
    return recv(fd, (void*)v->base, v->length, MSG_DONTWAIT);
}

/* PID1: records the request and answers what the test put there. */
int nc_exchange_until(const char* request, size_t size, struct nc_buffer* reply, uint64_t deadline)
{
    (void)deadline;
    char path[256], answer[32] = "0";
    snprintf(path, sizeof(path), "%s/power", base());
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0 || write(fd, request, size) != (ssize_t)size)
    {
        return -1;
    }
    close(fd);
    snprintf(path, sizeof(path), "%s/power-answer", base());
    fd = open(path, O_RDONLY);
    if (fd >= 0)
    {
        (void)!read(fd, answer, sizeof(answer) - 1);
        close(fd);
    }
    errno = EIO;
    if (!strcmp(answer, "no-poweroff"))
    {
        if (!memmem(request, size, "POWEROFF", 8))
        {
            return 0;
        }
        nc_text(reply, NC_PREFIX "ERROR code=unsupported\nEND\n");
        return 1;
    }
    return atoi(answer);
}

/* Account stand-ins use one tag for the test password and one for the others.
 * test_account_store.py covers the stores and test_native_accounts.py PBKDF2. */
int ok_account_lock(struct ok_account_lock* lock, uint32_t timeout_ms)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/lock-timeout", base());
    if (!access(path, F_OK))
    {
        usleep(timeout_ms * 1000);
        errno = ETIMEDOUT;
        return -1;
    }
    snprintf(path, sizeof(path), "%s/stall", base());
    if (access(path, F_OK) == 0)
    {
        snprintf(path, sizeof(path), "%s/waiting", base());
        FILE* file = fopen(path, "w");
        fprintf(file, "%d", getpid());
        fclose(file);
        sleep(10);
    }
    lock->directory = 1;
    return 0;
}

void ok_account_unlock(struct ok_account_lock* lock)
{
    lock->directory = -1;
}

static void keep(unsigned char out[OK_PASSWORD_VERIFIER_BYTES], const char* text)
{
    memset(out, 0, OK_PASSWORD_VERIFIER_BYTES);
    memcpy(out, text, strlen(text));
}

int ok_account_store_open(struct ok_account_store* store)
{
    char path[256];
    memset(store, 0, sizeof(*store));
    snprintf(path, sizeof(path), "%s/account-next", base());
    int fd = open(path, O_RDONLY);
    store->recovering = fd >= 0;
    if (fd < 0)
    {
        snprintf(path, sizeof(path), "%s/account", base());
        fd = open(path, O_RDONLY);
    }
    if (fd < 0)
    {
        return errno == ENOENT ? 0 : -1;
    }
    int whole = read(fd, &store->account, sizeof(store->account)) == (ssize_t)sizeof(store->account);
    close(fd);
    return whole ? 0 : -1;
}

int ok_account_store_commit(struct ok_account_store* store, const struct ok_account* next)
{
    char path[256];
    if (next->state != OK_ACCOUNT_ACTIVE || store->account.state == OK_ACCOUNT_ACTIVE)
    {
        return -1;
    }
    snprintf(path, sizeof(path), "%s/full-root", base());
    if (!access(path, F_OK))
    {
        errno = ENOSPC;
        return -1;
    }
    /* Cut between the staged record and its publication. */
    snprintf(path, sizeof(path), "%s/fail-active", base());
    const int cut = !access(path, F_OK);
    snprintf(path, sizeof(path), cut ? "%s/account-next" : "%s/account", base());
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, next, sizeof(*next)) != (ssize_t)sizeof(*next))
    {
        return -1;
    }
    close(fd);
    if (cut)
    {
        return -1;
    }
    store->account = *next;
    return 0;
}

int ok_account_store_confirm(struct ok_account_store* store)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/fail-account-sync", base());
    return store->account.state == OK_ACCOUNT_ACTIVE && access(path, F_OK) < 0 ? 0 : -1;
}

int ok_users_store_confirm(struct ok_users_store* store)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/fail-users-sync", base());
    return store->observed.count && access(path, F_OK) < 0 ? 0 : -1;
}

int ok_account_store_recover(struct ok_account_store* store)
{
    char from[256], to[256];
    snprintf(from, sizeof(from), "%s/account-next", base());
    snprintf(to, sizeof(to), "%s/account", base());
    if (!store->recovering || rename(from, to))
    {
        return -1;
    }
    store->recovering = 0;
    return 0;
}

int ok_account_store_close(struct ok_account_store* store)
{
    store->directory = -1;
    return 0;
}

int ok_users_store_open(struct ok_users_store* store, const char* administrator)
{
    (void)administrator;
    char path[256];
    snprintf(path, sizeof(path), "%s/bad-users", base());
    if (!access(path, F_OK))
    {
        errno = EIO;
        return -1;
    }
    memset(store, 0, sizeof(*store));
    snprintf(path, sizeof(path), "%s/users", base());
    int fd = open(path, O_RDONLY);
    if (fd >= 0)
    {
        const int whole = read(fd, &store->users, sizeof(store->users)) == (ssize_t)sizeof(store->users);
        close(fd);
        if (!whole)
        {
            return -1;
        }
    }
    store->observed = store->users;
    snprintf(path, sizeof(path), "%s/staged-add", base());
    if (!access(path, F_OK))
    {
        store->observed.count = 0;
        store->recovering = 1;
        store->recovery_kind = OK_USERS_ADD;
    }
    return 0;
}

/* One file holds the published and the staged registry: `staged-add` says which. */
int ok_users_store_stage_add(struct ok_users_store* store, const struct ok_user* user)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/fail-add", base());
    if (store->recovering || !access(path, F_OK))
    {
        return -1;
    }
    store->change_index = store->users.count;
    store->users.entries[store->users.count++] = *user;
    snprintf(path, sizeof(path), "%s/users", base());
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, &store->users, sizeof(store->users)) != (ssize_t)sizeof(store->users) || close(fd))
    {
        return -1;
    }
    snprintf(path, sizeof(path), "%s/staged-add", base());
    fd = open(path, O_WRONLY | O_CREAT, 0600);
    if (fd < 0)
    {
        return -1;
    }
    close(fd);
    store->recovering = 1;
    store->recovery_kind = OK_USERS_ADD;
    return 0;
}

int ok_login_user_next_uid(const struct ok_users* users, uint32_t* uid)
{
    *uid = OK_USER_FIRST_UID + users->count;
    return 0;
}

int ok_users_store_cancel_add(struct ok_users_store* store)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/staged-add", base());
    if (!store->recovering || unlink(path))
    {
        return -1;
    }
    snprintf(path, sizeof(path), "%s/users", base());
    return unlink(path);
}

int ok_login_home_discard(const struct ok_user* user)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/prepared-%s", base(), user->name);
    return rmdir(path) && errno != ENOENT ? -1 : 0;
}

int ok_login_home_confirm_absent(const struct ok_user* user)
{
    return ok_login_home_available(user);
}

int ok_login_home_available(const struct ok_user* user)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/prepared-%s", base(), user->name);
    return access(path, F_OK) < 0 ? 0 : -1;
}

int ok_users_store_sync_add(struct ok_users_store* store)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/fail-stage", base());
    return store->recovering && access(path, F_OK) < 0 ? 0 : -1;
}

int ok_users_store_recover(struct ok_users_store* store)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/fail-stage-publish", base());
    if (!access(path, F_OK))
    {
        return -1;
    }
    snprintf(path, sizeof(path), "%s/staged-add", base());
    return store->recovering ? unlink(path) : -1;
}

int ok_users_store_close(struct ok_users_store* store)
{
    store->directory = -1;
    return 0;
}

int ok_users_find(const struct ok_users* users, const char* name, size_t size)
{
    for (uint32_t i = 0; i < users->count; ++i)
    {
        if (size == strlen(users->entries[i].name) && !memcmp(name, users->entries[i].name, size))
        {
            return (int)i;
        }
    }
    return -1;
}

int ok_account_name_valid(const char* name, size_t size)
{
    (void)name;
    return size > 0;
}

int ok_login_home_prepare(const struct ok_user* user)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/prepared-%s", base(), user->name);
    char full[256];
    snprintf(full, sizeof(full), "%s/full-home", base());
    if (!access(full, F_OK))
    {
        errno = ENOSPC;
        return -1;
    }
    return mkdir(path, 0700) && errno != EEXIST ? -1 : 0;
}

int ok_login_home_enter(const char* name, uint32_t uid, uint32_t gid)
{
    char path[64];
    snprintf(path, sizeof(path), "/home/%s", name);
    return host_setresgid(gid, gid, gid) || host_setresuid(uid, uid, uid) || host_chdir(path) ? -1 : 0;
}

/* With `linger` present a child that is done takes its time to be gone, as on
   a loaded guest: whoever waits for the exit instead of the result shows. */
_Noreturn void host_exit(int status)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/linger", base());
    if (status == 0 && access(path, F_OK) == 0)
    {
        usleep(500000);
    }
    _Exit(status);
}

/* A check takes a while, as PBKDF2 does; "crash" ends the worker mid-way. */
int ok_password_derive(
    const void* password,
    size_t size,
    const unsigned char salt[OK_PASSWORD_SALT_BYTES],
    unsigned char result[OK_PASSWORD_VERIFIER_BYTES]
)
{
    (void)salt;
    char path[256];
    snprintf(path, sizeof(path), "%s/derivations", base());
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0 || write(fd, "+", 1) != 1 || close(fd))
    {
        return -1;
    }
    usleep(300000);
    /* A console commit between the early check and the writer lock. */
    snprintf(path, sizeof(path), "%s/concurrent", base());
    if (!access(path, F_OK))
    {
        char account[256];
        snprintf(account, sizeof(account), "%s/account", base());
        if (rename(path, account))
        {
            return -1;
        }
    }
    if (size == 5 && !memcmp(password, "crash", 5))
    {
        kill(getpid(), SIGKILL);
    }
    keep(result, size == 2 && !memcmp(password, "hi", 2) ? "right" : "other");
    return 0;
}

int ok_password_verify(
    const void* password,
    size_t size,
    const unsigned char salt[OK_PASSWORD_SALT_BYTES],
    const unsigned char expected[OK_PASSWORD_VERIFIER_BYTES]
)
{
    unsigned char derived[OK_PASSWORD_VERIFIER_BYTES];
    if (ok_password_derive(password, size, salt, derived))
    {
        return -1;
    }
    char path[256];
    snprintf(path, sizeof(path), "%s/change", base());
    if (access(path, F_OK) == 0)
    {
        struct ok_account_store store;
        ok_account_store_open(&store);
        store.account.verifier[0] ^= 1;
        snprintf(path, sizeof(path), "%s/account", base());
        FILE* file = fopen(path, "wb");
        fwrite(&store.account, sizeof(store.account), 1, file);
        fclose(file);
    }
    return !memcmp(derived, expected, sizeof(derived));
}

void ok_password_clear(void* memory, size_t size)
{
    explicit_bzero(memory, size);
}

/* A host SIGCHLD wakes the same poll as the clients. Only waitpid reaps. */
static int events[2];

static void notify_exit(int number)
{
    (void)number;
    int saved = errno;
    (void)!write(events[1], "x", 1);
    errno = saved;
}

/* Process jobs: one leader each, found again by its kernel session. */
enum
{
    HOST_JOBS = 8
};

static struct
{
    int fd;
    pid_t leader;
} host_jobs[HOST_JOBS];

/* Signals the live processes of the leader's session and counts them. */
static unsigned host_members(pid_t leader, int sig)
{
    unsigned live = 0;
    DIR* directory = opendir("/proc");
    struct dirent* entry;
    while (leader > 0 && directory && (entry = readdir64(directory)))
    {
        char path[300], line[512], state;
        int pid = atoi(entry->d_name), parent, group, session;
        if (pid <= 0)
        {
            continue;
        }
        snprintf(path, sizeof(path), "/proc/%s/stat", entry->d_name);
        FILE* file = fopen(path, "r");
        const char* end = file && fgets(line, sizeof(line), file) ? strrchr(line, ')') : NULL;
        if (file)
        {
            fclose(file);
        }
        if (!end || sscanf(end + 1, " %c %d %d %d", &state, &parent, &group, &session) != 4 || state == 'Z'
            || (pid != leader && session != leader))
        {
            continue;
        }
        ++live;
        if (sig)
        {
            kill(pid, sig);
        }
    }
    if (directory)
    {
        closedir(directory);
    }
    return live;
}

/* The descriptor is a pipe to a process that ends the job once it closes. */
static long host_job_create(long flags)
{
    int channel[2];
    if (flags != OK_JOB_KILL_ON_CLOSE)
    {
        return -EINVAL;
    }
    if (pipe2(channel, O_CLOEXEC) < 0)
    {
        return -errno;
    }
    pid_t child = fork();
    if (!child)
    {
        if (fork())
        {
            _Exit(0);
        }
        setsid();
        for (int fd = 0; fd < 1024; ++fd)
        {
            if (fd != channel[0])
            {
                close(fd);
            }
        }
        pid_t leader = 0, next;
        while (read(channel[0], &next, sizeof(next)) == sizeof(next))
        {
            leader = next;
        }
        while (host_members(leader, SIGKILL))
        {
            usleep(10000);
        }
        _Exit(0);
    }
    assert(child > 0 && waitpid(child, NULL, 0) == child);
    close(channel[0]);
    for (unsigned i = 0; i < HOST_JOBS; ++i)
    {
        /* Closing does not come through here: its number is free again. */
        if (!host_jobs[i].leader || host_jobs[i].fd == channel[1])
        {
            host_jobs[i].fd = channel[1];
            host_jobs[i].leader = -1;
            return channel[1];
        }
    }
    abort();
}

static long host_job(long number, long fd, long b, long c)
{
    for (unsigned i = 0; i < HOST_JOBS; ++i)
    {
        if (!host_jobs[i].leader || host_jobs[i].fd != fd)
        {
            continue;
        }
        if (number == OK_SYS_JOB_FORK)
        {
            pid_t pid = fork();
            // A short-lived pr_add child must not replace the monitored session leader.
            if (pid > 0 && host_jobs[i].leader < 0)
            {
                host_jobs[i].leader = pid;
                assert(write((int)fd, &pid, sizeof(pid)) == sizeof(pid));
            }
            else if (!pid)
            {
                close((int)fd);
            }
            return pid < 0 ? -errno : pid;
        }
        if (number == OK_SYS_JOB_SIGNAL)
        {
            assert(b == SIGTERM || b == SIGKILL);
            host_members(host_jobs[i].leader, (int)b);
            return 0;
        }
        assert(c == sizeof(struct ok_job_info));
        *(struct ok_job_info*)b = (struct ok_job_info){.live = host_members(host_jobs[i].leader, 0)};
        return 0;
    }
    return -EBADF;
}

long ok_syscall6(long number, long a, long b, long c, long d, long e, long f)
{
    if (number == OK_SYS_JOB_CREATE)
    {
        assert(!b && !c && !d && !e && !f);
        return host_job_create(a);
    }
    if (number == OK_SYS_JOB_FORK || number == OK_SYS_JOB_SIGNAL || number == OK_SYS_JOB_QUERY)
    {
        assert(!d && !e && !f && (number == OK_SYS_JOB_QUERY || !c));
        return host_job(number, a, b, c);
    }
    if (number != 1036 || a || b || c || d || e || f)
    {
        return -EINVAL;
    }
    struct sigaction action = {.sa_handler = notify_exit, .sa_flags = SA_NOCLDSTOP | SA_RESTART};
    sigemptyset(&action.sa_mask);
    if (pipe2(events, O_NONBLOCK | O_CLOEXEC) < 0 || sigaction(SIGCHLD, &action, 0) < 0)
    {
        return -errno;
    }
    return events[0];
}

int host_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    int watched = count >= 2 && fds[1].fd == events[0] && fds[1].events == POLLIN;
    if (watched && timeout < 0)
    {
        (void)!write(1, "idle wait\n", 10);
    }
    int result = poll(fds, count, timeout);
    if (watched && result > 0 && fds[1].revents)
    {
        char buffer[128];
        (void)!read(events[0], buffer, sizeof(buffer));
    }
    return result;
}

long ok_syscall1(long number, long value)
{
    return number == OK_SYS_UMASK ? (long)umask((mode_t)value) : -ENOSYS;
}

long ok_syscall_ret(long result)
{
    if (result < 0)
    {
        errno = (int)-result;
        return -1;
    }
    return result;
}
