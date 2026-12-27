#include <ok/dirent.h>
#include <ok/syscall.h>
#include "../login/home.h"
#include "../login/system_users.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "../session/compositor_protocol.h"
#include "scanner.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <string.h>

#ifndef SIGPIPE
#define SIGPIPE 13
#endif
#ifndef AT_REMOVEDIR
#define AT_REMOVEDIR 0x200
#endif

enum
{
    TREE_DEPTH = 8,
    SESSIONS = 4
};

struct guard_record
{
    int32_t sid, add;
};

static int proc_fd = -1, load_fd = -1;

static void close_except(int keep, int other, int third)
{
    for (int fd = 3; fd < OK_SDK_MAX_PROCESS_FDS; ++fd)
    {
        if (fd != keep && fd != other && fd != third)
        {
            close(fd);
        }
    }
}

void pr_close_from(int keep, int other)
{
    close_except(keep, other, -1);
}

/* Children */

static int launch_pipe = -1;

static void child_failed(const char* program, const char* step)
{
    struct text_line t;
    int error = errno;
    text_reset(&t);
    text_add(&t, "OK_SESSIOND event=launch-failed");
    text_ks(&t, "program", program);
    text_ks(&t, "step", step);
    text_kv(&t, "errno", (uint64_t)error);
    text_add(&t, "\n");
    text_emit(STDOUT_FILENO, &t);
    if (launch_pipe >= 0)
    {
        ssize_t count;
        do
        {
            count = write(launch_pipe, "F", 1);
        } while (count < 0 && errno == EINTR);
    }
    _Exit(127);
}

/* Drop to uid for good: groups first, then all three user IDs, verified. */
static int become(uint32_t uid, uint32_t gid)
{
    uid_t ruid, euid, suid;
    gid_t rgid, egid, sgid;
    if (setresgid(gid, gid, gid) < 0 || setresuid(uid, uid, uid) < 0 || getresgid(&rgid, &egid, &sgid) < 0
        || getresuid(&ruid, &euid, &suid) < 0)
    {
        return -1;
    }
    if (rgid != gid || egid != gid || sgid != gid || ruid != uid || euid != uid || suid != uid)
    {
        errno = EPERM;
        return -1;
    }
    return 0;
}

struct environment
{
    char text[12][160];
    char* list[13];
    unsigned count;
};

static void set(struct environment* e, const char* key, const char* value)
{
    size_t k = strlen(key), v = strlen(value);
    if (e->count == 12 || k + v + 2 > sizeof(e->text[0]))
    {
        errno = E2BIG;
        child_failed(key, "environment");
    }
    char* out = e->text[e->count];
    memcpy(out, key, k);
    out[k] = '=';
    memcpy(out + k + 1, value, v + 1);
    e->list[e->count++] = out;
    e->list[e->count] = 0;
}

