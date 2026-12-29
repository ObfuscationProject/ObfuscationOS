#include "desktop.h"

#include <ok/syscall.h>
#include "../gui/session/native.h"
#include "../gui/session/shot.h"
#include "../lib/poll_deadline.h"
#include "../lib/startup.h"
#include "../login/system_users.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "audio.h"
#include "fault.h"
#include "launch.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

#define INPUT_METHOD_PROGRAM "/bin/pinyin"
#define BRIDGE_PROGRAM "/usr/pkg/bin/wayland-bridge"
/* The compositor asks here whose the shown desktop is, for the settings'
 * screen size. It serves one manager (apps/window-compositor/controls.hpp). */
#define USERS_PATH CP_DIRECTORY "/display-users"

enum
{
    START_MS = 30000,
    BACKOFF_MS = 250,
    BACKOFF_CAP_MS = 8000,
    STABLE_MS = 10000,
    BRIDGE_FAILURES = 5,
    RETRY_MS = 50,
    USERS_RETRY_MS = 1000,
    APPLICATIONS = 64,
    ARGUMENTS = 16
};

enum phase
{
    GONE,     /* not running, or being killed */
    LOADING,  /* before its 'R': the image is there */
    STARTING, /* it has the role to take, before its 'S' */
    SERVING
};

struct program
{
    const char* name;
    pid_t pid;
    int fd; /* -1: closed */
    enum phase phase;
    uint64_t started, deadline, next;
    unsigned backoff;
};

static int manager = -1;
static uint32_t greeter_desktop;

static struct
{
    uint32_t id, uid, desktop; /* id 0: none */
    int ready;                 /* the shell has shown a picture */
    int shown, locked;         /* locked: the kernel confirmed that nothing of it is on a screen */
    int asked;                 /* LOCK was sent */
    uint64_t active;           /* the last input or the last time it was shown */
    uint64_t idle_check;

    struct application
    {
        pid_t pid;
        char id[32];
    } apps[APPLICATIONS];
    struct native_fault faults[32];
    unsigned pending;
} session;

static struct program shell = {.name = "shell", .fd = -1}, engine = {.name = "input-method", .fd = -1},
                      bridge = {.name = "wayland-bridge", .fd = -1}, greeter = {.name = "greeter", .fd = -1};

static struct
{
    int fd;
    char name[sizeof("wayland-4294967295")];
    struct ok_sockaddr_un address;
    uint64_t inode;
} listener = {.fd = -1};

static unsigned bridge_failures; /* runs in a row that ended badly right after the start */
static int changed;              /* GET_DESKTOPS has something new */
static int no_engine;
static int served; /* dt_step() may start what the session lacks */

/* The shell's one outstanding command. */
static struct
{
    struct native_command message;
    size_t used;
    struct application* child;
    unsigned action; /* waits for the session machine */
    int start_fd;    /* the exec channel of the program it asked for, -1: none */
    uint64_t deadline;
} ask = {.start_fd = -1};

static struct
{
    int fd;
    uint32_t desktop; /* registered or being registered */
    uint64_t retry;
} users = {.fd = -1};

static int call(unsigned long request, void* record)
{
    int result;
    do
    {
        result = ioctl(manager, request, record);
    } while (result < 0 && errno == EINTR);
    return result;
}

static int by_number(unsigned long request, uint32_t desktop)
{
    int result;
    do
    {
        result = ioctl(manager, request, (unsigned long)desktop);
    } while (result < 0 && errno == EINTR);
    return result;
}

static void report(const char* event, const char* name, const char* key, uint64_t value)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SESSIOND event=");
    text_add(&t, event);
    if (name)
    {
        text_ks(&t, "program", name);
    }
    text_kv(&t, key, value);
    text_add(&t, "\n");
    text_emit(STDOUT_FILENO, &t);
}

static int desktops(struct ok_window_desktops* list)
{
    memset(list, 0, sizeof(*list));
    list->size = sizeof(*list);
    if (call(OK_WINDOW_IOC_GET_DESKTOPS, list) < 0)
    {
        return -1;
    }
    if (list->count > OK_WINDOW_MAX_DESKTOPS)
    {
        errno = EPROTO;
        return -1;
    }
    return 0;
}

/* 1: `info` is that desktop. */
static int look(uint32_t desktop, struct ok_window_desktop_info* info)
{
    static struct ok_window_desktops list;
    if (!desktop || desktops(&list) < 0)
    {
        return 0;
    }
    for (unsigned i = 0; i < list.count; ++i)
    {
        if (list.entries[i].desktop == desktop)
        {
            *info = list.entries[i];
            return 1;
        }
    }
    return 0;
}

