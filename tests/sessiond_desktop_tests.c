/* sessiond as the kernel's window manager (apps/sessiond/desktop.c). The
 * kernel, the programs' starts and the clock are stand-ins; the channels to
 * the programs are real. scope=model: no kernel, no guest. */
#define _GNU_SOURCE
#include "idle_clock.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static int model_ioctl(int fd, unsigned long request, ...);
static int model_open(const char* path, int flags, ...);
static int model_kill(pid_t pid, int number);
static int model_stat(const char* path, struct stat* info);
static int model_lstat(const char* path, struct stat* info);
#define ioctl model_ioctl
#define open model_open
#define kill model_kill
#define stat(path, info) model_stat(path, info)
#define lstat model_lstat
#include "../apps/sessiond/desktop.c"
#undef open
#undef kill
#undef lstat

#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                       \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

static unsigned checks;
static uint64_t now = 1000;
static unsigned audio_checks;

void session_audio_activate(uint32_t uid)
{
    CHECK(served && session.shown && !session.locked && !session.asked && users.fd >= 0 && uid == session.uid);
    ++audio_checks;
}

/* The kernel. */
static struct ok_window_desktops kernel;
static uint32_t numbers = 40, shown_desktop, locked_desktop;
static struct ok_window_designate role[2], last_role[2]; /* shell, engine */
static int events[2], busy_ends, refuse_lock, refuse_role;

static struct ok_window_desktop_info* find(uint32_t desktop)
{
    for (unsigned i = 0; i < kernel.count; ++i)
    {
        if (kernel.entries[i].desktop == desktop)
        {
            return &kernel.entries[i];
        }
    }
    return 0;
}

static int refuse(int error)
{
    errno = error;
    return -1;
}

static int model_open(const char* path, int flags, ...)
{
    CHECK(!strcmp(path, "/dev/windows") && (flags & O_CLOEXEC) && (flags & O_NONBLOCK));
    return events[0];
}

static int model_ioctl(int fd, unsigned long request, ...)
{
    va_list list;
    va_start(list, request);
    void* record = va_arg(list, void*);
    va_end(list);
    CHECK(fd == events[0]);
    const uint32_t desktop = (uint32_t)(uintptr_t)record;
    switch (request)
    {
        case OK_WINDOW_IOC_CONNECT:
            CHECK(((struct ok_window_connect*)record)->role == OK_WINDOW_ROLE_MANAGER);
            return 0;
        case OK_WINDOW_IOC_GET_DESKTOPS:
        {
            struct ok_window_desktops* out = record;
            CHECK(out->size == sizeof(*out));
            *out = kernel;
            out->size = sizeof(*out);
            return 0;
        }
        case OK_WINDOW_IOC_CREATE_DESKTOP:
        {
            struct ok_window_desktop* r = record;
            struct ok_window_desktop_info* d = &kernel.entries[kernel.count++];
            memset(d, 0, sizeof(*d));
            d->desktop = r->desktop = ++numbers;
            d->uid = r->uid;
            d->flags = r->flags;
            return 0;
        }
        case OK_WINDOW_IOC_SHOW_DESKTOP:
            CHECK(find(desktop));
            if (locked_desktop == desktop)
            {
                return refuse(EBUSY);
            }
            shown_desktop = desktop;
            return 0;
        case OK_WINDOW_IOC_LOCK:
            if (refuse_lock)
            {
                return refuse(ENXIO);
            }
            locked_desktop = desktop;
            return 0;
        case OK_WINDOW_IOC_UNLOCK:
            CHECK(locked_desktop == desktop);
            locked_desktop = 0;
            return 0;
        case OK_WINDOW_IOC_END_DESKTOP:
            if (busy_ends)
            {
                --busy_ends;
                return refuse(EBUSY);
            }
            {
                struct ok_window_desktop_info* d = find(desktop);
                CHECK(d);
                *d = kernel.entries[--kernel.count];
                return 0;
            }
        case OK_WINDOW_IOC_DESIGNATE_SHELL:
        case OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD:
        {
            const int which = request == OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD;
            const struct ok_window_designate* r = record;
            CHECK(find(r->desktop));
            if (refuse_role && r->pid)
            {
                return refuse(EBUSY);
            }
            role[which] = *r;
            if (r->pid)
            {
                CHECK(r->flags == OK_WINDOW_DESIGNATE_NEXT_OPEN);
                last_role[which] = *r;
            }
            return 0;
        }
    }
    CHECK(!"an unknown request");
    return -1;
}

static void event(uint32_t type, uint32_t desktop)
{
    struct ok_window_event e = {.type = type};
    e.values[0] = (int32_t)desktop;
    CHECK(write(events[1], &e, sizeof(e)) == sizeof(e));
}

