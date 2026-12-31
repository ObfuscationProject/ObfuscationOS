/*
 * admind: one command as the administrator, for a user who knows the
 * administrator's password, or a password change (docs/ADMIN.md).
 *
 * No program of the system has a set-id bit. bin/admin asks for the password
 * and sends it here; who asks is what the kernel says (SO_PEERCRED). A worker
 * per connection checks it and starts the command as a process of its own
 * kernel session on a terminal that admin opened, in a kernel job of its own.
 * The job ends with the command, with the connection and with the worker, so
 * nothing that ran as root outlives the window it was started in.
 */
#include <ok/syscall.h>
#include "../init/native_control_client.h"
#include "../lib/child_events.h"
#include "../lib/startup.h"
#include "../logging/logging.h"
#include "../login/lock.h"
#include "../login/store.h"
#include "../login/system_users.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "change.h"
#include "command.h"
#include "protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>
#include <termios.h>

#ifndef SIGPIPE
#define SIGPIPE 13
#endif

enum
{
    WORKERS = 16,
    WORKERS_PER_USER = 4,
    REQUEST_MS = 5000,
    LOCK_MS = 30000,
    DENIAL_MS = 1000,
    HANGUP_MS = 3000,
    ACCEPT_RETRY_MS = 250
};

static struct
{
    pid_t pid; /* 0: free */
    uint32_t uid;
} workers[WORKERS];

static void event(const char* name, uint32_t uid, const char* key, const char* value)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_ADMIN event=");
    text_add(&t, name);
    text_kv(&t, "uid", uid);
    text_ks(&t, key, value);
    text_add(&t, "\n");
    (void)text_emit(STDOUT_FILENO, &t);
}

static void pause_ms(long milliseconds)
{
    const struct timespec delay = {.tv_sec = milliseconds / 1000, .tv_nsec = milliseconds % 1000 * 1000000L};
    (void)nanosleep(&delay, 0);
}

static void answer(int fd, enum ad_kind kind, uint32_t value, const char* code)
{
    struct ad_message m = {.kind = kind, .value = value};
    char line[AD_LINE];
    if (code)
    {
        memcpy(m.code, code, strlen(code) + 1);
    }
    const size_t size = ad_encode(&m, line);
    uint64_t now;
    if (st_clock(&now) == 0)
    {
        (void)st_send_all(fd, line, size, now + REQUEST_MS); /* a client that is gone needs no answer */
    }
}

/* ---- the worker ----------------------------------------------------------------- */

static struct ok_account_store store = {.directory = -1};

/* The administrator's credentials, read under the lock. An interrupted change
 * is completed by a login, not here. */
static int credentials(unsigned char* salt, unsigned char* verifier, int confirm)
{
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    int result = -1;
    if (ok_account_lock(&lock, LOCK_MS) == 0 && ok_account_store_open(&store) == 0
        && store.account.state == OK_ACCOUNT_ACTIVE && !store.recovering
        && (!confirm || ok_account_store_confirm(&store) == 0))
    {
        memcpy(salt, store.account.salt, OK_PASSWORD_SALT_BYTES);
        memcpy(verifier, store.account.verifier, OK_PASSWORD_VERIFIER_BYTES);
        result = 0;
    }
    (void)ok_account_store_close(&store);
    ok_account_unlock(&lock);
    return result;
}

/* 1 granted, 0 denied, -1 the accounts cannot be read. */
static int check(const unsigned char* secret, size_t size)
{
    unsigned char salt[2][OK_PASSWORD_SALT_BYTES], verifier[2][OK_PASSWORD_VERIFIER_BYTES];
    int result = credentials(salt[0], verifier[0], 0);
    if (!result)
    {
        result = ok_password_verify(secret, size, salt[0], verifier[0]);
    }
    /* The password may have been changed during the derivation. */
    if (result == 1)
    {
        result =
            credentials(salt[1], verifier[1], 1) < 0
                ? -1
                : !memcmp(salt[0], salt[1], sizeof(salt[0])) && !memcmp(verifier[0], verifier[1], sizeof(verifier[0]));
    }
    ok_password_clear(salt, sizeof(salt));
    ok_password_clear(verifier, sizeof(verifier));
    return result;
}

