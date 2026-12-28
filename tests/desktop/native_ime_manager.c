/* Exercise the production supervisor and admission code across exec. */
#define main native_session_main
#include "../../apps/sessiond/native.c"
#undef main
#include "textinput_protocol.h"

#include <assert.h>
#include <stdarg.h>

static uint32_t designated, flags, shell_pid;
static int ambiguous, malformed;
static volatile int ends;
static uint64_t generation;
static int denied, retired, interrupt, revoked;

int __wrap_setgroups(size_t count, const gid_t* groups)
{
    assert(!count && !groups);
    return 0;
}

int __real_open(const char*, int, ...);

int __wrap_open(const char* path, int flags, ...)
{
    if (!strcmp(path, "/dev/windows"))
    {
        return __real_open("/dev/null", flags);
    }
    return __real_open(path, flags, 0600);
}

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    assert(fd >= 0);
    if (interrupt)
    {
        interrupt = 0;
        errno = EINTR;
        return -1;
    }
    va_list args;
    va_start(args, op);
    int result = 0;
    if (op == OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD || op == OK_WINDOW_IOC_DESIGNATE_SHELL)
    {
        struct ok_window_designate* r = va_arg(args, struct ok_window_designate*);
        assert(r->desktop == 42 && r->size == sizeof(*r));
        assert(r->flags == (r->pid ? OK_WINDOW_DESIGNATE_NEXT_OPEN : 0));
        if (op == OK_WINDOW_IOC_DESIGNATE_SHELL)
        {
            shell_pid = r->pid;
            va_end(args);
            return 0;
        }
        if (!r->pid)
        {
            ++revoked;
        }
        if (r->pid && denied)
        {
            result = -1;
        }
        else
        {
            designated = r->pid;
        }
    }
    else if (op == OK_WINDOW_IOC_END_DESKTOP || op == OK_WINDOW_IOC_LOCK)
    {
        assert(va_arg(args, unsigned long) == 42);
        if (op == OK_WINDOW_IOC_LOCK || !ends++)
        {
            errno = op == OK_WINDOW_IOC_LOCK ? ENXIO : EBUSY;
            result = -1;
        }
    }
    else if (op == OK_WINDOW_IOC_CONNECT)
    {
        struct ok_window_connect* r = va_arg(args, struct ok_window_connect*);
        assert(r->role == OK_WINDOW_ROLE_INPUT_METHOD && r->desktop == 42 && r->version == 3);
    }
    else if (op == OK_WINDOW_IOC_GET_DESKTOPS)
    {
        struct ok_window_desktops* list = va_arg(args, struct ok_window_desktops*);
        assert(list->size == 368);
        list->count = 2;
        list->entries[0].size = 40;
        list->entries[0].desktop = 41;
        list->entries[0].uid = ambiguous ? getuid() : getuid() + 1;
        if (malformed)
        {
            list->entries[0].size = 32;
        }
        list->entries[1] = (struct ok_window_desktop_info){
            .size = 40,
            .desktop = 42,
            .shell_pid = shell_pid,
            .uid = getuid(),
            .flags = flags,
            .shell = generation
        };
    }
    else
    {
        assert(op == OK_WINDOW_IOC_RETIRE_SHELL);
        struct ok_window_retire_shell* r = va_arg(args, struct ok_window_retire_shell*);
        assert(r->desktop == 42 && r->size == 16);
        if (r->shell != generation)
        {
            errno = ENXIO;
            result = -1;
        }
        else
        {
            ++retired;
        }
    }
    va_end(args);
    return result;
}