/* The programs. */
static struct
{
    pid_t pid;
    int far; /* the program's end of its channel */
    char program[64], channel[32], argument[64];
    unsigned arguments;
} child;

static pid_t pids = 1000000;
static unsigned starts, killed;
static pid_t last_killed;
static int have_engine = 1, start_error;
static int installed, binding, pending;

void pr_runtime_path(char out[PR_RUNTIME_PATH], uint32_t uid)
{
    CHECK(uid == 1000);
    strcpy(out, ".");
}

long ok_syscall1(long op, long mask)
{
    CHECK(op == OK_SYS_UMASK);
    return umask((mode_t)mask);
}

long ok_syscall_ret(long result)
{
    return result;
}

long ok_syscall6(long op, long job, long b, long c, long d, long e, long f)
{
    if (op == OK_SYS_CLOSE_RANGE)
    {
        return -ENOSYS; /* Exercise the individual closes in a real child. */
    }
    CHECK(op == OK_SYS_JOB_FORK && job == 72 && !b && !c && !d && !e && !f);
    return fork();
}

int ok_login_home_enter(const char* name, uint32_t uid, uint32_t gid)
{
    CHECK(uid == 1000 && gid == uid && !strcmp(name, "ann"));
    return 0;
}

int ok_socketpair(int domain, int type, int protocol, int pair[2])
{
    (void)domain, (void)type, (void)protocol;
    return socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair);
}

pid_t pr_add(enum pr_session which, const struct pr_launch* launch, int* exec_fd)
{
    int pair[2];
    CHECK(which == PR_DESKTOP);
    CHECK((launch->shot_fd >= 3) == !strcmp(launch->program, SHOT_PROGRAM));
    if (start_error)
    {
        errno = start_error;
        return -1;
    }
    if (!exec_fd)
    {
        CHECK(!strcmp(launch->program, BRIDGE_PROGRAM) && !launch->channel);
        CHECK(launch->listen_fd == listener.fd && launch->listen_fd >= 3);
        struct pr_launch actual = *launch;
        actual.program = "./desktop";
        ++starts;
        return pr_spawn(&actual, 72, 0);
    }
    CHECK(!launch->listen_fd);
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    memset(&child, 0, sizeof(child));
    child.pid = ++pids;
    child.far = pair[1];
    snprintf(child.program, sizeof(child.program), "%s", launch->program);
    snprintf(child.channel, sizeof(child.channel), "%s", launch->channel ? launch->channel : "-");
    for (; launch->arguments && launch->arguments[child.arguments]; ++child.arguments)
    {
        snprintf(child.argument, sizeof(child.argument), "%s", launch->arguments[child.arguments]);
    }
    *exec_fd = pair[0];
    ++starts;
    return child.pid;
}

static int model_kill(pid_t pid, int number)
{
    CHECK(pid > 0 && number == SIGKILL);
    ++killed;
    last_killed = pid;
    return 0;
}

static int model_stat(const char* path, struct stat* info)
{
    if (!strcmp(path, BRIDGE_PROGRAM))
    {
        info->st_mode = S_IFREG | 0755;
        return installed ? 0 : refuse(ENOENT);
    }
    CHECK(!strcmp(path, INPUT_METHOD_PROGRAM));
    return have_engine ? 0 : refuse(ENOENT);
}

static int model_lstat(const char* path, struct stat* info)
{
    int result = lstat(path, info);
    if (!result && S_ISREG(info->st_mode))
    {
        info->st_uid = 0;
        info->st_mode = S_IFSOCK | (info->st_mode & 0777);
    }
    return result;
}

int ok_bind(int fd, const struct ok_sockaddr_un* address, ok_socklen_t size)
{
    (void)fd;
    CHECK(address->family == OK_AF_UNIX && size == 3 + strlen(address->path));
    int node = open(address->path, O_WRONLY | O_CREAT | O_EXCL, 0777);
    return node < 0 ? -1 : close(node);
}

int ok_listen(int fd, int backlog)
{
    CHECK(backlog > 0 && (fcntl(fd, F_GETFL) & O_NONBLOCK));
    return 0;
}

/* The compositor's list of owners. */
static int pending_fd = -1, shot_peer = -1, owner_fd = -1, owner_uid = OK_SYSTEM_DISPLAY_UID;

struct fault_queue fault_log = {.fd = -1};
static int log_peer = -1;
static int log_busy;

ssize_t st_receive(int fd, void* data, size_t size)
{
    return read(fd, data, size);
}

int st_connect_to(const char* path)
{
    int pair[2];
    CHECK(!strcmp(path, LG_PATH));
    if (log_busy)
    {
        return refuse(EAGAIN);
    }
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    CHECK(log_peer < 0);
    log_peer = pair[1];
    return pair[0];
}