static void number(char out[11], uint32_t value)
{
    char digits[10];
    unsigned used = 0, at = 0;
    do
    {
        digits[used++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (used)
    {
        out[at++] = digits[--used];
    }
    out[at] = 0;
}

static void runtime_path(char out[24], uint32_t uid)
{
    memcpy(out, "/run/user/", 10);
    number(out + 10, uid);
}

pid_t pr_spawn(const struct pr_launch* l, int guard, int* exec_fd)
{
    static const int defaults[] =
        {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGCHLD, SIGCONT, SIGTSTP, SIGTTIN, SIGTTOU, SIGPIPE};
    static struct environment e;
    int channel[2];
    if (exec_fd && pipe2(channel, O_CLOEXEC | O_NONBLOCK) < 0)
    {
        return -1;
    }
    pid_t pid = fork();
    if (pid)
    {
        if (exec_fd)
        {
            int saved = errno;
            close(channel[1]);
            if (pid < 0)
            {
                close(channel[0]);
            }
            else
            {
                *exec_fd = channel[0];
            }
            errno = saved;
        }
        return pid;
    }
    if (exec_fd)
    {
        close(channel[0]);
        launch_pipe = channel[1];
    }
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); ++i)
    {
        if (signal(defaults[i], SIG_DFL) == SIG_ERR)
        {
            child_failed(l->program, "signals");
        }
    }
    if (setsid() != getpid())
    {
        child_failed(l->program, "setsid");
    }
    /* Before anything runs as the user: the guard must know every session. */
    if (pr_guard_record(guard, getpid(), 1) < 0)
    {
        child_failed(l->program, "guard");
    }
    int null = open("/dev/null", O_RDONLY);
    if (null < 0 || (null && dup2(null, 0) < 0))
    {
        child_failed(l->program, "stdin");
    }
    pr_close_from(launch_pipe, -1);
    if (l->uid >= OK_USER_FIRST_UID)
    {
        /* Admits the home, drops the credentials and enters it, umask 0077. */
        if (ok_login_home_enter(l->name, l->uid, l->gid) < 0)
        {
            child_failed(l->program, "home");
        }
    }
    else
    {
        if (become(l->uid, l->gid) < 0)
        {
            child_failed(l->program, "credentials");
        }
        if (chdir(l->home) < 0)
        {
            child_failed(l->program, "home");
        }
        if (ok_syscall_ret(ok_syscall1(OK_SYS_UMASK, 0077)) < 0)
        {
            child_failed(l->program, "umask");
        }
    }
    char digits[11], runtime[24];
    runtime_path(runtime, l->uid);
    e.count = 0;
    set(&e, "HOME", l->home);
    set(&e, "USER", l->name);
    set(&e, "LOGNAME", l->name);
    set(&e, "PATH", "/bin:/usr/pkg/bin");
    set(&e, "SHELL", "/bin/sh");
    set(&e, "LANG", "C.UTF-8");
    set(&e, "WAYLAND_DISPLAY", l->display);
    set(&e, "XDG_RUNTIME_DIR", runtime);
    set(&e, "XDG_SESSION_TYPE", "wayland");
    if (l->session)
    {
        number(digits, l->session);
        set(&e, "OK_SESSION_ID", digits);
    }
    if (launch_pipe >= 0)
    {
        if (fcntl(launch_pipe, F_SETFD, 0) < 0)
        {
            child_failed(l->program, "startup-pipe");
        }
        number(digits, (uint32_t)launch_pipe);
        set(&e, "OK_DESKTOP_START_FD", digits);
    }
    if (l->mode)
    {
        set(&e, "OK_GREETER_MODE", l->mode);
    }
    if (l->user)
    {
        set(&e, "OK_GREETER_USER", l->user);
    }
    char* arguments[] = {(char*)l->program, 0};
    execve(l->program, arguments, e.list);
    child_failed(l->program, "exec");
    return -1;
}

/* Directories */

int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step)
{
    struct stat st;
    char path[24];
    runtime_path(path, uid);
    *step = "mkdir-run-user";
    if (mkdir("/run/user", 0755) < 0 && errno != EEXIST)
    {
        return -1;
    }
    *step = "mkdir";
    if (mkdir(path, 0700) < 0 && errno != EEXIST)
    {
        return -1;
    }
    *step = "lstat";
    if (lstat(path, &st) < 0)
    {
        return -1;
    }
    if (!S_ISDIR(st.st_mode))
    {
        errno = ENOTDIR;
        return -1;
    }
    *step = "chown";
    if ((st.st_uid != uid || st.st_gid != gid) && chown(path, uid, gid) < 0)
    {
        return -1;
    }
    *step = "chmod";
    if ((st.st_mode & 07777) != 0700 && chmod(path, 0700) < 0)
    {
        return -1;
    }
    return 0;
}

int pr_display_directory(void)
{
    struct stat st;
    if (mkdir(CP_DIRECTORY, 0700) < 0 && errno != EEXIST)
    {
        return -1;
    }
    if (lstat(CP_DIRECTORY, &st) < 0)
    {
        return -1;
    }
    if (!S_ISDIR(st.st_mode))
    {
        errno = ENOTDIR;
        return -1;
    }
    if ((st.st_uid != OK_SYSTEM_DISPLAY_UID || st.st_gid != OK_SYSTEM_DISPLAY_UID)
        && chown(CP_DIRECTORY, OK_SYSTEM_DISPLAY_UID, OK_SYSTEM_DISPLAY_UID) < 0)
    {
        return -1;
    }
    return (st.st_mode & 07777) == 0711 ? 0 : chmod(CP_DIRECTORY, 0711);
}