int dt_open(void)
{
    static struct ok_window_desktops list;
    struct ok_window_connect connect =
        {.size = sizeof(connect), .version = OK_WINDOW_UAPI_VERSION, .role = OK_WINDOW_ROLE_MANAGER};
    manager = open("/dev/windows", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (manager < 0)
    {
        perror("sessiond: /dev/windows");
        return -1;
    }
    if (call(OK_WINDOW_IOC_CONNECT, &connect) < 0)
    {
        perror("sessiond: the role of window manager");
        return -1;
    }
    if (desktops(&list) < 0)
    {
        perror("sessiond: the list of desktops");
        return -1;
    }
    for (unsigned i = 0; i < list.count; ++i)
    {
        const struct ok_window_desktop_info* d = &list.entries[i];
        if ((d->flags & OK_WINDOW_DESKTOP_GREETER) && d->uid == OK_SYSTEM_GREETER_UID)
        {
            greeter_desktop = d->desktop;
            continue;
        }
        /* A lock of the last moment has to leave the screen first. The kernel
         * blanks it within a second. */
        for (unsigned tries = 0; by_number(OK_WINDOW_IOC_END_DESKTOP, d->desktop) < 0; ++tries)
        {
            if (errno != EBUSY || tries == 5000 / RETRY_MS)
            {
                perror("sessiond: an earlier desktop");
                return -1;
            }
            poll(0, 0, RETRY_MS);
        }
        report("stale-desktop", 0, "desktop", d->desktop);
    }
    return 0;
}

/* ---- Programs ---- */

static void hang_up(struct program* p)
{
    if (p->fd >= 0)
    {
        close(p->fd);
        p->fd = -1;
    }
}

static void drop_ask(void)
{
    if (ask.start_fd >= 0)
    {
        close(ask.start_fd);
    }
    memset(&ask, 0, sizeof(ask));
    ask.start_fd = -1;
}

/* It exits; dt_exited() has the rest. */
static void stop(struct program* p, const char* why)
{
    struct text_line t;
    if (p->phase == GONE)
    {
        return;
    }
    text_reset(&t);
    text_add(&t, "OK_SESSIOND event=program-stopped");
    text_ks(&t, "program", p->name);
    text_kv(&t, "pid", (uint64_t)p->pid);
    text_ks(&t, "reason", why);
    text_add(&t, "\n");
    text_emit(STDOUT_FILENO, &t);
    hang_up(p);
    p->phase = GONE;
    if (p == &shell)
    {
        drop_ask();
    }
    kill(p->pid, SIGKILL);
}

static void begin(struct program* p, pid_t pid, int fd, uint64_t now)
{
    hang_up(p);
    p->pid = pid;
    p->fd = fd;
    p->phase = LOADING;
    p->started = now;
    p->deadline = now + START_MS;
}

/* The role goes to the child's next open of /dev/windows, and only then may it
 * open: no other program of the user can take it. */
static void grant(struct program* p, uint32_t desktop, uint64_t now)
{
    struct ok_window_designate r =
        {.size = sizeof(r), .desktop = desktop, .pid = (uint32_t)p->pid, .flags = OK_WINDOW_DESIGNATE_NEXT_OPEN};
    if (call(p == &engine ? OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD : OK_WINDOW_IOC_DESIGNATE_SHELL, &r) < 0)
    {
        stop(p, errno == EBUSY ? "role-taken" : "designation");
        return;
    }
    if (pr_permit(p->fd) < 0)
    {
        stop(p, "permission");
        return;
    }
#if OK_STARTUP_TRACE
    startup_mark("sessiond", "granted", p->name);
#endif
    p->phase = STARTING;
    p->deadline = now + START_MS;
}

void dt_shell_started(pid_t pid, int channel, uint64_t now)
{
    begin(&shell, pid, channel, now);
    grant(&shell, session.desktop, now);
}

void dt_greeter_started(pid_t pid, int channel, uint64_t now)
{
    begin(&greeter, pid, channel, now);
}

static void application_exit(pid_t pid, int status)
{
    for (unsigned i = 0; i < APPLICATIONS; ++i)
    {
        struct application* app = &session.apps[i];
        if (app->pid != pid)
        {
            continue;
        }
        app->pid = 0;
        unsigned fault = program_fault(status);
        if (!fault)
        {
            return;
        }
        log_fault(app->id, fault);
        for (unsigned j = 0; j < session.pending; ++j)
        {
            if (!strcmp(session.faults[j].id, app->id))
            {
                return;
            }
        }
        if (session.pending < sizeof(session.faults) / sizeof(session.faults[0]))
        {
            struct native_fault* event = &session.faults[session.pending++];
            *event = (struct native_fault){.tag = '!'};
            strcpy(event->id, app->id);
        }
        return;
    }
}

static void unlisten(void);

int dt_exited(pid_t pid, int status, uint64_t now)
{
    struct program* p = pid == shell.pid     ? &shell
                        : pid == engine.pid  ? &engine
                        : pid == greeter.pid ? &greeter
                        : pid == bridge.pid  ? &bridge
                                             : 0;
    if (!p)
    {
        application_exit(pid, status);
        return 0;
    }
    uint32_t desktop = p == &greeter ? greeter_desktop : session.desktop;
    if (desktop && p != &bridge)
    {
        /* A grant it did not use must not wait for whoever gets its number. */
        struct ok_window_designate none = {.size = sizeof(none), .desktop = desktop};
        call(p == &engine ? OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD : OK_WINDOW_IOC_DESIGNATE_SHELL, &none);
    }
    if (p->phase != GONE)
    {
        report("program-exit", p->name, "pid", (uint64_t)pid);
    }
    if (now - p->started >= STABLE_MS)
    {
        p->backoff = 0;
    }
    if (p == &bridge)
    {
        bridge_failures = status && now - p->started < STABLE_MS ? bridge_failures + 1 : 0;
        if (bridge_failures == BRIDGE_FAILURES)
        {
            /* Its package is gone or broken. A client is better refused than left waiting. */
            report("bridge-closed", p->name, "failures", bridge_failures);
            unlisten();
        }
    }
    unsigned wait = (unsigned)BACKOFF_MS << p->backoff;
    if (wait < BACKOFF_CAP_MS)
    {
        ++p->backoff;
    }
    hang_up(p);
    p->pid = 0;
    p->phase = GONE;
    p->next = now + (wait < BACKOFF_CAP_MS ? wait : BACKOFF_CAP_MS);
    if (p == &shell)
    {
        drop_ask();
    }
    return 1;
}

int dt_serving(void)
{
    return shell.phase == SERVING;
}

pid_t dt_shell(void)
{
    return shell.pid;
}

static void start(
    struct program* p,
    const struct pr_launch* like,
    const char* program,
    const char* channel,
    uint64_t now
)
{
    struct pr_launch launch = *like;
    int fd;
    launch.program = program;
    launch.arguments = 0;
    launch.channel = channel;
    pid_t pid = pr_add(PR_DESKTOP, &launch, &fd);
    if (pid < 0)
    {
        p->next = now + BACKOFF_CAP_MS;
        report("program-failed", p->name, "errno", (uint64_t)errno);
        return;
    }
    begin(p, pid, fd, now);
}

/* A program whose session is ending leaves on its own; TERM is on its way. */
static void leave(struct program* p, const char* why)
{
    if (served || p == &greeter)
    {
        stop(p, why);
        return;
    }
    hang_up(p);
    p->phase = GONE;
    if (p == &shell)
    {
        drop_ask();
    }
}

/* Follow one program from its image to its service. */
static void follow(struct program* p, uint32_t desktop, uint64_t now)
{
    if (p->phase != LOADING && p->phase != STARTING)
    {
        return;
    }
    char byte;
    ssize_t count = read(p->fd, &byte, 1);
    if (count < 0 && (errno == EAGAIN || errno == EINTR))
    {
        if (now >= p->deadline)
        {
            stop(p, "start-timeout");
        }
        return;
    }
    if (count != 1 || byte != (p->phase == LOADING ? 'R' : 'S'))
    {
        leave(p, "start");
    }
    else if (p->phase == LOADING)
    {
        grant(p, desktop, now);
    }
    else
    {
#if OK_STARTUP_TRACE
        startup_mark("sessiond", "serving", p->name);
#endif
        p->phase = SERVING;
        if (p != &shell)
        {
            hang_up(p);
        }
        report("program-ready", p->name, "pid", (uint64_t)p->pid);
    }
}

/* ---- Commands of the shell ---- */

static void answer(int accepted)
{
    memset(&ask.message, 0, sizeof(ask.message));
    ask.used = 0;
    ask.child = 0;
    ask.action = 0;
    if (shell.phase == SERVING && st_send(shell.fd, accepted ? "+" : "-", 1) != 1)
    {
        stop(&shell, "channel");
    }
}

/* Connect as the manager. A second copy of the program cannot acquire this channel. */
static int screenshot_channel(void)
{
    struct ok_window_desktop_info info;
    if (shell.phase != SERVING || session.uid < OK_USER_FIRST_UID || !session.shown || session.asked || session.locked
        || !look(session.desktop, &info) || info.uid != session.uid || info.shell_pid != (uint32_t)shell.pid
        || (info.flags
            & (OK_WINDOW_DESKTOP_SHOWN | OK_WINDOW_DESKTOP_GREETER | OK_WINDOW_DESKTOP_LOCKED
               | OK_WINDOW_DESKTOP_LOCK_PENDING | OK_WINDOW_DESKTOP_BLANKED))
               != OK_WINDOW_DESKTOP_SHOWN)
    {
        return -1;
    }
    struct ok_sockaddr_un address = {.family = OK_AF_UNIX};
    memcpy(address.path, SHOT_SOCKET, sizeof(SHOT_SOCKET));
    struct ok_ucred peer;
    struct shot_grant grant = {.desktop = session.desktop, .uid = session.uid};
    int fd = st_socket();
    if (fd < 0)
    {
        return -1;
    }
    if (fd < 3 || ok_connect(fd, &address, (ok_socklen_t)(2 + sizeof(SHOT_SOCKET))) < 0 || st_peer(fd, &peer) < 0
        || peer.uid != OK_SYSTEM_DISPLAY_UID || st_send(fd, &grant, sizeof(grant)) != sizeof(grant))
    {
        close(fd);
        return -1;
    }
    return fd;
}

/* The words of an entry, separated by single spaces. */
static int run(const struct pr_launch* like, uint64_t now)
{
    char *words[ARGUMENTS + 1], *at = ask.message.exec;
    unsigned count = 0;
    size_t size = 0;
    while (size < sizeof(ask.message.exec) && at[size])
    {
        ++size;
    }
    if (!like || at[0] != '/' || size == sizeof(ask.message.exec))
    {
        return -1;
    }
    if (ask.message.action == NATIVE_DOCUMENT)
    {
        if (ask.message.id[sizeof(ask.message.id) - 1] || ask.message.shot)
        {
            return -1;
        }
        const char* reader = !strcmp(ask.message.id, "editor")   ? "/bin/wledit"
                             : !strcmp(ask.message.id, "viewer") ? "/bin/wlviewer"
                             : !strcmp(ask.message.id, "files")  ? "/bin/wlfiles"
                                                                 : NULL;
        if (!reader)
        {
            return -1;
        }
        words[count++] = (char*)reader;
        words[count++] = at;
        at = NULL;
    }
    while (at)
    {
        if (!*at || *at == ' ' || count == ARGUMENTS)
        {
            return -1;
        }
        words[count++] = at;
        at = strchr(at, ' ');
        if (at)
        {
            *at++ = 0;
        }
    }
    words[count] = 0;
    struct pr_launch launch = *like;
    launch.program = words[0];
    launch.arguments = words;
    launch.channel = 0;
    const char* id = ask.message.id;
    if (!id[0] || id[sizeof(ask.message.id) - 1])
    {
        return -1;
    }
    for (unsigned i = 0; id[i]; ++i)
    {
        if (!strchr("abcdefghijklmnopqrstuvwxyz0123456789-", id[i]))
        {
            return -1;
        }
    }
    launch.shot_fd = 0;
    char mode[] = "0";
    if (!strcmp(words[0], SHOT_PROGRAM))
    {
        if (count != 1 || ask.message.shot > SHOT_AREA || like->uid != session.uid
            || (launch.shot_fd = screenshot_channel()) < 0)
        {
            return -1;
        }
        if (ask.message.shot)
        {
            mode[0] += ask.message.shot;
            words[1] = mode;
            words[2] = 0;
        }
    }
    for (unsigned i = 0; i < APPLICATIONS; ++i)
    {
        struct application* app = &session.apps[i];
        if (!app->pid)
        {
            pid_t pid = pr_add(PR_DESKTOP, &launch, &ask.start_fd);
            if (launch.shot_fd > 0)
            {
                close(launch.shot_fd);
            }
            if (pid < 0)
            {
                return -1;
            }
            app->pid = pid;
            strcpy(app->id, id);
            ask.child = app;
            ask.deadline = now + START_MS;
            return 0;
        }
    }
    if (launch.shot_fd > 0)
    {
        close(launch.shot_fd);
    }
    return -1;
}

static void listen_to_shell(const struct pr_launch* like, uint64_t now)
{
    if (ask.start_fd >= 0)
    {
        /* The channel closes with the exec. A byte before that is a failure. */
        char byte;
        ssize_t count = read(ask.start_fd, &byte, 1);
        const int waits = count < 0 && (errno == EAGAIN || errno == EINTR);
        if (waits && now < ask.deadline)
        {
            return;
        }
        close(ask.start_fd);
        ask.start_fd = -1;
        if (waits)
        {
            kill(ask.child->pid, SIGKILL); /* its slot goes with its exit */
        }
        else if (count)
        {
            ask.child->pid = 0;
        }
        answer(!count);
    }
    if (shell.phase != SERVING || ask.action)
    {
        return;
    }
    ssize_t count = read(shell.fd, (char*)&ask.message + ask.used, sizeof(ask.message) - ask.used);
    if (count < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return;
    }
    if (count <= 0)
    {
        leave(&shell, "channel");
        return;
    }
    ask.used += (size_t)count;
    if (ask.used < sizeof(ask.message))
    {
        return;
    }
    switch (ask.message.action)
    {
        case NATIVE_IDENTIFY:
        {
            struct native_fault identity = {.tag = '?'};
            for (unsigned i = 0; like && i < APPLICATIONS; i++)
            {
                if (session.apps[i].pid > 0 && (uint32_t)session.apps[i].pid == ask.message.shot)
                {
                    strcpy(identity.id, session.apps[i].id);
                    break;
                }
            }
            ask.used = 0;
            memset(&ask.message, 0, sizeof(ask.message));
            if (st_send(shell.fd, &identity, sizeof(identity)) != sizeof(identity))
            {
                stop(&shell, "channel");
            }
            break;
        }
        case NATIVE_DOCUMENT:
        case NATIVE_RUN:
            if (run(like, now) < 0)
            {
                answer(0);
            }
            break;
        case NATIVE_LOCK:
        case NATIVE_LOGOUT:
        case NATIVE_REBOOT:
        case NATIVE_SHUTDOWN:
            ask.action = ask.message.action;
            break;
        default:
            answer(0);
            break;
    }
}

uint32_t dt_desktop(void)
{
    return session.desktop;
}

unsigned dt_command(void)
{
    return ask.action;
}

void dt_reply(int accepted)
{
    if (ask.action)
    {
        answer(accepted);
    }
}

/* ---- The compositor's list of owners ---- */

static void users_close(uint64_t now)
{
    if (users.fd >= 0)
    {
        close(users.fd);
    }
    users.fd = -1;
    users.desktop = 0;
    users.retry = now + USERS_RETRY_MS;
}

/* A new connection starts with an empty list, so one registration is enough
 * and a closed connection takes it back. */
static void users_step(uint64_t now)
{
    if (users.fd >= 0)
    {
        char byte;
        ssize_t count = read(users.fd, &byte, 1);
        if (!count || (count < 0 && errno != EAGAIN && errno != EINTR) || users.desktop != session.desktop)
        {
            uint64_t retry = users.desktop != session.desktop ? now : now + USERS_RETRY_MS;
            users_close(now);
            users.retry = retry;
        }
        return;
    }
    if (!session.shown || session.asked || !session.desktop || now < users.retry)
    {
        return;
    }
    users.retry = now + USERS_RETRY_MS;
    struct ok_sockaddr_un address = {.family = OK_AF_UNIX};
    struct ok_ucred peer;
    int fd = st_socket();
    if (fd < 0)
    {
        return;
    }
    memcpy(address.path, USERS_PATH, sizeof(USERS_PATH));
    const uint32_t update[3] = {1, session.desktop, session.uid};
    if (ok_connect(fd, &address, (ok_socklen_t)(2 + sizeof(USERS_PATH))) < 0 || st_peer(fd, &peer) < 0
        || peer.uid != OK_SYSTEM_DISPLAY_UID || st_send(fd, update, sizeof(update)) != sizeof(update))
    {
        close(fd);
        return;
    }
    users.fd = fd;
    users.desktop = session.desktop;
    /* Losing the previous compositor's seat also revoked playback. */
    if (served && !session.locked)
    {
        session_audio_activate(session.uid);
    }
}

static void number(char* out, uint32_t value)
{
    char digits[10];
    unsigned used = 0;
    do
    {
        digits[used++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (used)
    {
        *out++ = digits[--used];
    }
    *out = 0;
}

/* ---- Optional Wayland socket ---- */

const char* dt_wayland(void)
{
    return listener.fd >= 0 ? listener.name : 0;
}

static void unlisten(void)
{
    if (listener.fd >= 0)
    {
        struct stat node;
        if (!lstat(listener.address.path, &node) && (node.st_mode & 0170000) == 0140000
            && node.st_ino == listener.inode)
        {
            unlink(listener.address.path);
        }
        close(listener.fd);
        listener.fd = -1;
    }
}

void dt_listen(void)
{
    struct stat node;
    if (listener.fd >= 0 || !session.uid || stat(BRIDGE_PROGRAM, &node) < 0 || !S_ISREG(node.st_mode)
        || !(node.st_mode & 0001))
    {
        return;
    }
    static const char prefix[] = "wayland-";
    memcpy(listener.name, prefix, sizeof(prefix) - 1);
    number(listener.name + sizeof(prefix) - 1, session.desktop);
    struct ok_sockaddr_un* address = &listener.address;
    address->family = OK_AF_UNIX;
    pr_runtime_path(address->path, session.uid);
    size_t n = strlen(address->path);
    address->path[n++] = '/';
    memcpy(address->path + n, listener.name, strlen(listener.name) + 1);
    int fd = st_socket();
    if (fd < 0)
    {
        return;
    }
    /* The private directory controls access. Do not follow a user link with chmod or chown. */
    long mask = ok_syscall_ret(ok_syscall1(OK_SYS_UMASK, 0111));
    if (mask < 0)
    {
        close(fd);
        return;
    }
    int bound = ok_bind(fd, address, (ok_socklen_t)(2 + strlen(address->path) + 1));
    long restored = ok_syscall_ret(ok_syscall1(OK_SYS_UMASK, mask));
    if (bound < 0 || lstat(address->path, &node) < 0 || (node.st_mode & 0170000) != 0140000 || node.st_uid)
    {
        close(fd);
        return;
    }
    listener.fd = fd;
    listener.inode = node.st_ino;
    if (restored < 0 || ok_listen(fd, 16) < 0)
    {
        unlisten();
    }
}

static void activate(const struct pr_launch* like, uint64_t now)
{
    if (listener.fd < 0 || bridge.pid || now < bridge.next)
    {
        return;
    }
    bridge.next = 0;
    /* Leave the queue intact, including a connect racing an idle exit. */
    struct pollfd ready = {.fd = listener.fd, .events = POLLIN};
    if (poll(&ready, 1, 0) <= 0 || !(ready.revents & POLLIN))
    {
        return;
    }
    char digits[11];
    number(digits, (uint32_t)listener.fd);
    char* arguments[] = {BRIDGE_PROGRAM, "--listen-fd", digits, 0};
    struct pr_launch launch = *like;
    launch.program = BRIDGE_PROGRAM;
    launch.arguments = arguments;
    launch.listen_fd = listener.fd;
    pid_t pid = pr_add(PR_DESKTOP, &launch, 0);
    if (pid < 0)
    {
        bridge.next = now + BACKOFF_CAP_MS;
        report("program-failed", bridge.name, "errno", (uint64_t)errno);
        return;
    }
    bridge.pid = pid;
    bridge.phase = SERVING;
    bridge.started = now;
    report("program-start", bridge.name, "pid", (uint64_t)pid);
}

/* ---- Requests and events of the session machine ---- */

static uint32_t create(uint32_t uid, uint32_t flags)
{
    struct ok_window_desktop r = {.size = sizeof(r), .uid = uid, .flags = flags};
    return call(OK_WINDOW_IOC_CREATE_DESKTOP, &r) < 0 ? 0 : r.desktop;
}

static int failed(struct cp_message* m, const char* code)
{
    m->kind = CP_ERROR;
    memcpy(m->code, code, strlen(code) + 1);
    return 1;
}

int dt_request(enum cp_request request, uint32_t id, uint32_t uid, uint64_t now, struct cp_message* m)
{
    memset(m, 0, sizeof(*m));
    m->kind = CP_OK;
    if (request != CP_GREETER && request != CP_START && request != CP_STATUS && (!session.id || session.id != id))
    {
        return failed(m, "unknown");
    }
    switch (request)
    {
        case CP_GREETER:
            if (!greeter_desktop && !(greeter_desktop = create(uid, OK_WINDOW_DESKTOP_GREETER)))
            {
                return failed(m, "desktop");
            }
            /* A lock already shows it. */
            if (!session.id && by_number(OK_WINDOW_IOC_SHOW_DESKTOP, greeter_desktop) < 0)
            {
                return failed(m, "show");
            }
            number(m->display, greeter_desktop);
            return 1;
        case CP_START:
        {
            if (session.id)
            {
                return failed(m, "busy");
            }
            uint32_t desktop = create(uid, 0);
            if (!desktop)
            {
                return failed(m, "desktop");
            }
            memset(&session, 0, sizeof(session));
            session.id = id;
            session.uid = uid;
            session.desktop = desktop;
            shell.backoff = engine.backoff = bridge.backoff = 0;
            bridge_failures = 0;
            shell.next = engine.next = bridge.next = 0;
            number(m->display, desktop);
            return 1;
        }
        case CP_LOCK:
            if (!session.asked)
            {
                if (by_number(OK_WINDOW_IOC_LOCK, session.desktop) < 0)
                {
                    return failed(m, "lock");
                }
                /* Revoke even a delayed capture if a blank substitutes for the greeter frame. */
                users_close(now);
                session.asked = 1;
                session.locked = 0;
            }
            return session.locked;
        case CP_UNLOCK:
            if (by_number(OK_WINDOW_IOC_UNLOCK, session.desktop) < 0
                || by_number(OK_WINDOW_IOC_SHOW_DESKTOP, session.desktop) < 0)
            {
                return failed(m, "show");
            }
            session.asked = session.locked = 0;
            users.retry = now;
            session.active = now;
            session.idle_check = 0;
            return 1;
        case CP_END:
            unlisten();
            if (by_number(OK_WINDOW_IOC_END_DESKTOP, session.desktop) < 0 && errno != ENXIO)
            {
                return errno == EBUSY ? 0 : failed(m, "end");
            }
            memset(&session, 0, sizeof(session));
            if (greeter_desktop)
            {
                by_number(OK_WINDOW_IOC_SHOW_DESKTOP, greeter_desktop);
            }
            return 1;
        case CP_STATUS:
            m->kind = CP_STATUS_REPLY;
            m->active = session.id;
            m->sessions = session.id != 0;
            m->locked = session.asked;
            /* A timed status reply can also grant playback. */
            m->ready = session.ready && session.shown;
            return 1;
    }
    return failed(m, "unknown");
}

int dt_event(uint64_t now, uint32_t idle_seconds, struct cp_message* m)
{
    struct ok_window_desktop_info info;
    memset(m, 0, sizeof(*m));
    if (changed)
    {
        changed = 0;
        if (look(session.desktop, &info))
        {
            if ((info.flags & OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE) && shell.phase == SERVING
                && info.shell_pid == (uint32_t)shell.pid)
            {
                stop(&shell, "unresponsive");
            }
            const int ready = shell.phase == SERVING && (info.flags & OK_WINDOW_DESKTOP_READY);
            session.ready |= ready;
            if (ready && !session.shown && !session.asked)
            {
                if (by_number(OK_WINDOW_IOC_SHOW_DESKTOP, session.desktop) < 0)
                {
                    report("show-failed", 0, "errno", (uint64_t)errno);
                }
                else
                {
                    session.shown = 1;
                    session.active = now;
                    m->kind = CP_READY;
                    m->id = session.id;
                    return 1;
                }
            }
        }
    }
    if (session.shown && !session.asked && now >= session.idle_check)
    {
        if (!look(session.desktop, &info))
        {
            session.idle_check = now + RETRY_MS;
            return 0;
        }
        const uint64_t input = info.activity_ns / 1000000u, limit = (uint64_t)idle_seconds * 1000;
        if (input > session.active)
        {
            session.active = input;
        }
        if (now >= session.active + limit)
        {
            session.idle_check = now + USERS_RETRY_MS;
            m->kind = CP_IDLE;
            m->seconds = idle_seconds;
            return 1;
        }
        session.idle_check = session.active + limit;
    }
    return 0;
}

/* ---- The loop ---- */

static int read_manager(void)
{
    struct ok_window_event batch[8];
    for (;;)
    {
        ssize_t count = read(manager, batch, sizeof(batch));
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count < 0 && errno == EAGAIN)
        {
            return 0;
        }
        if (count <= 0 || (size_t)count % sizeof(batch[0]))
        {
            return -1;
        }
        for (size_t i = 0; i < (size_t)count / sizeof(batch[0]); ++i)
        {
            if (batch[i].type == OK_WINDOW_EVENT_LOCKED && session.asked
                && (uint32_t)batch[i].values[0] == session.desktop)
            {
                session.locked = 1;
            }
            changed |= batch[i].type == OK_WINDOW_EVENT_DESKTOPS_CHANGED;
        }
    }
}

int dt_step(uint64_t now, const struct pr_launch* like)
{
    if (read_manager() < 0)
    {
        return -1;
    }
    served = like != 0;
    const enum phase before = shell.phase;
    follow(&shell, session.desktop, now);
    follow(&engine, session.desktop, now);
    follow(&greeter, greeter_desktop, now);
    if (before != SERVING && shell.phase == SERVING)
    {
        changed = 1; /* its first picture may already be there */
    }
    if (shell.phase == SERVING)
    {
        listen_to_shell(like, now);
        while (like && !session.asked && shell.phase == SERVING && session.pending && ask.start_fd < 0 && !ask.action)
        {
            const size_t size = sizeof(session.faults[0]);
            ssize_t n = st_send(shell.fd, session.faults, size);
            if (n != (ssize_t)size)
            {
                if (n >= 0 || (errno != EAGAIN && errno != EINTR))
                {
                    leave(&shell, "channel");
                }
                break;
            }
            --session.pending;
            memmove(session.faults, session.faults + 1, session.pending * size);
        }
    }
    if (like && session.desktop)
    {
        activate(like, now);
        if (shell.pid && shell.phase == GONE)
        {
            kill(shell.pid, SIGKILL); /* it hung up while the session was locked */
        }
        if (!shell.pid && now >= shell.next)
        {
            start(&shell, like, like->program, "OK_SHELL_START_FD", now);
        }
        if (!engine.pid && !no_engine && shell.phase == SERVING && now >= engine.next)
        {
            struct stat program;
            no_engine = stat(INPUT_METHOD_PROGRAM, &program) < 0;
            if (!no_engine)
            {
                start(&engine, like, INPUT_METHOD_PROGRAM, "OK_IME_START_FD", now);
            }
        }
    }
    users_step(now);
    return 0;
}

unsigned dt_poll(struct pollfd out[DT_POLLS])
{
    unsigned used = 0;
    out[used++] = (struct pollfd){.fd = manager, .events = POLLIN};
    if (served && listener.fd >= 0 && !bridge.pid && !bridge.next)
    {
        out[used++] = (struct pollfd){.fd = listener.fd, .events = POLLIN};
    }
    if (shell.fd >= 0 && ask.start_fd < 0 && !ask.action)
    {
        out[used++] = (struct pollfd){
            .fd = shell.fd,
            .events = POLLIN | (shell.phase == SERVING && served && !session.asked && session.pending ? POLLOUT : 0)
        };
    }
    if (ask.start_fd >= 0)
    {
        out[used++] = (struct pollfd){.fd = ask.start_fd, .events = POLLIN};
    }
    if (engine.fd >= 0)
    {
        out[used++] = (struct pollfd){.fd = engine.fd, .events = POLLIN};
    }
    if (greeter.fd >= 0)
    {
        out[used++] = (struct pollfd){.fd = greeter.fd, .events = POLLIN};
    }
    if (users.fd >= 0)
    {
        /* It closes with the window compositor. The successor has to be told. */
        out[used++] = (struct pollfd){.fd = users.fd, .events = POLLIN};
    }
    return used;
}

int dt_timeout(int timeout, uint64_t now)
{
    const struct program* all[] = {&shell, &engine, &greeter};
    for (unsigned i = 0; i < 3; ++i)
    {
        if (all[i]->phase == LOADING || all[i]->phase == STARTING)
        {
            timeout = poll_until(timeout, now, all[i]->deadline);
        }
    }
    if (served && session.desktop)
    {
        if (listener.fd >= 0 && bridge.next && !bridge.pid)
        {
            timeout = poll_until(timeout, now, bridge.next);
        }
        if (!shell.pid)
        {
            timeout = poll_until(timeout, now, shell.next);
        }
        if (!engine.pid && !no_engine && shell.phase == SERVING)
        {
            timeout = poll_until(timeout, now, engine.next);
        }
    }
    if (ask.start_fd >= 0)
    {
        timeout = poll_until(timeout, now, ask.deadline);
    }
    if (session.shown && !session.asked)
    {
        timeout = poll_until(timeout, now, session.idle_check);
    }
    if (session.shown && !session.asked && users.fd < 0)
    {
        timeout = poll_until(timeout, now, users.retry);
    }
    return changed ? 0 : timeout;
}