int st_socket(void)
{
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair));
    if (binding)
    {
        /* One byte stands for a connection waiting to be accepted. */
        pending = pair[1];
        return pair[0];
    }
    pending_fd = pair[1];
    return pair[0];
}

int ok_connect(int fd, const struct ok_sockaddr_un* address, ok_socklen_t size)
{
    (void)fd;
    int* peer = !strcmp(address->path, USERS_PATH) ? &owner_fd : &shot_peer;
    if (*peer >= 0)
    {
        close(*peer);
    }
    *peer = pending_fd;
    CHECK(
        (!strcmp(address->path, USERS_PATH) && size == 2 + sizeof(USERS_PATH))
        || (!strcmp(address->path, SHOT_SOCKET) && size == 2 + sizeof(SHOT_SOCKET))
    );
    return 0;
}

int st_peer(int fd, struct ok_ucred* peer)
{
    (void)fd;
    memset(peer, 0, sizeof(*peer));
    peer->uid = (uint32_t)owner_uid;
    return 0;
}

ssize_t st_send(int fd, const void* bytes, size_t size)
{
    return write(fd, bytes, size);
}

/* ---- Helpers ---- */

static const struct pr_launch launch = {.program = "/bin/wldesktop", .name = "ann", .uid = 1000, .gid = 1000};

static void step(const struct pr_launch* like)
{
    CHECK(!dt_step(now, like));
}

static char heard(int fd)
{
    char byte;
    return read(fd, &byte, 1) == 1 ? byte : 0;
}

static void say(int fd, char byte)
{
    CHECK(write(fd, &byte, 1) == 1);
}

static struct cp_message request(enum cp_request kind, uint32_t id, uint32_t uid, int complete)
{
    struct cp_message m;
    CHECK(dt_request(kind, id, uid, now, &m) == complete);
    return m;
}

static void command(int fd, unsigned action, const char* exec)
{
    struct native_command c = {.action = action, .id = "editor"};
    snprintf(c.exec, sizeof(c.exec), "%s", exec);
    /* In two parts: a stream has no message borders. */
    CHECK(write(fd, &c, 7) == 7);
    step(&launch);
    CHECK(!dt_command());
    CHECK(write(fd, (char*)&c + 7, sizeof(c) - 7) == (ssize_t)sizeof(c) - 7);
    step(&launch);
}

/* From sessiond's first start of the shell to the shown session. Returns the shell's channel. */
static int shell_up(uint32_t id, pid_t* pid)
{
    int pair[2];
    struct cp_message m = request(CP_START, id, 1000, 1);
    dt_listen();
    CHECK(!dt_wayland() && listener.fd < 0);
    CHECK(m.kind == CP_OK && (uint32_t)atoi(m.display) == dt_desktop());
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    *pid = ++pids;
    dt_shell_started(*pid, pair[0], now); /* its 'R' was read by the session machine */
    CHECK(role[0].pid == (uint32_t)*pid && role[0].desktop == dt_desktop() && heard(pair[1]) == 'G');
    step(&launch);
    CHECK(!starts);                                                    /* nothing else before the shell serves */
    CHECK(request(CP_STATUS, id, 0, 1).active == id && !dt_serving()); /* so the session's start has an end */
    say(pair[1], 'S');
    step(&launch);
    CHECK(
        dt_serving() && starts == 1 && !strcmp(child.program, INPUT_METHOD_PROGRAM)
        && !strcmp(child.channel, "OK_IME_START_FD")
    );
    CHECK(!dt_event(now, 600, &m)); /* no picture yet */
    CHECK(!request(CP_STATUS, 0, 0, 1).ready);
    struct ok_window_desktop_info* d = find(dt_desktop());
    session.ready = 1;
    CHECK(!request(CP_STATUS, 0, 0, 1).ready);
    session.ready = 0;
    d->flags |= OK_WINDOW_DESKTOP_READY;
    d->shell_pid = (uint32_t)*pid;
    event(OK_WINDOW_EVENT_DESKTOPS_CHANGED, 0);
    step(&launch);
    CHECK(dt_timeout(-1, now) == 0); /* the change is not slept over */
    CHECK(dt_event(now, 600, &m) == 1 && m.kind == CP_READY && m.id == id && shown_desktop == dt_desktop());
    CHECK(!dt_event(now, 600, &m));
    step(&launch);
    return pair[1];
}

