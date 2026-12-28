/* Root supervisor for one authenticated native desktop. */
#define _GNU_SOURCE
#include "../gui/session/native.h"

#include <ok/uapi/window.h>
#include "textinput_start.h"

#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <grp.h>
#include <stdlib.h>
#include <string.h>

#define LOGGED_OUT 20

struct session
{
    int owner, starting, ending;
    char directory[80];
    struct native_command message;
    size_t used;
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

static int reap_status(pid_t* pid, int flags, int* status)
{
    if (!*pid)
    {
        return 1;
    }
    pid_t result;
    do
    {
        result = waitpid(*pid, status, flags);
    } while (result < 0 && errno == EINTR);
    if (result == *pid || (result < 0 && errno == ECHILD))
    {
        *pid = 0;
    }
    return !*pid;
}

static int reap(pid_t* pid, int flags)
{
    return reap_status(pid, flags, NULL);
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

/* A kernel without the call has no supplementary groups to give up. */
static int drop_groups(void)
{
    return setgroups(0, NULL) && errno != ENOSYS ? -1 : 0;
}

static int enter(struct session* s)
{
    signal(SIGPIPE, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGHUP, SIG_DFL);
    umask(077);
    if (setsid() < 0 || drop_groups() || setgid(s->gid) || setuid(s->uid))
    {
        perror("native-session: taking the account's identity");
        return -1;
    }
    if (chdir(s->home))
    {
        perror("native-session: the account's home directory");
        return -1;
    }
    char number[16];
    snprintf(number, sizeof(number), "%u", s->desktop);
    if (clearenv() || setenv("HOME", s->home, 1) || setenv("USER", s->name, 1) || setenv("LOGNAME", s->name, 1)
        || setenv("SHELL", "/bin/sh", 1) || setenv("PATH", "/bin:/usr/pkg/bin", 1) || setenv("LANG", "C.UTF-8", 1)
        || setenv("XDG_RUNTIME_DIR", s->runtime, 1) || setenv("OK_DESKTOP", number, 1)
        || setenv("OK_SESSION_ID", number, 1))
    {
        return -1;
    }
    int input = open("/dev/null", O_RDONLY);
    if (input < 0 || dup2(input, STDIN_FILENO) < 0)
    {
        perror("native-session: /dev/null");
        return -1;
    }
    if (input != STDIN_FILENO)
    {
        close(input);
    }
    return 0;
}

static pid_t launch(struct session* s, const char* path, int channel, int engine)
{
    pid_t pid = fork();
    if (pid)
    {
        return pid;
    }
    close(s->manager);
    if (enter(s))
    {
        _exit(126);
    }
    char fd[16];
    snprintf(fd, sizeof(fd), "%d", channel);
    if (fcntl(channel, F_SETFD, 0) || setenv(engine ? "OK_IME_START_FD" : "OK_SHELL_START_FD", fd, 1))
    {
        _exit(126);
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
    /* The step that failed is in the message: the program itself may have
     * died before it could say anything. */
    const char* step = NULL;
    errno = 0;
    if (pid <= 0)
    {
        step = "fork";
    }
    else if (!ti_start_byte(pair[0], 0, 'R', deadline) || stopping)
    {
        step = "first answer";
    }
    else if (designate(s, engine, pid))
    {
        step = "designation";
    }
    else if (!ti_start_byte(pair[0], 1, 'G', deadline))
    {
        step = "permission to start";
    }
    else if (!ti_start_byte(pair[0], 0, 'S', deadline))
    {
        step = "start";
    }
    else if (
        observe(s, &info)
        || (engine ? !(info.flags & OK_WINDOW_DESKTOP_INPUT_METHOD) : !info.shell || info.shell_pid != (uint32_t)pid)
    )
    {
        step = "registration";
    }
    int error = errno;
    if (pid > 0)
    {
        *child = pid;
    }
    int status = 0;
    if (step || reap_status(child, WNOHANG, &status))
    {
        if (step && *child)
        {
            reap_status(child, WNOHANG, &status);
        }
        fprintf(
            stderr,
            "native-session: desktop %u: %s: no %s (errno %d, status 0x%x)\n",
            s->desktop,
            path,
            step ? step : "lasting process",
            error,
            (unsigned)status
        );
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
        s->used = 0;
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
        start_service(s, path, 0);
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

/* Only one command is outstanding on each private stream. */
static int receive(int fd, struct native_command* command, size_t* used)
{
    ssize_t n = read(fd, (char*)command + *used, sizeof(*command) - *used);
    if (n <= 0)
    {
        return n < 0 && (errno == EINTR || errno == EAGAIN) ? 0 : -1;
    }
    *used += (size_t)n;
    if (*used < sizeof(*command))
    {
        return 0;
    }
    *used = 0;
    return 1;
}

static int forward(struct session* s, struct native_command command)
{
    command.desktop = s->desktop;
    if (write(s->owner, &command, sizeof(command)) != sizeof(command))
    {
        return -1;
    }
    struct pollfd p = {.fd = s->owner, .events = POLLIN};
    char answer;
    return poll(&p, 1, TI_START_MS) > 0 && read(p.fd, &answer, 1) == 1 ? answer == '+' : -1;
}

static int first_show(int requested, uint32_t flags)
{
    return requested
           && !(
               flags
               & (OK_WINDOW_DESKTOP_SHOWN | OK_WINDOW_DESKTOP_LOCKED | OK_WINDOW_DESKTOP_LOCK_PENDING
                  | OK_WINDOW_DESKTOP_BLANKED)
           );
}

/* The owner remembers an unfinished first show across manager restarts. */
static int register_desktop(struct session* s, int created, uint32_t flags)
{
    s->starting = first_show(created || s->starting, flags);
    struct native_command registration = {.action = s->starting ? NATIVE_STARTING : NATIVE_BOUND};
    return forward(s, registration) == 1 ? 0 : -1;
}

static int command(struct session* s, struct native_command message)
{
    struct ok_window_desktop_info info;
    if (!s->generation || s->greeter || observe(s, &info) || info.shell != s->generation
        || info.shell_pid != (uint32_t)s->shell || !(info.flags & OK_WINDOW_DESKTOP_SHOWN)
        || (info.flags
            & (OK_WINDOW_DESKTOP_LOCKED | OK_WINDOW_DESKTOP_LOCK_PENDING | OK_WINDOW_DESKTOP_BLANKED
               | OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE)))
    {
        return 0;
    }
    switch (message.action)
    {
        case NATIVE_RUN:
            return forward(s, message);
        case NATIVE_LOCK:
            return !ioctl(s->manager, OK_WINDOW_IOC_LOCK, (unsigned long)s->desktop);
        case NATIVE_LOGOUT:
            s->ending = 1;
            return 1;
        default:
            return 0;
    }
}

static int finish_desktop(struct session* s)
{
    if (!s->ending)
    {
        return 0;
    }
    if (!ioctl(s->manager, OK_WINDOW_IOC_END_DESKTOP, (unsigned long)s->desktop))
    {
        return 1;
    }
    return errno == EBUSY || errno == EINTR ? 0 : -1;
}

static int supervise(struct session* s)
{
    while (!stopping)
    {
        if (s->ending)
        {
            int ended = finish_desktop(s);
            if (ended)
            {
                return ended > 0 ? LOGGED_OUT : 1;
            }
            poll(NULL, 0, 50);
            continue;
        }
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
        if (s->starting && !first_show(1, info.flags) && register_desktop(s, 0, info.flags))
        {
            return 1;
        }
        if (!(info.flags & (OK_WINDOW_DESKTOP_LOCKED | OK_WINDOW_DESKTOP_LOCK_PENDING | OK_WINDOW_DESKTOP_BLANKED)))
        {
            if (supervise_shell(s, &info, now, s->greeter ? "/bin/wlgreeter" : "/bin/wldesktop"))
            {
                return 1;
            }
            if (s->starting && info.shell && info.shell == s->generation && (info.flags & OK_WINDOW_DESKTOP_READY))
            {
                if (ioctl(s->manager, OK_WINDOW_IOC_SHOW_DESKTOP, (unsigned long)s->desktop)
                    || register_desktop(s, 0, OK_WINDOW_DESKTOP_SHOWN))
                {
                    return 1;
                }
            }
            if (!s->greeter && !s->engine && !(info.flags & OK_WINDOW_DESKTOP_INPUT_METHOD) && now >= s->next_engine)
            {
                if (start_service(s, "/bin/pinyin", 1))
                {
                    s->next_engine = ti_start_time() + 1000;
                }
            }
        }
        struct pollfd p[] = {
            {.fd = s->manager, .events = POLLIN},
            {.fd = s->shell_fd, .events = POLLIN},
            {.fd = s->owner, .events = 0}
        };
        int result = poll(p, 3, 500);
        if (result < 0 && errno == EINTR)
        {
            continue;
        }
        if (result < 0 || p[2].revents || (p[0].revents & (POLLERR | POLLHUP | POLLNVAL))
            || (p[0].revents && changes(s->manager)))
        {
            return 1;
        }
        if (p[1].revents)
        {
            int got = receive(s->shell_fd, &s->message, &s->used);
            if (got > 0)
            {
                int result = command(s, s->message);
                if (result < 0)
                {
                    return 1;
                }
                if (write(s->shell_fd, result ? "+" : "-", 1) != 1)
                {
                    got = -1;
                }
            }
            if (got < 0)
            {
                detach_shell(s);
                terminate(&s->shell);
            }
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

static int manage(struct session s)
{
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
    if (!observe(&s, &info) && !runtime_dir(&s) && !register_desktop(&s, created, info.flags))
    {
        result = supervise(&s);
        detach_shell(&s);
    }
    /* Service loss conveys no authority to end the desktop. */
    close(s.manager);
    return result;
}

#define PROGRAMS 64

struct programs
{
    pid_t children[PROGRAMS];
};

static unsigned collect(struct programs* programs, int sig)
{
    unsigned live = 0;
    for (int i = 0; i < PROGRAMS; ++i)
    {
        pid_t* child = &programs->children[i];
        if (!reap(child, WNOHANG))
        {
            if (sig)
            {
                kill(*child, sig);
            }
            ++live;
        }
    }
    return live;
}

static void end_programs(struct programs* programs)
{
    collect(programs, SIGTERM);
    for (int i = 0; i < 100 && collect(programs, 0); ++i)
    {
        poll(NULL, 0, 20);
    }
    collect(programs, SIGKILL);
    for (int i = 0; i < PROGRAMS; ++i)
    {
        reap(&programs->children[i], 0);
    }
}

/* The owner holds only its own children. Never infer membership from a PID list. */
static int run_program(struct session* s, struct programs* programs, char* exec)
{
    if (!s->desktop || s->greeter || exec[0] != '/' || !memchr(exec, 0, sizeof(((struct native_command*)0)->exec)))
    {
        return 0;
    }
    char* argv[16];
    unsigned count = 0;
    for (char* word = exec; word;)
    {
        if (!*word || count == 15)
        {
            return 0;
        }
        argv[count++] = word;
        word = strchr(word, ' ');
        if (word)
        {
            *word++ = 0;
        }
    }
    argv[count] = NULL;
    for (int i = 0; i < PROGRAMS; ++i)
    {
        if (!programs->children[i])
        {
            int pipefd[2];
            if (pipe2(pipefd, O_CLOEXEC))
            {
                return 0;
            }
            pid_t pid = fork();
            if (!pid)
            {
                close(pipefd[0]);
                if (!enter(s))
                {
                    execv(argv[0], argv);
                }
                (void)!write(pipefd[1], "-", 1);
                _exit(127);
            }
            close(pipefd[1]);
            if (pid > 0)
            {
                programs->children[i] = pid;
            }
            char byte;
            struct pollfd p = {.fd = pipefd[0], .events = POLLIN};
            int ok = pid > 0 && poll(&p, 1, TI_START_MS / 2) > 0 && !read(p.fd, &byte, 1);
            close(p.fd);
            return ok;
        }
    }
    return 0;
}

static int serve_manager(struct session* s, struct programs* programs, pid_t manager, int fd)
{
    size_t used = 0;
    struct native_command message;
    int status;
    while (!stopping)
    {
        collect(programs, 0);
        pid_t done = waitpid(manager, &status, WNOHANG);
        if (done == manager)
        {
            return WIFEXITED(status) && WEXITSTATUS(status) == LOGGED_OUT;
        }
        if (done < 0 && errno != EINTR)
        {
            return -1;
        }
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, 250) <= 0)
        {
            continue;
        }
        int got = receive(fd, &message, &used);
        if (got < 0)
        {
            break;
        }
        if (got)
        {
            int accepted = 0;
            if ((message.action == NATIVE_STARTING || message.action == NATIVE_BOUND) && message.desktop
                && (!s->desktop || s->desktop == message.desktop))
            {
                s->starting = message.action == NATIVE_STARTING;
                s->desktop = message.desktop;
                snprintf(s->directory, sizeof(s->directory), "/run/ok-desktop-%u-%u", s->uid, s->desktop);
                s->runtime = s->directory;
                accepted = 1;
            }
            else if (message.action == NATIVE_RUN && message.desktop == s->desktop)
            {
                accepted = run_program(s, programs, message.exec);
            }
            if (write(fd, accepted ? "+" : "-", 1) != 1)
            {
                break;
            }
        }
    }
    if (stopping)
    {
        terminate(&manager);
        return 0;
    }
    while (waitpid(manager, &status, 0) < 0)
    {
        if (errno != EINTR)
        {
            return -1;
        }
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == LOGGED_OUT;
}

static int own(struct session* s)
{
    struct programs programs = {0};
    while (!stopping)
    {
        int pair[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair))
        {
            return 1;
        }
        pid_t pid = fork();
        if (!pid)
        {
            close(pair[0]);
            s->owner = pair[1];
            _exit(manage(*s));
        }
        close(pair[1]);
        int ended = pid < 0 ? -1 : serve_manager(s, &programs, pid, pair[0]);
        close(pair[0]);
        if (ended > 0)
        {
            end_programs(&programs);
            return 0;
        }
        if (ended < 0 || !s->runtime)
        {
            return 1;
        }
        poll(NULL, 0, 1000);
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
    signal(SIGPIPE, SIG_IGN);
    return own(&s);
}