/* Up to size bytes; what is there before the deadline. 0 at the end, -1. */
static ssize_t receive(int fd, char* bytes, size_t size, uint64_t deadline)
{
    for (;;)
    {
        uint64_t now;
        if (st_clock(&now) < 0 || now >= deadline)
        {
            errno = ETIMEDOUT;
            return -1;
        }
        struct pollfd wait = {.fd = fd, .events = POLLIN};
        const int ready = poll(&wait, 1, (int)(deadline - now));
        if (st_clock(&now) < 0 || now >= deadline)
        {
            continue; /* what came too late is not taken */
        }
        if (ready < 0 && errno != EINTR && errno != ENOMEM && errno != EAGAIN)
        {
            return -1;
        }
        const ssize_t count = ready > 0 ? st_receive(fd, bytes, size) : -1;
        if (count >= 0 || (ready > 0 && errno != EAGAIN && errno != EINTR))
        {
            return count;
        }
        if (ready < 0)
        {
            pause_ms(50);
        }
    }
}

/* One line, and nothing after it that the caller has not asked for: a byte at
 * a time only for RUN, whose strings follow at once. */
static int request(int fd, struct ad_message* m, int single)
{
    char line[AD_LINE];
    size_t used = 0;
    uint64_t now;
    int result = -1;
    if (st_clock(&now) < 0)
    {
        return -1;
    }
    while (used < sizeof(line))
    {
        const ssize_t count = receive(fd, line + used, single ? 1 : sizeof(line) - used, now + REQUEST_MS);
        if (count <= 0)
        {
            break;
        }
        used += (size_t)count;
        if (line[used - 1] == '\n')
        {
            result = ad_parse(line, used, m);
            break;
        }
    }
    ok_password_clear(line, sizeof(line));
    return result;
}

/* The caller's own terminal, not yet anyone's controlling one. */
static int terminal_open(uint32_t number, uint32_t uid)
{
    struct text_line path;
    struct stat s;
    text_reset(&path);
    text_u64(text_add(&path, "/dev/pts/"), number);
    path.bytes[path.size] = 0;
    const int fd = open(path.bytes, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    if (fstat(fd, &s) < 0 || !S_ISCHR(s.st_mode) || s.st_uid != uid)
    {
        close(fd);
        errno = EACCES;
        return -1;
    }
    return fd;
}

static void child_failed(const char* what)
{
    (void)!write(STDERR_FILENO, "admin: ", 7);
    perror(what);
    _Exit(126);
}

static void command(int terminal, char* const* strings)
{
    static const int defaults[] =
        {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGCHLD, SIGCONT, SIGTSTP, SIGTTIN, SIGTTOU, SIGWINCH, SIGPIPE};
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); ++i)
    {
        (void)signal(defaults[i], SIG_DFL);
    }
    if (setsid() != getpid() || ioctl(terminal, TIOCSCTTY, 0) < 0 || tcgetsid(terminal) != getpid())
    {
        _Exit(126);
    }
    for (int fd = 0; fd < 3; ++fd)
    {
        if (dup2(terminal, fd) < 0)
        {
            _Exit(126);
        }
    }
    for (int fd = 3; fd < OK_SDK_MAX_PROCESS_FDS; ++fd)
    {
        close(fd);
    }
    if (chdir(strings[AD_DIRECTORY]) < 0)
    {
        child_failed(strings[AD_DIRECTORY]);
    }
    if (ok_syscall_ret(ok_syscall1(OK_SYS_UMASK, 0022)) < 0)
    {
        child_failed("umask");
    }
    _Exit(ad_execute(strings + AD_COMMAND, strings[AD_TERM]));
}