static void test_open(void)
{
    /* An earlier sessiond left a greeter's desktop, which is kept, and a locked session's. */
    kernel.entries[0] = (struct ok_window_desktop_info){.desktop = 3, .uid = 1000};
    kernel.entries[1] =
        (struct ok_window_desktop_info){.desktop = 4, .uid = OK_SYSTEM_GREETER_UID, .flags = OK_WINDOW_DESKTOP_GREETER};
    kernel.count = 2;
    busy_ends = 2;
    CHECK(!dt_open());
    CHECK(kernel.count == 1 && kernel.entries[0].desktop == 4 && greeter_desktop == 4 && !busy_ends);
    struct cp_message m = request(CP_GREETER, 0, OK_SYSTEM_GREETER_UID, 1);
    CHECK(m.kind == CP_OK && !strcmp(m.display, "4") && shown_desktop == 4);
    CHECK(request(CP_LOCK, 9, 0, 1).kind == CP_ERROR);
}

static void logged(void)
{
    unsigned char frame[LG_FRAME];
    size_t size;
    const char expected[] = "desktop fault app=editor signal=11";
    CHECK(log_peer < 0 && fault_log.count == 1);
    fault_step(now, 0);
    struct pollfd fd;
    CHECK(fault_poll(&fd) && fd.events == POLLIN);
    ssize_t n = read(log_peer, frame, sizeof(frame));
    CHECK(n > 0 && lg_request(frame, (size_t)n, &size) == 1);
    CHECK(size == sizeof(expected) - 1 && !memcmp(frame + LG_HEADER, expected, size));
    CHECK(write(log_peer, "OKL1 OK 0000000000000001\n", 25) == 25);
    close(log_peer);
    log_peer = -1;
    CHECK(poll(&fd, 1, 0) == 1);
    fault_step(now, fd.revents);
    CHECK(!fault_log.count && !fault_poll(&fd));
}

static void notified(int fd)
{
    struct native_fault event;
    CHECK(read(fd, &event, sizeof(event)) == sizeof(event));
    CHECK(event.tag == '!' && !strcmp(event.id, "editor") && !heard(fd));
}

