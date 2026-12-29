#include <ok/syscall.h>
#include "../../lib/audio/protocol.h"
#include "../gui/session/shot.h"
#include "../login/home.h"
#include "../login/system_users.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "launch.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string.h>

#ifndef SIGPIPE
#define SIGPIPE 13
#endif

static void close_except(int keep, int other, int audio)
{
    /* A child has a private table. Close the gaps between the inherited
     * channels, including the usually empty tail, before changing identity. */
    const int inherited[] = {keep, other, audio};
    for (int first = 3; first < OK_SDK_MAX_PROCESS_FDS;)
    {
        int next = OK_SDK_MAX_PROCESS_FDS;
        for (unsigned i = 0; i < sizeof(inherited) / sizeof(inherited[0]); ++i)
        {
            if (inherited[i] >= first && inherited[i] < next)
            {
                next = inherited[i];
            }
        }
        if (first < next && ok_syscall6(OK_SYS_CLOSE_RANGE, first, next - 1, 0, 0, 0, 0) != 0)
        {
            /* Even a partial failure must leave no extra descriptor open. */
            for (int fd = first; fd < next; ++fd)
            {
                close(fd);
            }
        }
        first = next + 1;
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
    char text[18][160];
    char* list[19];
    unsigned count;
};

static void set(struct environment* e, const char* key, const char* value)
{
    size_t k = strlen(key), v = strlen(value);
    if (e->count == sizeof(e->text) / sizeof(e->text[0]) || k + v + 2 > sizeof(e->text[0]))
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

int pr_permit(int exec_fd)
{
    if (st_send(exec_fd, "G", 1) == 1)
    {
        return 0;
    }
    if (errno == EAGAIN)
    {
        errno = EIO;
    }
    return -1;
}

pid_t pr_spawn(const struct pr_launch* l, int job, int* exec_fd)
{
    static const int defaults[] =
        {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGCHLD, SIGCONT, SIGTSTP, SIGTTIN, SIGTTOU, SIGPIPE};
    static struct environment e;
    int channel[2];
    if (exec_fd && ok_socketpair(OK_AF_UNIX, OK_SOCK_STREAM | OK_SOCK_CLOEXEC | OK_SOCK_NONBLOCK, 0, channel) < 0)
    {
        return -1;
    }
    /* The child calls nothing that needs the C library to know about the fork. */
    pid_t pid = (pid_t)ok_syscall_ret(ok_syscall6(OK_SYS_JOB_FORK, job, 0, 0, 0, 0, 0));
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
    int null = open("/dev/null", O_RDONLY);
    if (null < 0 || (null && dup2(null, 0) < 0))
    {
        child_failed(l->program, "stdin");
    }
    /* No program has both. */
    close_except(launch_pipe, l->listen_fd ? l->listen_fd : l->shot_fd, l->audio_fd);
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
    char digits[11], runtime[PR_RUNTIME_PATH];
    pr_runtime_path(runtime, l->uid);
    e.count = 0;
    set(&e, "HOME", l->home);
    set(&e, "USER", l->name);
    set(&e, "LOGNAME", l->name);
    set(&e, "PATH", "/bin:/usr/pkg/bin");
    set(&e, "SHELL", "/bin/sh");
    set(&e, "LANG", "C.UTF-8");
    int settings = open("/etc/okgui/settings.conf", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (settings >= 0)
    {
        char line[15];
        if (read(settings, line, sizeof(line)) == sizeof(line) && !memcmp(line, "# setup ", 8) && line[14] == '\n'
            && line[11] >= '0' && line[11] <= '3')
        {
            static const char* const zones[] = {"UTC0", "CST-8", "JST-9", "GMT0BST,M3.5.0/1,M10.5.0/2"};
            set(&e, "TZ", zones[line[11] - '0']);
            if (line[10] == '1')
            {
                set(&e, "OK_KEYBOARD", "gb");
            }
        }
        close(settings);
    }
    set(&e, "XDG_RUNTIME_DIR", runtime);
#ifdef SESSIOND_NATIVE
    set(&e, "OK_DESKTOP", l->display);
    if (l->audio_fd >= 3 && !l->mode)
    {
        if (fcntl(l->audio_fd, F_SETFD, 0) < 0)
        {
            child_failed(l->program, "audio");
        }
        number(digits, (uint32_t)l->audio_fd);
        set(&e, AUDIO_CHANNEL, digits);
    }
    if (l->wayland)
    {
        set(&e, "WAYLAND_DISPLAY", l->wayland);
    }
    if (l->listen_fd >= 3 && fcntl(l->listen_fd, F_SETFD, 0) < 0)
    {
        child_failed(l->program, "listener");
    }
#else
    set(&e, "WAYLAND_DISPLAY", l->display);
    set(&e, "XDG_SESSION_TYPE", "wayland");
#endif
    if (l->session)
    {
        number(digits, l->session);
        set(&e, "OK_SESSION_ID", digits);
    }
    if (launch_pipe >= 0 && l->channel)
    {
        if (fcntl(launch_pipe, F_SETFD, 0) < 0)
        {
            child_failed(l->program, "startup-pipe");
        }
        number(digits, (uint32_t)launch_pipe);
        set(&e, l->channel, digits);
    }
    if (l->shot_fd >= 3)
    {
        if (fcntl(l->shot_fd, F_SETFD, 0) < 0)
        {
            child_failed(l->program, "screenshot");
        }
        number(digits, (uint32_t)l->shot_fd);
        set(&e, SHOT_CHANNEL, digits);
    }
    if (l->mode)
    {
        set(&e, "OK_GREETER_MODE", l->mode);
    }
    if (l->user)
    {
        set(&e, "OK_GREETER_USER", l->user);
    }
    if (l->user && ss_look_valid(l->look))
    {
        set(&e, "OK_GREETER_LOOK", l->look);
    }
    char* alone[] = {(char*)l->program, 0};
    execve(l->program, l->arguments ? l->arguments : alone, e.list);
    child_failed(l->program, "exec");
    return -1;
}

/* Console sessions, whose processes sessiond did not start */

/* A departed process still answers kill until reap. */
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