static int shell_status(int status)
{
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* Until the command ends (its status) or the client is gone (-1). */
static int supervise(int fd, int children, pid_t pid)
{
    uint64_t now, deadline = 0;
    int status;
    for (;;)
    {
        const pid_t ended = waitpid(pid, &status, WNOHANG);
        if (ended == pid)
        {
            return deadline ? -1 : shell_status(status);
        }
        if ((ended < 0 && errno != EINTR) || st_clock(&now) < 0 || (deadline && now >= deadline))
        {
            return -1;
        }
        struct pollfd wait[2] = {{.fd = children, .events = POLLIN}, {.fd = fd, .events = POLLIN}};
        const int ready = poll(wait, deadline ? 1 : 2, deadline ? (int)(deadline - now) : -1);
        if (ready < 0)
        {
            if (errno != EINTR)
            {
                pause_ms(50);
            }
            continue;
        }
        /* The client has nothing more to say: a byte or its end is the end. */
        if (!deadline && wait[1].revents)
        {
            if (st_clock(&now) < 0) /* the wait was long */
            {
                return -1;
            }
            (void)kill(-pid, SIGHUP);
            (void)kill(-pid, SIGCONT);
            deadline = now + HANGUP_MS;
        }
    }
}

static void run(int fd, uint32_t uid, const struct ad_message* m, char* const* strings)
{
    const int children = child_events_open();
    const int terminal = terminal_open(m->value, uid);
    if (terminal < 0)
    {
        event("refused", uid, "reason", "terminal");
        answer(fd, AD_ERROR, 0, "terminal");
        return;
    }
    const int job = (int)ok_syscall_ret(ok_syscall6(OK_SYS_JOB_CREATE, OK_JOB_KILL_ON_CLOSE, 0, 0, 0, 0, 0));
    const pid_t pid =
        children < 0 || job < 0 ? -1 : (pid_t)ok_syscall_ret(ok_syscall6(OK_SYS_JOB_FORK, job, 0, 0, 0, 0, 0));
    if (pid < 0)
    {
        event("refused", uid, "reason", "start");
        answer(fd, AD_ERROR, 0, "failed");
        return;
    }
    if (!pid)
    {
        command(terminal, strings);
    }
    close(terminal);
    const int status = supervise(fd, children, pid);
    /* What the command left running ends here. */
    close(job);
    event("ended", uid, "by", status < 0 ? "client" : "command");
    if (status >= 0)
    {
        answer(fd, AD_EXIT, (uint32_t)status, 0);
    }
}

/* A control is one request to a fixed local service. No command interpreter. */
static const char* forward_control(const char* control)
{
    char line[SP_LINE], buffer[2 * SP_LINE];
    size_t size = strlen(control), used = 0;
    if (size >= sizeof(line))
    {
        return "failed";
    }
    memcpy(line, control, size);
    line[size++] = '\n';
    struct nc_request request = nc_parse(line, size);
    if (request.operation == NC_START || request.operation == NC_STOP)
    {
        if (request.operation == NC_STOP)
        {
            /* Keep the desktop restart path and PID 1's recovery console available. */
            static const char* const required[] =
                {"admind", "sessiond", "seatd", "devd", "compositor", "console", "init", "pid1"};
            for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i)
            {
                if (!strcmp(request.service, required[i]))
                {
                    return "required";
                }
            }
        }
        struct nc_buffer reply;
        int result = nc_exchange(line, size, &reply);
        return result < 0 ? "uncertain" : result ? "failed" : 0;
    }
    const char* path = !strncmp(control, "OKN1 ", 5)                                          ? "/run/netd.sock"
                       : !strncmp(control, "OKT1 ZONE ", 10) || !strcmp(control, "OKT1 SYNC") ? "/run/timed.sock"
                       : !strncmp(control, "OKR1 DNS ", 9)                                    ? "/run/resolved.sock"
                                                                                              : 0;
    if (!path)
    {
        return "failed";
    }
    uint64_t now, start;
    if (st_clock(&start) < 0)
    {
        return "failed";
    }
    /* A service queues one client. Another one waits for that place. */
    int fd;
    while ((fd = st_connect_to(path)) < 0)
    {
        if (errno != EAGAIN || st_clock(&now) < 0 || now - start >= 1500)
        {
            return "failed";
        }
        pause_ms(10);
    }
    const char* error = "failed";
    if (!st_clock(&now) && !st_send_all(fd, line, size, now + 1500))
    {
        /* A lost acknowledgement cannot rule out a completed change. */
        /* A time zone is on the disk before its answer comes. */
        const unsigned wait = strncmp(control, "OKT1 ZONE ", 10) ? 1500 : 10000;
        int length = st_read_line(fd, buffer, &used, line, now + wait);
        error = "uncertain";
        if (length >= 5 && !used && !memcmp(line, control, 5))
        {
            if (length == 8 && !memcmp(line + 5, "OK\n", 3))
            {
                error = 0;
            }
            else if (length == 11 && !memcmp(line + 5, "ERROR\n", 6))
            {
                error = "failed";
            }
        }
    }
    close(fd);
    return error;
}

_Static_assert(AD_LOG_MAX == LG_LIMIT, "one generation of the service log");

