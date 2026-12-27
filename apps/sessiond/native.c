/* Root supervisor for one authenticated native desktop. */
#define _GNU_SOURCE
#include <ok/uapi/window.h>
#include "textinput_start.h"

#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <grp.h>
#include <stdlib.h>
#include <string.h>

struct session
{
    int manager, shell_fd, greeter;
    uint32_t desktop, uid, gid;
    const char *name, *home, *runtime;
    pid_t shell, engine;
    int64_t next_shell, next_engine;
    uint64_t generation;
};

static volatile sig_atomic_t stopping;

static void stop(int sig)
{
    (void)sig;
    stopping = 1;
}

static int request(int fd, unsigned long command, void* record)
{
    int status;
    do
    {
        status = ioctl(fd, command, record);
    } while (status < 0 && errno == EINTR);
    return status;
}

static int observe(struct session* s, struct ok_window_desktop_info* info)
{
    struct ok_window_desktops list = {.size = sizeof(list)};
    if (request(s->manager, OK_WINDOW_IOC_GET_DESKTOPS, &list))
    {
        return -1;
    }
    if (list.count > OK_WINDOW_MAX_DESKTOPS)
    {
        errno = EPROTO;
        return -1;
    }
    int found = 0;
    for (unsigned i = 0; i < list.count; ++i)
    {
        const struct ok_window_desktop_info* item = &list.entries[i];
        if (item->size != sizeof(*item) || !item->desktop)
        {
            errno = EPROTO;
            return -1;
        }
        if ((!s->desktop || item->desktop == s->desktop) && item->uid == s->uid
            && !!(item->flags & OK_WINDOW_DESKTOP_GREETER) == s->greeter)
        {
            if (found)
            {
                errno = EEXIST;
                return -1;
            }
            found = 1;
            *info = *item;
        }
    }
    return found ? 0 : 1;
}

/* An explicit number binds to that desktop only, including during recovery. */
static int select_desktop(struct session* s)
{
    struct ok_window_desktop_info info;
    int result = observe(s, &info);
    if (!result)
    {
        s->desktop = info.desktop;
        return 0;
    }
    if (result < 0 || s->desktop)
    {
        return -1;
    }
    struct ok_window_desktop desktop =
        {.size = sizeof(desktop), .uid = s->uid, .flags = s->greeter ? OK_WINDOW_DESKTOP_GREETER : 0};
    if (request(s->manager, OK_WINDOW_IOC_CREATE_DESKTOP, &desktop))
    {
        return -1;
    }
    s->desktop = desktop.desktop;
    return 1;
}

static int designate(struct session* s, int engine, pid_t pid)
{
    struct ok_window_designate r = {
        .size = sizeof(r),
        .desktop = s->desktop,
        .pid = (uint32_t)pid,
        .flags = pid ? OK_WINDOW_DESIGNATE_NEXT_OPEN : 0
    };
    return request(s->manager, engine ? OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD : OK_WINDOW_IOC_DESIGNATE_SHELL, &r);
}

static int reap(pid_t* pid, int flags)
{
    if (!*pid)
    {
        return 1;
    }
    pid_t result;
    do
    {
        result = waitpid(*pid, NULL, flags);
    } while (result < 0 && errno == EINTR);
    if (result == *pid || (result < 0 && errno == ECHILD))
    {
        *pid = 0;
    }
    return !*pid;
}

static void terminate(pid_t* pid)
{
    if (reap(pid, WNOHANG))
    {
        return;
    }
    kill(*pid, SIGTERM);
    for (int i = 0; i < 100; ++i)
    {
        if (reap(pid, WNOHANG))
        {
            return;
        }
        poll(NULL, 0, 20);
    }
    kill(*pid, SIGKILL);
    reap(pid, 0);
}