static int cleanup_expired(uint64_t deadline)
{
    uint64_t now;
    return deadline && (st_clock(&now) < 0 || now >= deadline);
}

/* Empty an open directory. The user owned it, so every step is relative to a
 * descriptor and never follows a link; the listing restarts after each pass
 * because removals move its entries. */
static int empty(int directory, unsigned depth, uint64_t deadline)
{
    char buffer[1024];
    for (unsigned pass = 0; pass < 64; ++pass)
    {
        if (cleanup_expired(deadline))
        {
            return -1;
        }
        int fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0)
        {
            return -1;
        }
        ssize_t count = getdents64(fd, buffer, sizeof(buffer));
        close(fd);
        if (count < 0)
        {
            return -1;
        }
        unsigned removed = 0, seen = 0;
        for (ssize_t at = 0; at < count;)
        {
            const struct dirent* entry = (const struct dirent*)(const void*)(buffer + at);
            if (!entry->d_reclen)
            {
                return -1;
            }
            at += entry->d_reclen;
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            {
                continue;
            }
            if (cleanup_expired(deadline))
            {
                return -1;
            }
            ++seen;
            int child = depth ? openat(directory, entry->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
            if (child >= 0)
            {
                int inner = empty(child, depth - 1, deadline);
                close(child);
                if (!inner && unlinkat(directory, entry->d_name, AT_REMOVEDIR) == 0)
                {
                    ++removed;
                }
            }
            else if (unlinkat(directory, entry->d_name, 0) == 0)
            {
                ++removed;
            }
        }
        if (!seen)
        {
            return 0;
        }
        if (!removed)
        {
            return -1;
        }
    }
    return -1;
}

int pr_runtime_remove(uint32_t uid, uint64_t deadline)
{
    char path[24];
    runtime_path(path, uid);
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return errno == ENOENT ? 0 : -1;
    }
    int result = empty(fd, TREE_DEPTH, deadline);
    close(fd);
    return result < 0 ? -1 : rmdir(path);
}

/* Ending a session */

/* A departed process still answers both getsid and kill until reap. */
static int pr_zombie(pid_t pid)
{
    char path[sizeof("/proc/2147483647/stat")] = "/proc/";
    number(path + 6, (uint32_t)pid);
    size_t prefix = strlen(path + 6);
    memcpy(path + 6 + prefix, "/stat", 6);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return 0;
    }
    char line[512];
    ssize_t n = read(fd, line, sizeof(line) - 1);
    close(fd);
    if (n <= 0 || line[n - 1] != '\n' || (size_t)n < prefix + 8 || memcmp(line, path + 6, prefix)
        || memcmp(line + prefix, " (", 2))
    {
        return 0;
    }
    line[n] = 0;
    /* The name itself can contain spaces and parentheses. */
    const char* end = strrchr(line, ')');
    return end && !strncmp(end, ") Z ", 4);
}

int pr_exited(pid_t pid)
{
    return (kill(pid, 0) < 0 && errno == ESRCH) || pr_zombie(pid);
}

int pr_console_term(int32_t sid)
{
    return kill(-(pid_t)sid, SIGTERM);
}

/* Recheck after procfs I/O. An uncertain SID permits retry, never a signal. */
static int signal_member(pid_t pid, int32_t sid, int sig)
{
    if (pr_zombie(pid))
    {
        return 0;
    }
    pid_t current = getsid(pid);
    if (current < 0)
    {
        return errno != ESRCH;
    }
    return current == sid && (kill(pid, sig) == 0 || errno != ESRCH);
}

/* The final loadavg field is the highest PID under the task table lock.
 * Without a boundary only actual EOF can finish a walk. */