static int child(int engine)
{
    assert(!strcmp(getenv("OK_DESKTOP"), "42") && !strcmp(getenv("HOME"), getenv("XDG_RUNTIME_DIR")));
    assert(!getenv("INHERIT_ME"));
    const char* user = getenv("USER");
    if (!engine)
    {
        assert(!getenv("OK_IME_START_FD"));
        int fd = ti_start_grant("OK_SHELL_START_FD");
        assert(fd >= 3 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
        assert(ti_start_byte(fd, 1, 'S', ti_start_time() + TI_START_MS));
        struct pollfd closed = {.fd = fd, .events = POLLIN};
        assert(poll(&closed, 1, 3000) == 1);
        return 0;
    }
    int fd = atoi(getenv("OK_IME_START_FD"));
    if (!strcmp(user, "silent"))
    {
        pause();
        return 1;
    }
    if (!strcmp(user, "dead"))
    {
        assert(write(fd, "R", 1) == 1);
        return 1;
    }
    if (ti_engine_open() < 0)
    {
        return 1;
    }
    if (!strcmp(user, "loading"))
    {
        return 1;
    }
    if (!ti_engine_ready())
    {
        return 1;
    }
    pause();
    return 0;
}

/* Lose the first worker between CREATE_DESKTOP and the shell's first picture. */
static void first_picture(struct session s)
{
    struct programs programs = {0};
    for (int pass = 0; pass < 2; ++pass)
    {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair));
        pid_t worker = fork();
        assert(worker >= 0);
        if (!worker)
        {
            close(pair[0]);
            s.owner = pair[1];
            assert(!register_desktop(&s, !pass, 0) && s.starting);
            if (pass)
            {
                assert(!register_desktop(&s, 0, OK_WINDOW_DESKTOP_SHOWN) && !s.starting);
            }
            _exit(1);
        }
        close(pair[1]);
        assert(!serve_manager(&s, &programs, worker, pair[0]));
        close(pair[0]);
        assert(s.starting == !pass);
    }
    assert(!first_show(0, 0));
    assert(!first_show(1, OK_WINDOW_DESKTOP_LOCK_PENDING));
    assert(!first_show(1, OK_WINDOW_DESKTOP_LOCKED | OK_WINDOW_DESKTOP_BLANKED));
    puts("native first show survives manager loss and respects cover");
}

static void lifetime(struct session s, const char* path)
{
    struct programs programs = {0};
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair));
    pid_t manager = fork();
    assert(manager >= 0);
    if (!manager)
    {
        close(pair[0]);
        s.owner = pair[1];
        flags = OK_WINDOW_DESKTOP_SHOWN;
        assert(!start_service(&s, path, 0));
        struct native_command run = {.action = NATIVE_RUN, .exec = "/bin/sleep 60"};
        assert(command(&s, run) == 1);
        flags |= OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE;
        struct ok_window_desktop_info info;
        assert(!observe(&s, &info) && !supervise_shell(&s, &info, 1, path));
        assert(!s.shell && !s.generation && !s.ending);
        _exit(1);
    }
    close(pair[1]);
    assert(!serve_manager(&s, &programs, manager, pair[0]));
    close(pair[0]);
    assert(collect(&programs, 0) == 1);
    pid_t editor = programs.children[0];
    assert(editor > 0 && !kill(editor, 0));
    flags = OK_WINDOW_DESKTOP_SHOWN;
    s.desktop = 0;
    assert(!select_desktop(&s) && s.desktop == 42);
    assert(!start_service(&s, path, 0));
    struct native_command logout = {.action = NATIVE_LOGOUT};
    generation += UINT64_C(0x100000000);
    assert(!command(&s, logout) && !s.ending);
    generation = s.generation;
    flags |= OK_WINDOW_DESKTOP_LOCK_PENDING;
    assert(!command(&s, logout) && !s.ending);
    flags = OK_WINDOW_DESKTOP_SHOWN;
    assert(!command(&s, (struct native_command){.action = NATIVE_LOCK}) && !s.ending);
    assert(!finish_desktop(&s) && !ends && !kill(editor, 0));
    assert(command(&s, logout) && s.ending);
    assert(!finish_desktop(&s) && ends == 1 && !kill(editor, 0));
    assert(finish_desktop(&s) == 1 && ends == 2);
    detach_shell(&s);
    terminate(&s.shell);
    end_programs(&programs);
    assert(!collect(&programs, 0) && waitpid(editor, NULL, WNOHANG) < 0 && errno == ECHILD);
    puts("native program survived shell retirement and manager loss until explicit logout");
}