static int log_directory(int parent, const char* name, int private)
{
    int dir = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (dir >= 0
        && (fstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid || st.st_gid || (st.st_mode & 07022)
            || (private && (st.st_mode & 07777) != 0700)))
    {
        close(dir);
        return -1;
    }
    return dir;
}

static void log_snapshot(int client, int previous)
{
    static char reply[AD_LOG_HEADER + AD_LOG_MAX] = "LOG1";
    int var = log_directory(AT_FDCWD, "/var", 0);
    int dir = var < 0 ? -1 : log_directory(var, "log", 1);
    int fd =
        dir < 0 ? -1 : openat(dir, previous ? LG_PREVIOUS : LG_CURRENT, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (dir >= 0)
    {
        close(dir);
    }
    if (var >= 0)
    {
        close(var);
    }
    struct stat st;
    int valid = fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid && !st.st_gid
                && (st.st_mode & 07777) == 0600 && st.st_nlink == 1 && st.st_size >= 0 && st.st_size <= AD_LOG_MAX;
    size_t used = 0;
    while (valid && used < (size_t)st.st_size)
    {
        ssize_t n = read(fd, reply + AD_LOG_HEADER + used, (size_t)st.st_size - used);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            valid = 0;
            break;
        }
        used += (size_t)n;
    }
    if (fd >= 0)
    {
        close(fd);
    }
    uint64_t now;
    if (valid && !st_clock(&now))
    {
        reply[4] = (char)(used >> 8);
        reply[5] = (char)used;
        (void)st_send_all(client, reply, AD_LOG_HEADER + used, now + REQUEST_MS);
    }
    else
    {
        answer(client, AD_ERROR, 0, "log");
    }
    ok_password_clear(reply + AD_LOG_HEADER, used);
}

static void serve(int fd, uint32_t uid)
{
    static char bytes[AD_BYTES];
    static char* strings[AD_STRINGS + 1];
    struct ad_message m = {0};
    uint64_t now;
    size_t used = 0;
    int parsed = request(fd, &m, 0);
    if (!parsed && m.kind == AD_DISKS && uid >= OK_USER_FIRST_UID)
    {
        char* const args[] = {"/bin/disk-worker", 0};
        char* const env[] = {"LANG=C.UTF-8", 0};
        if (dup2(fd, STDIN_FILENO) == STDIN_FILENO)
        {
            execve(args[0], args, env);
        }
        answer(fd, AD_ERROR, 0, "failed");
        return;
    }
    if (!parsed && (m.kind == AD_PASSWD || m.kind == AD_RESET))
    {
        const char* error = ad_change(uid, &m);
        answer(fd, error ? AD_ERROR : AD_OK, 0, error);
        return;
    }
    int control = !parsed && m.kind == AD_CONTROL;
    if (parsed < 0 || (!control && (m.kind != AD_AUTH || !uid)) || (control && !!uid != !!m.secret_size))
    {
        ok_password_clear(&m, sizeof(m));
        answer(fd, AD_ERROR, 0, "invalid");
        return;
    }
    char command[sizeof(m.control)];
    memcpy(command, m.control, sizeof(command));
    const int granted = !uid ? 1 : check(m.secret, m.secret_size);
    ok_password_clear(&m, sizeof(m));
    event("authenticate", uid, "result", granted < 0 ? "failed" : granted ? "ok" : "denied");
    if (granted != 1)
    {
        if (!granted)
        {
            pause_ms(DENIAL_MS);
        }
        answer(fd, AD_ERROR, 0, granted ? "accounts" : "denied");
        return;
    }
    if (control)
    {
        /* Authentication can outlast the requesting window. */
        char extra;
        if (st_receive(fd, &extra, 1) >= 0 || errno != EAGAIN)
        {
            answer(fd, AD_ERROR, 0, "failed");
            return;
        }
        if (!strcmp(command, AD_LOG_CURRENT) || !strcmp(command, AD_LOG_PREVIOUS))
        {
            log_snapshot(fd, !strcmp(command, AD_LOG_PREVIOUS));
            return;
        }
        const char* error = forward_control(command);
        answer(fd, error ? AD_ERROR : AD_OK, 0, error);
        return;
    }
    answer(fd, AD_OK, 0, 0);
    if (request(fd, &m, 1) < 0 || m.kind != AD_RUN || st_clock(&now) < 0)
    {
        ok_password_clear(&m, sizeof(m));
        answer(fd, AD_ERROR, 0, "invalid");
        return;
    }
    while (used < m.bytes)
    {
        const ssize_t count = receive(fd, bytes + used, m.bytes - used, now + REQUEST_MS);
        if (count <= 0)
        {
            return;
        }
        used += (size_t)count;
    }
    if (ad_strings(bytes, used, strings) < 0)
    {
        answer(fd, AD_ERROR, 0, "invalid");
        return;
    }
    run(fd, uid, &m, strings);
}