static uint32_t last_pid(void)
{
    char line[96];
    ssize_t n = pread(load_fd, line, sizeof(line), 0);
    if (n <= 1 || line[n - 1] != '\n')
    {
        return 0;
    }
    line[n - 1] = 0;
    const char* space = strrchr(line, ' ');
    uint64_t pid;
    return space && !sp_unsigned(space + 1, strlen(space + 1), INT32_MAX, &pid) ? (uint32_t)pid : 0;
}

/* PID cookies in /proc advance even when earlier processes disappear. */
static int discover(struct pr_kill* k, int directory, int sig)
{
    char entries[4096];
    if (!k->cursor)
    {
        k->through = last_pid();
        k->validating = 0;
    }
    if (lseek(directory, k->cursor, SEEK_SET) < 0)
    {
        return -1;
    }
    for (unsigned batch = 0; batch < 4; ++batch)
    {
        uint64_t pid = 0;
        ssize_t count = getdents64(directory, entries, sizeof(entries));
        if (!count)
        {
            return 0;
        }
        if (count < 0 || (size_t)count > sizeof(entries))
        {
            return -1;
        }
        for (size_t at = 0; at < (size_t)count;)
        {
            size_t left = (size_t)count - at;
            if (left < 20)
            {
                return -1;
            }
            uint16_t length;
            memcpy(&length, entries + at + 16, sizeof(length));
            if (length < 20 || length > left)
            {
                return -1;
            }
            const char* name = entries + at + 19;
            size_t n = 0;
            while (n < length - 19u && name[n])
            {
                ++n;
            }
            if (!n || n == length - 19u)
            {
                return -1;
            }
            at += length;
            if (name[0] < '0' || name[0] > '9')
            {
                continue;
            }
            if (sp_unsigned(name, n, INT32_MAX, &pid) < 0 || !pid)
            {
                return -1;
            }
            pid_t sid = getsid((pid_t)pid);
            if (sid < 0 && errno != ESRCH)
            {
                return -1;
            }
            if (sid != k->sid)
            {
                continue;
            }
            unsigned i = 0;
            while (i < k->count && k->member[i] != (pid_t)pid)
            {
                ++i;
            }
            if (i == k->count)
            {
                if (i == PR_MEMBERS)
                {
                    return -1;
                }
                if (signal_member((pid_t)pid, k->sid, sig))
                {
                    k->member[k->count++] = (pid_t)pid;
                }
            }
        }
        if (k->through && pid >= k->through)
        {
            if (k->count || k->validating)
            {
                return 0;
            }
            /* Cover births during the walk without chasing unrelated forks forever. */
            k->through = last_pid();
            k->validating = 1;
            if (k->through && pid >= k->through)
            {
                return 0;
            }
        }
    }
    k->cursor = lseek(directory, 0, SEEK_CUR);
    return k->cursor > 0 ? 1 : -1;
}

static int scan(struct pr_kill* k, uint64_t now, int sig, int newly_found)
{
    unsigned kept = 0;
    for (unsigned i = 0; i < k->count; ++i)
    {
        if (signal_member(k->member[i], k->sid, sig))
        {
            k->member[kept++] = k->member[i];
        }
    }
    if (k->count && !kept)
    {
        /* The last known member could have forked during validation. */
        k->cursor = 0;
    }
    k->count = kept;
    if (kept && now - k->probed < PR_PROBE_MS && !k->retry)
    {
        return 0;
    }
    int result = discover(k, proc_fd, newly_found);
    if (result <= 0)
    {
        k->cursor = 0;
    }
    k->retry = result != 0;
    k->probed = now;
    return k->retry ? -1 : 0;
}

int pr_scan_count(struct pr_kill* k, uint64_t now)
{
    return scan(k, now, 0, 0) < 0 ? -1 : (int)k->count;
}

void pr_kill_begin(struct pr_kill* k, int32_t sid, uint64_t now)
{
    *k = (struct pr_kill){.sid = sid, .started = now};
    scan(k, now, SIGTERM, SIGTERM);
}