int main(int argc, char** argv)
{
    assert(argc == 1);
    if (!strcmp(argv[0], "pinyin"))
    {
        _exit(child(1));
    }
    if (!strcmp(argv[0], "wldesktop"))
    {
        _exit(child(0));
    }
    const char* dir = getenv("XDG_RUNTIME_DIR");
    assert(dir && !setenv("INHERIT_ME", "bad", 1));
    struct session s = {
        .manager = open("/dev/null", O_RDONLY | O_CLOEXEC),
        .desktop = 42,
        .uid = getuid(),
        .gid = getgid(),
        .name = "normal",
        .home = dir,
        .runtime = dir
    };
    assert(s.manager >= 0 && !runtime_dir(&s));
    struct ok_window_desktop_info info;
    flags = OK_WINDOW_DESKTOP_GREETER;
    assert(observe(&s, &info));
    flags = OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE;
    interrupt = 1;
    generation = UINT64_C(0x100000007);
    s.desktop = 0;
    assert(!observe(&s, &info) && info.desktop == 42 && info.shell == generation);
    flags |= OK_WINDOW_DESKTOP_LOCKED | OK_WINDOW_DESKTOP_LOCK_PENDING | OK_WINDOW_DESKTOP_INPUT_METHOD;
    assert(!select_desktop(&s) && s.desktop == 42 && !revoked && !retired);
    assert(!observe(&s, &info) && info.flags == flags);
    flags = OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE;
    s.desktop = 0;
    ambiguous = 1;
    assert(select_desktop(&s) < 0 && errno == EEXIST && !s.desktop);
    malformed = 1;
    assert(select_desktop(&s) < 0 && errno == EPROTO);
    malformed = ambiguous = 0;
    s.desktop = 99;
    assert(select_desktop(&s) < 0 && s.desktop == 99);
    s.desktop = info.desktop;
    generation += UINT64_C(0x100000000);
    assert(!supervise_shell(&s, &info, 1, argv[0]) && !retired);
    assert(!observe(&s, &info) && !supervise_shell(&s, &info, 2, argv[0]) && retired == 1);
    info.shell = 0;
    assert(!supervise_shell(&s, &info, 2000, argv[0]) && s.shell > 0);
    assert(shell_pid == (uint32_t)s.shell && s.generation == generation);
    detach_shell(&s);
    int status;
    assert(waitpid(s.shell, &status, 0) == s.shell && WIFEXITED(status) && !WEXITSTATUS(status));
    s.shell = 0;
    int pipefd[2];
    assert(!pipe2(pipefd, O_NONBLOCK));
    ti_event e = {.size = sizeof(e), .type = OK_WINDOW_EVENT_DESKTOPS_CHANGED};
    assert(write(pipefd[1], &e, sizeof(e)) == sizeof(e) && !changes(pipefd[0]));
    assert(write(pipefd[1], &e, 48) == 48 && changes(pipefd[0]));
    close(pipefd[0]);
    close(pipefd[1]);

    flags = OK_WINDOW_DESKTOP_INPUT_METHOD;
    const char* failures[] = {"missing", "silent", "denied", "dead", "loading", "disconnected"};
    for (unsigned i = 0; i < sizeof(failures) / sizeof(*failures); ++i)
    {
        s.name = failures[i];
        denied = i == 2;
        if (i == 5)
        {
            flags = 0;
        }
        int count = revoked;
        assert(start_service(&s, i ? argv[0] : "/nonexistent", 1));
        assert(!s.engine && !designated && revoked == count + 1 && waitpid(-1, NULL, WNOHANG) < 0 && errno == ECHILD);
    }
    flags = OK_WINDOW_DESKTOP_INPUT_METHOD;
    s.name = "normal";
    interrupt = 1;
    assert(!start_service(&s, argv[0], 1) && designated == (uint32_t)s.engine);
    pid_t first = s.engine;
    assert(start_service(&s, argv[0], 1) && s.engine == first);
    assert(!stop_engine(&s) && !designated && !s.engine);
    assert(!start_service(&s, argv[0], 1) && s.engine != first);
    assert(!stop_engine(&s) && !designated && !s.engine);
    first_picture(s);
    lifetime(s, argv[0]);
    close(s.manager);
    puts("native manager exec, replacement and retirement passed");
}