static pid_t launch(struct session* s, const char* path, int channel, int engine)
{
    pid_t pid = fork();
    if (pid)
    {
        return pid;
    }
    close(s->manager);
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGHUP, SIG_DFL);
    umask(077);
    if (setsid() < 0 || setgroups(0, NULL) || setgid(s->gid) || setuid(s->uid) || chdir(s->home))
    {
        _exit(126);
    }
    char number[16], fd[16];
    snprintf(number, sizeof(number), "%u", s->desktop);
    if (clearenv() || setenv("HOME", s->home, 1) || setenv("USER", s->name, 1) || setenv("LOGNAME", s->name, 1)
        || setenv("SHELL", "/bin/sh", 1) || setenv("PATH", "/bin:/usr/pkg/bin", 1) || setenv("LANG", "C.UTF-8", 1)
        || setenv("XDG_RUNTIME_DIR", s->runtime, 1) || setenv("OK_DESKTOP", number, 1)
        || setenv("OK_SESSION_ID", number, 1))
    {
        _exit(126);
    }
    if (channel >= 0)
    {
        snprintf(fd, sizeof(fd), "%d", channel);
        if (fcntl(channel, F_SETFD, 0) || setenv(engine ? "OK_IME_START_FD" : "OK_SHELL_START_FD", fd, 1))
        {
            _exit(126);
        }
    }
    execl(path, engine ? "pinyin" : s->greeter ? "wlgreeter" : "wldesktop", (char*)NULL);
    _exit(127);
}

static int stop_engine(struct session* s)
{
    int result = designate(s, 1, 0);
    terminate(&s->engine);
    return result;
}

static int start_service(struct session* s, const char* path, int engine)
{
    int pair[2];
    pid_t* child = engine ? &s->engine : &s->shell;
    if (*child || socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair))
    {
        return -1;
    }
    int64_t deadline = ti_start_time() + TI_START_MS;
    pid_t pid = launch(s, path, pair[1], engine);
    close(pair[1]);
    struct ok_window_desktop_info info;
    int ready =
        pid > 0 && ti_start_byte(pair[0], 0, 'R', deadline) && !stopping && !designate(s, engine, pid)
        && ti_start_byte(pair[0], 1, 'G', deadline) && ti_start_byte(pair[0], 0, 'S', deadline) && !observe(s, &info)
        && (engine ? (info.flags & OK_WINDOW_DESKTOP_INPUT_METHOD) : (info.shell && info.shell_pid == (uint32_t)pid));
    if (pid > 0)
    {
        *child = pid;
    }
    if (!ready || reap(child, WNOHANG))
    {
        close(pair[0]);
        designate(s, engine, 0);
        terminate(child);
        return -1;
    }
    if (engine)
    {
        close(pair[0]);
    }
    else
    {
        s->shell_fd = pair[0];
        s->generation = info.shell;
    }
    return 0;
}

static void detach_shell(struct session* s)
{
    if (s->generation)
    {
        close(s->shell_fd);
        s->shell_fd = -1;
        s->generation = 0;
    }
}

static int supervise_shell(struct session* s, const struct ok_window_desktop_info* info, int64_t now, const char* path)
{
    if (s->shell && (reap(&s->shell, WNOHANG) || s->generation != info->shell))
    {
        detach_shell(s);
        terminate(&s->shell);
        s->next_shell = now + 1000;
    }
    if (info->shell)
    {
        /* A predecessor's shell has no control stream to this manager. */
        if (!s->generation || (info->flags & OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE))
        {
            struct ok_window_retire_shell r = {.size = sizeof(r), .desktop = s->desktop, .shell = info->shell};
            if (request(s->manager, OK_WINDOW_IOC_RETIRE_SHELL, &r))
            {
                return errno == ENXIO ? 0 : -1;
            }
            if (s->generation == info->shell)
            {
                detach_shell(s);
                terminate(&s->shell);
            }
            s->next_shell = now + 1000;
        }
        return 0;
    }
    if (!s->shell && now >= s->next_shell)
    {
        if (start_service(s, path, 0))
        {
            fprintf(stderr, "shell startup failed on desktop %u\n", s->desktop);
        }
        s->next_shell = ti_start_time() + 1000;
    }
    return 0;
}

/* A notification invalidates the snapshot. Always query again after draining. */
static int changes(int fd)
{
    struct ok_window_event batch[16];
    for (;;)
    {
        ssize_t n = read(fd, batch, sizeof(batch));
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0 && errno == EAGAIN)
        {
            return 0;
        }
        if (n <= 0 || (size_t)n % sizeof(*batch))
        {
            return -1;
        }
        for (size_t i = 0; i < (size_t)n / sizeof(*batch); ++i)
        {
            if (batch[i].size != sizeof(*batch) || batch[i].type == OK_WINDOW_EVENT_DESKTOP_ENDED)
            {
                return -1;
            }
        }
    }
}