static void test_session(void)
{
    pid_t pid;
    int channel = shell_up(1, &pid);
    CHECK(request(CP_START, 2, 1000, 1).kind == CP_ERROR);
    uint32_t update[3];
    CHECK(read(owner_fd, update, sizeof(update)) == sizeof(update));
    CHECK(update[0] == 1 && update[1] == dt_desktop() && update[2] == 1000);
    CHECK(audio_checks == 1);
    close(owner_fd);
    owner_fd = -1;
    step(&launch);
    now += USERS_RETRY_MS;
    step(&launch);
    CHECK(read(owner_fd, update, sizeof(update)) == sizeof(update) && audio_checks == 2);
    step(&launch);
    CHECK(audio_checks == 2);
    close(owner_fd);
    owner_fd = -1;
    step(0);
    now += USERS_RETRY_MS;
    step(0);
    CHECK(audio_checks == 2);

    struct ok_window_desktop_info* shown = find(dt_desktop());
    CHECK(screenshot_channel() < 0);
    shown->flags |= OK_WINDOW_DESKTOP_SHOWN;
    shown->flags |= OK_WINDOW_DESKTOP_GREETER;
    CHECK(screenshot_channel() < 0);
    shown->flags &= ~OK_WINDOW_DESKTOP_GREETER;
    shown->flags |= OK_WINDOW_DESKTOP_LOCK_PENDING;
    CHECK(screenshot_channel() < 0);
    shown->flags &= ~OK_WINDOW_DESKTOP_LOCK_PENDING;
    shown->uid++;
    CHECK(screenshot_channel() < 0);
    shown->uid--;
    shown->shell_pid++;
    CHECK(screenshot_channel() < 0);
    shown->shell_pid--;
    session.locked = 1;
    CHECK(screenshot_channel() < 0);
    session.locked = 0;
    session.uid = shown->uid = OK_SYSTEM_GREETER_UID;
    CHECK(screenshot_channel() < 0);
    session.uid = shown->uid = 1000;

    /* The input method gets its role only once its image is there. */
    int engine_fd = child.far;
    pid_t engine_pid = child.pid;
    CHECK(role[1].pid == 0 && !heard(engine_fd));
    say(engine_fd, 'R');
    step(&launch);
    CHECK(role[1].pid == (uint32_t)engine_pid && heard(engine_fd) == 'G');
    say(engine_fd, 'S');
    step(&launch);
    CHECK(engine.phase == SERVING && engine.fd < 0);
    close(engine_fd);

    /* It ends: the role is cleared, and it is started after a delay that grows. */
    CHECK(dt_exited(engine_pid, 0, now) && !role[1].pid && !dt_exited(engine_pid, 0, now));
    unsigned before = starts;
    step(&launch);
    CHECK(starts == before && dt_timeout(-1, now) == BACKOFF_MS);
    now += BACKOFF_MS;
    step(&launch);
    CHECK(starts == before + 1);
    close(child.far); /* it died before its image */
    step(&launch);
    CHECK(last_killed == child.pid && killed == 1);
    CHECK(dt_exited(child.pid, 0, now) && dt_timeout(-1, now) == 2 * BACKOFF_MS);
    now += 2 * BACKOFF_MS;
    step(&launch);
    CHECK(starts == before + 2);
    now += START_MS; /* and this one never answers */
    step(&launch);
    CHECK(killed == 2 && last_killed == child.pid);
    CHECK(dt_exited(child.pid, 0, now) && dt_timeout(-1, now) == BACKOFF_MS); /* it had run long enough */
    close(child.far);
    now += BACKOFF_MS;
    refuse_role = 1;
    step(&launch);
    say(child.far, 'R');
    step(&launch);
    CHECK(killed == 3 && !heard(child.far)); /* no role, no permission */
    refuse_role = 0;
    CHECK(dt_exited(child.pid, 0, now));
    close(child.far);
    have_engine = 0;
    now += BACKOFF_CAP_MS;
    before = starts;
    step(&launch);
    step(&launch);
    CHECK(starts == before && no_engine);

    /* One deadline for ten idle minutes, with no intermediate polls. */
    struct idle_clock idle = {0};
    CHECK(idle_wait(&idle, dt_timeout(-1, session.active)));
    CHECK(idle.elapsed == IDLE_MS && idle.wakes == 1);
    CHECK(dt_timeout(-1, now) == (int)(session.active + 600000 - now));
    CHECK(dt_timeout(300, now) == 300);

    /* Programs of the shell. */
    command(channel, NATIVE_RUN, "/bin/wledit --new notes.txt");
    CHECK(
        starts == before + 1 && !strcmp(child.program, "/bin/wledit") && child.arguments == 3
        && !strcmp(child.argument, "notes.txt") && !strcmp(child.channel, "-")
    );
    CHECK(!heard(channel)); /* not before the exec */
    close(child.far);
    step(&launch);
    CHECK(heard(channel) == '+');
    /* The launch record decides the sender, even for a forged name. */
    struct native_command who = {.action = NATIVE_IDENTIFY, .shot = (uint32_t)child.pid, .id = "forged"};
    struct native_fault identity;
    for (int i = 0; i < 2; ++i)
    {
        CHECK(write(channel, &who, sizeof(who)) == sizeof(who));
        step(&launch);
        CHECK(read(channel, &identity, sizeof(identity)) == sizeof(identity));
        CHECK(identity.tag == '?' && !strcmp(identity.id, i ? "" : "editor"));
        who.shot = 0;
    }
    CHECK(!dt_exited(child.pid, SIGSEGV | 128, now));
    log_busy = 1;
    fault_step(now, 0);
    step(&launch);
    notified(channel);
    CHECK(log_peer < 0 && fault_log.count == 1);
    log_busy = 0;
    now += FAULT_RETRY_MS;
    fault_step(now, 0);
    CHECK(log_peer >= 0);
    close(log_peer);
    log_peer = -1;
    fault_step(now, POLLHUP);
    now += FAULT_RETRY_MS;
    logged();
    const int quiet[] = {0, 1 << 8, 139 << 8, SIGINT, SIGHUP, SIGTERM, SIGKILL, SIGPIPE};
    for (unsigned i = 0; i < sizeof(quiet) / sizeof(quiet[0]); ++i)
    {
        command(channel, NATIVE_RUN, "/bin/wledit");
        close(child.far);
        CHECK(!dt_exited(child.pid, quiet[i], now));
        step(&launch);
        CHECK(heard(channel) == '+' && !heard(channel) && log_peer < 0);
    }
    command(channel, NATIVE_RUN, "/bin/missing");
    say(child.far, 'E');
    step(&launch);
    CHECK(heard(channel) == '-');
    close(child.far);
    CHECK(!dt_exited(child.pid, SIGSEGV, now) && log_peer < 0);
    command(channel, NATIVE_RUN, "/bin/wledit");
    close(child.far);
    CHECK(!dt_exited(child.pid, SIGSEGV, now));
    logged();
    step(&launch);
    CHECK(heard(channel) == '+');
    notified(channel);
    /* One that never gets to its program does not hold up the shell for good. */
    command(channel, NATIVE_RUN, "/bin/wledit");
    CHECK(!heard(channel) && dt_timeout(-1, now) == START_MS);
    now += START_MS;
    killed = 0;
    step(&launch);
    CHECK(heard(channel) == '-' && killed == 1 && last_killed == child.pid);
    CHECK(!dt_exited(child.pid, SIGKILL, now) && log_peer < 0);
    close(child.far);
    /* A notice does not come between a request and its answer. */
    command(channel, NATIVE_RUN, "/bin/wledit");
    close(child.far);
    step(&launch);
    CHECK(heard(channel) == '+');
    command(channel, NATIVE_LOGOUT, "");
    CHECK(!dt_exited(child.pid, SIGSEGV | 128, now));
    logged();
    step(&launch);
    CHECK(!heard(channel) && dt_command() == NATIVE_LOGOUT);
    dt_reply(0);
    CHECK(heard(channel) == '-');
    step(&launch);
    notified(channel);
    static const char* const bad[] =
        {"", "wledit", "/bin/a  b", "/bin/a ", "/a 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16"};
    before = starts;
    struct native_command invalid = {.action = NATIVE_RUN, .exec = "/bin/wledit", .id = "notes.txt"};
    CHECK(write(channel, &invalid, sizeof(invalid)) == sizeof(invalid));
    step(&launch);
    CHECK(heard(channel) == '-' && starts == before);
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        command(channel, NATIVE_RUN, bad[i]);
        CHECK(heard(channel) == '-' && starts == before);
    }
    command(channel, NATIVE_DOCUMENT, "file.txt");
    CHECK(heard(channel) == '-' && starts == before);
    invalid = (struct native_command){.action = NATIVE_DOCUMENT, .id = "terminal", .exec = "/home/a b.txt"};
    CHECK(write(channel, &invalid, sizeof(invalid)) == sizeof(invalid));
    step(&launch);
    CHECK(heard(channel) == '-' && starts == before);
    command(channel, NATIVE_DOCUMENT, "/home/a b.txt");
    CHECK(
        starts == before + 1 && child.arguments == 2 && !strcmp(child.program, "/bin/wledit")
        && !strcmp(child.argument, "/home/a b.txt")
    );
    close(child.far);
    step(&launch);
    CHECK(heard(channel) == '+');
    CHECK(!dt_exited(child.pid, 0, now));
    before = starts;
    command(channel, NATIVE_RUN, SHOT_PROGRAM " 1");
    CHECK(heard(channel) == '-' && starts == before);
    command(channel, NATIVE_RUN, SHOT_PROGRAM);
    CHECK(starts == before + 1 && !strcmp(child.program, SHOT_PROGRAM) && child.arguments == 1);
    struct shot_grant grant;
    CHECK(read(shot_peer, &grant, sizeof(grant)) == sizeof(grant));
    CHECK(grant.desktop == dt_desktop() && grant.uid == 1000 && read(shot_peer, &grant, sizeof(grant)) == 0);
    close(shot_peer);
    shot_peer = -1;
    close(child.far);
    step(&launch);
    CHECK(heard(channel) == '+');
    command(channel, 77, "");
    CHECK(heard(channel) == '-');

    pid_t behind[2];
    for (unsigned i = 0; i < 2; ++i)
    {
        command(channel, NATIVE_RUN, "/bin/wledit private.txt");
        behind[i] = child.pid;
        close(child.far);
        step(&launch);
        CHECK(heard(channel) == '+');
    }
    /* Lock: complete only when the kernel says so; the shell keeps its question until the machine answers. */
    command(channel, NATIVE_LOCK, "");
    CHECK(dt_command() == NATIVE_LOCK);
    refuse_lock = 1;
    CHECK(request(CP_LOCK, 1, 0, 1).kind == CP_ERROR);
    dt_reply(0);
    CHECK(heard(channel) == '-' && !dt_command());
    refuse_lock = 0;
    command(channel, NATIVE_LOCK, "");
    request(CP_LOCK, 1, 0, 0);
    CHECK(screenshot_channel() < 0 && users.fd < 0);
    event(OK_WINDOW_EVENT_LOCKED, dt_desktop() + 1); /* another desktop's */
    step(0);
    request(CP_LOCK, 1, 0, 0);
    event(OK_WINDOW_EVENT_LOCKED, dt_desktop());
    step(0);
    CHECK(request(CP_LOCK, 1, 0, 1).kind == CP_OK);
    dt_reply(1);
    CHECK(heard(channel) == '+');
    struct cp_message m = request(CP_STATUS, 0, 0, 1);
    CHECK(m.kind == CP_STATUS_REPLY && m.active == 1 && m.locked && m.ready && m.sessions == 1);

    for (unsigned i = 0; i < 2; ++i)
    {
        CHECK(!dt_exited(behind[i], SIGSEGV, now));
        logged();
        step(0);
        CHECK(!heard(channel));
    }
    /* The shell dies behind the lock: started again only after the unlock, its windows stay. */
    killed = 0;
    close(channel);
    step(0);
    CHECK(shell.phase == GONE && !killed); /* TERM may be on its way */
    CHECK(dt_exited(pid, 0, now) && !role[0].pid && !dt_shell());
    now += BACKOFF_CAP_MS;
    before = starts;
    step(0);
    CHECK(starts == before && !dt_event(now, 1, &m)); /* no idle lock of a locked session */
    CHECK(request(CP_UNLOCK, 1, 0, 1).kind == CP_OK && shown_desktop == dt_desktop() && !locked_desktop);
    step(&launch);
    CHECK(read(owner_fd, update, sizeof(update)) == sizeof(update) && update[1] == dt_desktop());
    CHECK(
        starts == before + 1 && !strcmp(child.program, "/bin/wldesktop") && !strcmp(child.channel, "OK_SHELL_START_FD")
        && kernel.count == 2
    );
    pid = child.pid;
    channel = child.far;
    say(channel, 'R');
    step(&launch);
    CHECK(role[0].pid == (uint32_t)pid && heard(channel) == 'G');
    say(channel, 'S');
    step(&launch);
    CHECK(shell.phase == SERVING && dt_shell() == pid);
    notified(channel);
    find(dt_desktop())->shell_pid = (uint32_t)pid;

    /* Idle: from the last input. */
    const unsigned count = kernel.count;
    kernel.count = 0;
    CHECK(!dt_event(now, 5, &m) && dt_timeout(-1, now) == RETRY_MS);
    kernel.count = count;
    now += RETRY_MS;
    find(dt_desktop())->activity_ns = now * 1000000u;
    CHECK(!dt_event(now, 5, &m) && dt_timeout(-1, now) == 5000);
    now += 3000;
    find(dt_desktop())->activity_ns = now * 1000000u;
    now += 2000;
    CHECK(!dt_event(now, 5, &m) && dt_timeout(-1, now) == 3000);
    now += 3000;
    CHECK(dt_event(now, 5, &m) == 1 && m.kind == CP_IDLE && m.seconds == 5);
    CHECK(!dt_event(now, 5, &m)); /* not in every pass */

    /* A shell that no longer answers the window service. */
    find(dt_desktop())->flags |= OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE;
    event(OK_WINDOW_EVENT_DESKTOPS_CHANGED, 0);
    step(&launch);
    killed = 0;
    dt_event(now, 600, &m);
    CHECK(killed == 1 && last_killed == pid);
    CHECK(dt_exited(pid, 0, now));
    close(channel);
    find(dt_desktop())->flags &= ~OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE;

    /* The end waits for the kernel, and the login screen is back. */
    busy_ends = 1;
    request(CP_END, 1, 0, 0);
    CHECK(request(CP_END, 1, 0, 1).kind == CP_OK && !dt_desktop() && shown_desktop == 4 && kernel.count == 1);
    step(0);
    CHECK(read(owner_fd, update, sizeof(update)) == 0); /* the owner's registration went with it */
    CHECK(request(CP_END, 1, 0, 1).kind == CP_ERROR);
}