int pr_kill_step(struct pr_kill* k, uint64_t now, unsigned* left)
{
    if (!k->sid)
    {
        *left = 0;
        return 1;
    }
    int force = now - k->started >= PR_TERM_MS;
    int result = scan(k, now, force ? SIGKILL : 0, force ? SIGKILL : SIGTERM);
    *left = 0;
    if (result < 0 || k->count)
    {
        if (k->count && !k->reported && now - k->started >= PR_TERM_MS + PR_KILL_MS)
        {
            k->reported = 1;
            *left = k->count;
        }
        return 0;
    }
    k->sid = 0;
    return 1;
}

/* The guard */

int pr_guard_record(int guard, int32_t sid, int add)
{
    const struct guard_record record = {sid, add};
    ssize_t count;
    do
    {
        count = write(guard, &record, sizeof(record));
    } while (count < 0 && errno == EINTR);
    return count == (ssize_t)sizeof(record) ? 0 : -1;
}

static void guard_main(int input)
{
    static const int ignored[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM};
    static struct pr_kill ending[SESSIONS];
    int32_t sids[SESSIONS] = {0};
    for (size_t i = 0; i < sizeof(ignored) / sizeof(ignored[0]); ++i)
    {
        signal(ignored[i], SIG_IGN);
    }
    for (;;)
    {
        struct guard_record record;
        ssize_t count = read(input, &record, sizeof(record));
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count < 0 && (errno == ENOMEM || errno == EAGAIN || errno == ENOSPC))
        {
            const struct timespec pause = {.tv_nsec = 50000000L};
            nanosleep(&pause, 0);
            continue;
        }
        /* Only EOF proves that the last writer is gone. */
        if (!count)
        {
            break;
        }
        if (count != (ssize_t)sizeof(record))
        {
            _Exit(1);
        }
        for (unsigned i = 0; i < SESSIONS; ++i)
        {
            if (record.add ? !sids[i] : sids[i] == record.sid)
            {
                sids[i] = record.add ? record.sid : 0;
                break;
            }
        }
    }
    uint64_t now;
    unsigned busy = 0, left;
    if (st_clock(&now) < 0)
    {
        _Exit(1);
    }
    for (unsigned i = 0; i < SESSIONS; ++i)
    {
        if (sids[i])
        {
            pr_kill_begin(&ending[i], sids[i], now);
            ++busy;
        }
    }
    if (busy)
    {
        static const char text[] = "OK_SESSIOND event=guard result=ending-sessions\n";
        (void)!write(STDOUT_FILENO, text, sizeof(text) - 1);
    }
    while (busy)
    {
        const struct timespec pause = {.tv_nsec = 50000000L};
        nanosleep(&pause, 0);
        if (st_clock(&now) < 0)
        {
            _Exit(1);
        }
        busy = 0;
        for (unsigned i = 0; i < SESSIONS; ++i)
        {
            busy += !pr_kill_step(&ending[i], now, &left);
        }
    }
    _Exit(0);
}

int pr_guard_start(pid_t* pid)
{
    /* Reserve before admission. A dup would share the directory cursor. */
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
    if (proc_fd < 0 && (proc_fd = open("/proc", flags)) < 0)
    {
        return -1;
    }
    if (load_fd < 0 && (load_fd = open("/proc/loadavg", O_RDONLY | O_CLOEXEC)) < 0)
    {
        return -1;
    }
    int channel[2];
    if (pipe2(channel, O_CLOEXEC) < 0)
    {
        return -1;
    }
    int directory = open("/proc", flags);
    /* A delayed reader must not stall sessiond during shutdown. */
    *pid = directory < 0 || fcntl(channel[1], F_SETFL, O_NONBLOCK) < 0 ? -1 : fork();
    if (!*pid)
    {
        proc_fd = directory;
        close_except(channel[0], proc_fd, load_fd);
        guard_main(channel[0]);
    }
    int error = errno;
    if (directory >= 0)
    {
        close(directory);
    }
    close(channel[0]);
    if (*pid < 0)
    {
        close(channel[1]);
        errno = error;
        return -1;
    }
    return channel[1];
}