static int supervise(struct session* s, int show)
{
    while (!stopping)
    {
        struct ok_window_desktop_info info;
        int64_t now = ti_start_time();
        if (now < 0 || observe(s, &info))
        {
            return 1;
        }
        if (s->engine && (reap(&s->engine, WNOHANG) || !(info.flags & OK_WINDOW_DESKTOP_INPUT_METHOD)))
        {
            if (stop_engine(s))
            {
                return 1;
            }
            s->next_engine = now + 1000;
        }
        if (info.flags & (OK_WINDOW_DESKTOP_LOCKED | OK_WINDOW_DESKTOP_LOCK_PENDING | OK_WINDOW_DESKTOP_BLANKED))
        {
            show = 0;
        }
        else
        {
            if (supervise_shell(s, &info, now, s->greeter ? "/bin/wlgreeter" : "/bin/wldesktop"))
            {
                return 1;
            }
            if (show && info.shell && info.shell == s->generation && (info.flags & OK_WINDOW_DESKTOP_READY))
            {
                if (ioctl(s->manager, OK_WINDOW_IOC_SHOW_DESKTOP, (unsigned long)s->desktop))
                {
                    return 1;
                }
                show = 0;
            }
            if (!s->greeter && !s->engine && !(info.flags & OK_WINDOW_DESKTOP_INPUT_METHOD) && now >= s->next_engine)
            {
                if (start_service(s, "/bin/pinyin", 1))
                {
                    fprintf(stderr, "pinyin startup failed on desktop %u\n", s->desktop);
                    s->next_engine = ti_start_time() + 1000;
                }
            }
        }
        struct pollfd p = {.fd = s->manager, .events = POLLIN};
        int result = poll(&p, 1, 500);
        if (result < 0 && errno == EINTR)
        {
            continue;
        }
        if (result < 0 || (result && ((p.revents & (POLLERR | POLLHUP | POLLNVAL)) || changes(s->manager))))
        {
            return 1;
        }
    }
    return 0;
}

static uint32_t number(const char* text)
{
    if (!*text || text[strspn(text, "0123456789")])
    {
        return 0;
    }
    errno = 0;
    unsigned long n = strtoul(text, NULL, 10);
    return errno || n >= UINT32_MAX ? 0 : (uint32_t)n;
}

static int runtime_dir(struct session* s)
{
    if (!mkdir(s->runtime, 0700))
    {
        return chown(s->runtime, s->uid, s->gid);
    }
    struct stat st;
    if (errno != EEXIST || lstat(s->runtime, &st) || !S_ISDIR(st.st_mode) || (st.st_mode & 0777) != 0700
        || st.st_uid != s->uid)
    {
        return -1;
    }
    return 0;
}

int main(int argc, char** argv)
{
    struct session s = {.shell_fd = -1};
    if (argc > 1 && !strcmp(argv[1], "--greeter"))
    {
        s.greeter = 1;
        ++argv;
        --argc;
    }
    if (geteuid() || (argc != 5 && argc != 6) || !(s.uid = number(argv[1])) || !(s.gid = number(argv[2])) || !*argv[3]
        || argv[4][0] != '/' || (argc == 6 && !(s.desktop = number(argv[5]))))
    {
        fprintf(stderr, "usage: native-session [--greeter] UID GID USER HOME [DESKTOP]\n");
        return 2;
    }
    s.name = argv[3];
    s.home = argv[4];
    umask(077);
    struct sigaction action = {.sa_handler = stop};
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    signal(SIGCHLD, SIG_DFL);
    long limit = sysconf(_SC_OPEN_MAX);
    for (long fd = 3; fd < limit && fd < INT_MAX; ++fd)
    {
        close((int)fd);
    }
    s.manager = open("/dev/windows", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    struct ok_window_connect connect =
        {.size = sizeof(connect), .version = OK_WINDOW_UAPI_VERSION, .role = OK_WINDOW_ROLE_MANAGER};
    if (s.manager < 0 || request(s.manager, OK_WINDOW_IOC_CONNECT, &connect))
    {
        return 1;
    }
    int created = select_desktop(&s);
    if (created < 0)
    {
        close(s.manager);
        return 1;
    }
    char path[80];
    snprintf(path, sizeof(path), "/run/ok-desktop-%u-%u", s.uid, s.desktop);
    s.runtime = path;
    struct ok_window_desktop_info info;
    int result = 1;
    if (!observe(&s, &info) && !runtime_dir(&s))
    {
        result = supervise(&s, created);
        detach_shell(&s);
    }
    /* Service loss conveys no authority to end the desktop. */
    close(s.manager);
    return result;
}