static void test_greeter(void)
{
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    dt_greeter_started(++pids, pair[0], now);
    CHECK(!heard(pair[1]));
    say(pair[1], 'R');
    step(0);
    CHECK(role[0].pid == (uint32_t)pids && role[0].desktop == 4 && heard(pair[1]) == 'G');
    struct pollfd polls[DT_POLLS];
    CHECK(dt_poll(polls) == 2 && polls[0].fd == events[0] && polls[1].fd == pair[0]);
    CHECK(dt_timeout(-1, now) == START_MS);
    say(pair[1], 'X');
    killed = 0;
    step(0);
    CHECK(killed == 1 && last_killed == pids);
    CHECK(dt_exited(pids, 0, now));
    close(pair[1]);
}

static void test_foreign_owner_service(void)
{
    /* Whoever else listens there learns nothing. */
    pid_t pid;
    owner_uid = 1000;
    have_engine = 1;
    no_engine = 0;
    starts = 0;
    int channel = shell_up(7, &pid);
    uint32_t update[3];
    CHECK(read(owner_fd, update, sizeof(update)) == 0 && dt_timeout(-1, now) <= USERS_RETRY_MS);
    close(channel);

    /* The manager's role is gone: sessiond cannot go on. */
    close(events[1]);
    CHECK(dt_step(now, &launch) < 0);
}