/* ---- the service ---------------------------------------------------------------- */

static void reap(void)
{
    pid_t pid;
    while ((pid = waitpid(-1, 0, WNOHANG)) > 0)
    {
        for (unsigned i = 0; i < WORKERS; ++i)
        {
            if (workers[i].pid == pid)
            {
                workers[i].pid = 0;
            }
        }
    }
}

static void turn_away(int fd, const char* code)
{
    char ignored[AD_LINE];
    (void)st_receive(fd, ignored, sizeof(ignored)); /* unread data would reset the connection */
    ok_password_clear(ignored, sizeof(ignored));
    answer(fd, AD_ERROR, 0, code);
}

static void accept_client(int listener, int children)
{
    struct ok_ucred peer;
    const int fd = ok_accept4(listener, 0, 0, OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC);
    if (fd < 0)
    {
        if (errno != EAGAIN && errno != EINTR)
        {
            pause_ms(ACCEPT_RETRY_MS); /* the queued connection stays readable */
        }
        return;
    }
    unsigned free = WORKERS, same = 0;
    const int known = st_peer(fd, &peer) == 0;
    for (unsigned i = 0; i < WORKERS; ++i)
    {
        if (!workers[i].pid)
        {
            free = i;
        }
        else if (known && workers[i].uid == peer.uid)
        {
            ++same;
        }
    }
    if (!known || (peer.uid && peer.uid < OK_USER_FIRST_UID))
    {
        turn_away(fd, "permission"); /* system accounts have no password */
    }
    else if (free == WORKERS || same >= WORKERS_PER_USER)
    {
        turn_away(fd, "busy");
    }
    else
    {
        const pid_t pid = fork();
        if (!pid)
        {
            close(listener);
            close(children);
            serve(fd, peer.uid);
            _Exit(0);
        }
        if (pid < 0)
        {
            turn_away(fd, "failed");
        }
        else
        {
            workers[free].pid = pid;
            workers[free].uid = peer.uid;
        }
    }
    close(fd);
}

static int ready_descriptor(char** environment)
{
    static const char key[] = "OK_SERVICE_READY_FD=";
    int found = -1;
    for (; environment && *environment; ++environment)
    {
        uint64_t value;
        const char* text = *environment + sizeof(key) - 1;
        if (strncmp(*environment, key, sizeof(key) - 1))
        {
            continue;
        }
        if (found >= 0 || sp_unsigned(text, strlen(text), 31, &value) < 0 || value < 3)
        {
            return -2;
        }
        found = (int)value;
    }
    return found;
}

int main(int argc, char** argv, char** environment)
{
    STARTUP("admind", "start");
    (void)argv;
    const int ready = ready_descriptor(environment);
    if (argc != 1 || geteuid() || getegid() || ready == -2)
    {
        fputs("admind: invalid service launch\n", stderr);
        return 1;
    }
    (void)signal(SIGPIPE, SIG_IGN);
    const int listener = st_listen_at(AD_PATH), children = child_events_open();
    if (listener < 0 || children < 0)
    {
        perror("admind: start");
        return 1;
    }
    if (ready >= 0)
    {
        const ssize_t count = write(ready, "R", 1);
        close(ready);
        if (count != 1)
        {
            perror("admind: ready");
            return 1;
        }
    }
    STARTUP("admind", "ready");
    for (;;)
    {
        struct pollfd wait[2] = {{.fd = listener, .events = POLLIN}, {.fd = children, .events = POLLIN}};
        const int count = poll(wait, 2, -1);
        if (count < 0)
        {
            if (errno != EINTR && errno != ENOMEM && errno != EAGAIN)
            {
                perror("admind: poll");
                return 1;
            }
            pause_ms(50);
            continue;
        }
        if (wait[1].revents & (POLLERR | POLLHUP | POLLNVAL))
        {
            fputs("admind: lost child events\n", stderr);
            return 1;
        }
        reap();
        if (wait[0].revents)
        {
            accept_client(listener, children);
        }
    }
}