static int watching(int fd)
{
    struct pollfd polls[DT_POLLS];
    unsigned count = dt_poll(polls);
    for (unsigned i = 0; i < count; ++i)
    {
        if (polls[i].fd == fd && polls[i].events == POLLIN)
        {
            return 1;
        }
    }
    return 0;
}

static void collect(pid_t pid)
{
    int status;
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && status == 0);
}

static void test_bridge(void)
{
    installed = binding = 1;
    request(CP_START, 2, 0, 1);
    dt_listen();
    CHECK(!dt_wayland());
    request(CP_END, 2, 0, 1);

    struct cp_message m = request(CP_START, 3, 1000, 1);
    char path[32];
    snprintf(path, sizeof(path), "./wayland-%u", dt_desktop());
    CHECK(!symlink("desktop", path));
    dt_listen();
    close(pending);
    CHECK(!dt_wayland() && !unlink(path));
    struct pr_launch user = launch;
    user.home = ".";
    user.session = 3;
    user.display = m.display;
    user.program = "./desktop";
    char* absent[] = {"absent", "check", 0};
    user.arguments = absent;
    collect(pr_spawn(&user, 72, 0));
    dt_listen();
    binding = 0;
    CHECK(dt_wayland() && !strcmp(dt_wayland(), path + 2));
    int fd = listener.fd;
    struct stat node;
    CHECK(fd >= 3 && !lstat(path, &node) && (node.st_mode & 0777) == 0666);
    user.wayland = dt_wayland();
    char number[16];
    snprintf(number, sizeof(number), "%d", fd);
    char* args[] = {"terminal", number, 0};
    user.arguments = args;
    collect(pr_spawn(&user, 72, 0));
    user.arguments = 0;
    user.program = launch.program;
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    pid_t leader = ++pids;
    dt_shell_started(leader, pair[0], now);
    CHECK(heard(pair[1]) == 'G');
    say(pair[1], 'S');
    unsigned before = starts;
    step(&user);
    struct cp_message event;
    CHECK(!dt_event(now, 600, &event));
    CHECK(watching(fd) && starts == before);
    say(pending, 'C');
    step(0);
    CHECK(!watching(fd) && starts == before);
    start_error = EAGAIN;
    step(&user);
    CHECK(!watching(fd) && dt_timeout(-1, now) == BACKOFF_CAP_MS);
    now += BACKOFF_CAP_MS;
    start_error = 0;
    for (int i = 0; i < 2; ++i)
    {
        step(&user);
        ++before;
        CHECK(starts == before && !watching(fd) && bridge.pid > 0);
        collect(bridge.pid);
        CHECK(heard(pending) == 'W');
        if (!i)
        {
            say(pending, 'C'); /* A second connect before the reap. */
        }
        step(&user);
        CHECK(starts == before);
        CHECK(dt_exited(bridge.pid, 0, now) && dt_shell() == leader && role[0].pid == (uint32_t)leader);
        step(&user);
        CHECK(!watching(fd) && dt_timeout(-1, now) == (BACKOFF_MS << i));
        now += BACKOFF_MS << i;
    }
    step(&user);
    CHECK(watching(fd) && starts == before && fcntl(fd, F_GETFD) == FD_CLOEXEC);
    /* The package was removed: the listener closes instead of keeping the client waiting. */
    say(pending, 'C');
    for (int i = 0; i < BRIDGE_FAILURES; ++i)
    {
        CHECK(dt_wayland());
        now += BACKOFF_CAP_MS;
        step(&user);
        CHECK(bridge.pid > 0);
        collect(bridge.pid);
        (void)heard(pending);
        say(pending, 'C');
        CHECK(dt_exited(bridge.pid, 127, now));
    }
    CHECK(!dt_wayland() && fcntl(fd, F_GETFD) < 0);
    CHECK(dt_exited(leader, 0, now));
    close(pair[1]);
    request(CP_END, 3, 0, 1);
    close(pending);
    CHECK(!dt_wayland() && lstat(path, &node) < 0 && errno == ENOENT && fcntl(fd, F_GETFD) < 0);
    installed = 0;
}

int main(int argc, char** argv)
{
    if (argc > 1)
    {
        if (!strcmp(argv[0], "absent"))
        {
            CHECK(getenv("OK_DESKTOP") && !getenv("WAYLAND_DISPLAY"));
            _Exit(0);
        }
        CHECK(getenv("WAYLAND_DISPLAY") && !strncmp(getenv("WAYLAND_DISPLAY"), "wayland-", 8));
        CHECK(!strcmp(getenv("WAYLAND_DISPLAY") + 8, getenv("OK_DESKTOP")));
        CHECK(!strcmp(getenv("OK_SESSION_ID"), "3") && !strcmp(getenv("XDG_RUNTIME_DIR"), "."));
        if (argc == 2)
        {
            CHECK(fcntl(atoi(argv[1]), F_GETFD) < 0 && errno == EBADF);
            _Exit(0);
        }
        CHECK(argc == 3 && !strcmp(argv[0], BRIDGE_PROGRAM) && !strcmp(argv[1], "--listen-fd"));
        int peer = atoi(argv[2]);
        CHECK(heard(peer) == 'C');
        say(peer, 'W');
        _Exit(0);
    }
    signal(SIGPIPE, SIG_IGN);
    CHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0, events));
    test_open();
    test_session();
    test_greeter();
    test_bridge();
    test_foreign_owner_service();
    printf("SESSIOND_DESKTOP_PASS checks=%u guest=0\n", checks);
    return 0;
}
