/* Script the peers at the poll boundary of the service loop. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdlib.h>
#define poll script_poll
#define kill script_kill
#define waitpid script_waitpid
#define lstat script_lstat
#define read script_read
#define close script_close
#define geteuid script_root
#define getegid script_root
#define main sessiond_main
#include "../apps/sessiond/main.c"
#undef main

enum
{
    DISPLAY = 100,
    CLIENT,
    LISTENER,
    RESULT,
    STARTUP,
    GUARD,
    COMPOSITOR = 450,
    DESKTOP,
    GREETER
};

static int launches, exchanges, cancelled, removed, ends, killed, reap;
static int incoming, ack, hung, offline, gone, replies;
static const char* input;
static uint64_t clock_ms;
static const char* scenario;

uid_t script_root(void)
{
    return 0;
}

int script_close(int fd)
{
    (void)fd;
    return 0;
}

int script_lstat(const char* path, struct stat* st)
{
    st->st_uid = OK_SYSTEM_DISPLAY_UID;
    st->st_mode = !strcmp(path, CP_DIRECTORY) ? S_IFDIR : S_IFSOCK;
    return 0;
}

int st_clock(uint64_t* value)
{
    *value = clock_ms;
    return 0;
}

int st_socket(void)
{
    return DISPLAY;
}

int st_listen_at(const char* path)
{
    (void)path;
    return LISTENER;
}

int st_peer(int fd, struct ok_ucred* peer)
{
    *peer = (struct ok_ucred){
        .pid = fd == DISPLAY ? COMPOSITOR : GREETER,
        .uid = fd == DISPLAY ? OK_SYSTEM_DISPLAY_UID
               : launches    ? 0
                             : OK_SYSTEM_GREETER_UID
    };
    return 0;
}

int ok_connect(int fd, const struct ok_sockaddr_un* address, ok_socklen_t length)
{
    (void)address;
    (void)length;
    assert(fd == DISPLAY);
    return offline ? -1 : 0;
}

int ok_accept4(int fd, struct ok_sockaddr_un* address, ok_socklen_t* length, int flags)
{
    (void)address;
    (void)length;
    (void)flags;
    assert(fd == LISTENER);
    return CLIENT;
}

int st_connect(void)
{
    return -1;
}

int st_send_message(int fd, const struct sp_message* m, uint64_t deadline)
{
    (void)fd;
    (void)m;
    (void)deadline;
    abort();
}

int st_read_line(int fd, char* buffer, size_t* used, char* line, uint64_t deadline)
{
    (void)fd;
    (void)buffer;
    (void)used;
    (void)line;
    (void)deadline;
    abort();
}

ssize_t st_receive(int fd, void* data, size_t size)
{
    if (fd == CLIENT && gone)
    {
        return 0;
    }
    if (fd != incoming || !input)
    {
        errno = EAGAIN;
        return -1;
    }
    size_t n = strlen(input);
    assert(n <= size);
    memcpy(data, input, n);
    input = NULL;
    return (ssize_t)n;
}

pid_t ac_start(enum ss_kind kind, const char* name, const unsigned char* secret, size_t size, int* fd, int* permit)
{
    (void)name;
    (void)secret;
    (void)size;
    assert(kind == SS_ENROLL_LOGIN);
    *fd = RESULT;
    *permit = -1;
    return 460;
}

ssize_t script_read(int fd, void* data, size_t size)
{
    if (fd == RESULT)
    {
        struct ac_result r = {.verdict = AC_GRANTED, .name = "alice"};
        assert(size >= sizeof(r));
        memcpy(data, &r, sizeof(r));
        return sizeof(r);
    }
    assert(fd == STARTUP);
    if (ack)
    {
        gone = !strcmp(scenario, "enroll-at-ack");
        *(char*)data = 'R';
        return 1;
    }
    errno = EAGAIN;
    return -1;
}

int pr_display_directory(void)
{
    return 0;
}

int pr_guard_start(pid_t* pid)
{
    *pid = 461;
    return GUARD;
}

int pr_guard_record(int fd, int32_t sid, int add)
{
    (void)fd;
    (void)sid;
    (void)add;
    return 0;
}

int script_kill(pid_t pid, int sig)
{
    if (pid == COMPOSITOR && sig == SIGKILL)
    {
        ++hung;
        offline = 1;
        return 0;
    }
    if (sig == SIGKILL)
    {
        assert(pid == DESKTOP);
        ++killed;
    }
    return 0;
}

pid_t script_waitpid(pid_t pid, int* status, int flags)
{
    (void)flags;
    if (pid == -1 && reap)
    {
        int child = reap;
        reap = 0;
        *status = 0;
        return child;
    }
    return 0;
}

int pr_kill_step(struct pr_kill* state, uint64_t start, unsigned* left)
{
    (void)start;
    state->sid = 0;
    *left = 0;
    return 1;
}

void ok_password_clear(void* memory, size_t size)
{
    memset(memory, 0, size);
}

ssize_t st_send(int fd, const void* data, size_t size)
{
    if (fd == CLIENT && memmem(data, size, "CREATED", 7))
    {
        ++replies;
        if (!strcmp(scenario, "enroll-short"))
        {
            return (ssize_t)size - 1;
        }
        if (!strcmp(scenario, "enroll-zero"))
        {
            return 0;
        }
        if (!strcmp(scenario, "enroll-error"))
        {
            errno = EPIPE;
            return -1;
        }
    }
    if (fd == DISPLAY && memmem(data, size, "END id=1", 8))
    {
        ++ends;
    }
    if (fd == 101 && memmem(data, size, "code=shutdown", 13))
    {
        ++cancelled;
    }
    return (ssize_t)size;
}

int nc_exchange(const char* request, size_t size, struct nc_buffer* reply)
{
    (void)request;
    (void)size;
    (void)reply;
    ++exchanges;
    return 0;
}

pid_t pr_spawn(const struct pr_launch* launch, int fd, int* exec_fd)
{
    if (!exec_fd)
    {
        return GREETER;
    }
    *exec_fd = STARTUP;
    (void)launch;
    (void)fd;
    ++launches;
    return DESKTOP;
}

int pr_runtime_remove(uint32_t uid)
{
    assert(!uid);
    ++removed;
    return 0;
}

int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step)
{
    (void)uid;
    (void)gid;
    (void)step;
    return 0;
}

void pr_kill_begin(struct pr_kill* state, int32_t sid, uint64_t start)
{
    (void)start;
    state->sid = sid;
}

static void deliver(int fd, const char* message)
{
    incoming = fd;
    input = message;
}

static void orphan(unsigned turn)
{
    switch (turn)
    {
        case 0:
            deliver(DISPLAY, "OKCOMP1 STATUS active=1 locked=0 greeter=0 sessions=1 ready=1\n");
            break;
        case 1:
            assert(ends == 1);
            deliver(DISPLAY, "");
            break;
        case 2:
            clock_ms += RECONNECT_MS;
            break;
        default:
            assert(ends == 2 && !launches && !removed);
            exit(0);
    }
}

static void cancellation(unsigned turn)
{
    int early = !strcmp(scenario, "reap-first");
    switch (turn)
    {
        case 0:
            assert(launches == 1);
            deliver(DISPLAY, "");
            break;
        case 1:
            assert(control.fd < 0);
            deliver(CLIENT, "");
            break;
        case 2:
            assert(killed == 1);
            if (early)
            {
                reap = DESKTOP;
            }
            clock_ms += RECONNECT_MS;
            break;
        case 3:
            assert(removed == early && ends == 1);
            /* Lose the reply too. The child can disappear independently. */
            if (!early)
            {
                reap = DESKTOP;
            }
            deliver(DISPLAY, "");
            break;
        case 4:
            assert(removed == 1);
            clock_ms += RECONNECT_MS;
            break;
        case 5:
            assert(ends == 2 && !login.id);
            deliver(DISPLAY, "OKCOMP1 ERROR code=failed\n");
            break;
        case 6:
            clock_ms += RECONNECT_MS;
            break;
        case 7:
            assert(ends == 3);
            deliver(
                DISPLAY,
                "OKCOMP1 ERROR code=unknown\nOKCOMP1 STATUS active=0 locked=0 greeter=1 sessions=0 ready=0\n"
            );
            break;
        case 8:
            deliver(DISPLAY, "");
            break;
        case 9:
            clock_ms += RECONNECT_MS;
            break;
        default:
            assert(ends == 3 && !ss_count(&table) && removed == 1);
            exit(0);
    }
}

static void deadline(unsigned turn)
{
    int launch = !strcmp(scenario, "timeout-launch");
    int showing = !strcmp(scenario, "timeout-session");
    int lock = !strcmp(scenario, "timeout-lock");
    int late = !strcmp(scenario, "timeout-late-map");
    switch (turn)
    {
        case 0:
            assert(launches == 1);
            if (showing || lock)
            {
                deliver(DISPLAY, "OKCOMP1 EVENT ready id=1\n");
            }
            else
            {
                deliver(DISPLAY, "");
            }
            break;
        case 1:
            if (showing || lock)
            {
                assert(login.phase == LAUNCH_SHOWING);
                deliver(DISPLAY, "");
                break;
            }
            assert(control.fd < 0);
            offline = 1;
            clock_ms += READY_MS;
            break;
        case 2:
            if (launch)
            {
                assert(killed == 1);
                reap = DESKTOP;
            }
            else if (lock)
            {
                deliver(LISTENER, NULL);
            }
            else if (!showing)
            {
                assert(login.phase == LAUNCH_CHECKING);
                if (late)
                {
                    offline = 0;
                    clock_ms += RECONNECT_MS;
                    break;
                }
                deliver(LISTENER, NULL);
                clock_ms += COMPOSITOR_MS;
            }
            break;
        case 3:
            if (late)
            {
                clock_ms = login.deadline;
                deliver(DISPLAY, "OKCOMP1 STATUS active=1 locked=0 greeter=1 sessions=1 ready=1\n");
                break;
            }
            if (lock)
            {
                deliver(CLIENT, "OKSESS1 LOCK id=1\n");
            }
            else if (launch)
            {
                assert(!login.id && removed == 1);
            }
            else if (!showing)
            {
                assert(ss_find_graphical(&table)->phase == SS_ENDING);
                deliver(CLIENT, "OKSESS1 SHUTDOWN\n");
                reap = GREETER;
            }
            offline = 0;
            clock_ms += RECONNECT_MS;
            break;
        case 4:
            assert(control.fd >= 0 && !hung);
            if (late)
            {
                assert(ends == 1 && ss_find_graphical(&table)->phase == SS_ENDING);
                clock_ms += RECONNECT_MS;
            }
            if (lock)
            {
                assert(ss_find_graphical(&table)->phase == SS_LOCKING);
            }
            deliver(DISPLAY, "");
            break;
        case 5:
            clock_ms += COMPOSITOR_MS - RECONNECT_MS - 10;
            break;
        case 6:
            assert(!hung && control.fd >= 0);
            deliver(DISPLAY, "");
            clock_ms += 10;
            break;
        case 7:
            assert(hung == 1 && !exchanges);
            if (!launch)
            {
                reap = DESKTOP;
            }
            break;
        default:
            assert(!ss_count(&table) && removed == 1 && !login.id);
            assert(exchanges == !strcmp(scenario, "timeout-map"));
            exit(0);
    }
}

static void enrollment(unsigned turn)
{
    assert(!ss_count(&table) && accounts_ready && ends == 1);
    assert(launches == !!strcmp(scenario, "enroll-before-fork"));
    assert(killed == launches && replies == !gone);
    if (!turn)
    {
        reap = launches ? DESKTOP : 0;
        deliver(DISPLAY, "OKCOMP1 OK\n");
        return;
    }
    assert(removed == 1 && !login.id && !control.ending);
    exit(0);
}

int script_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    static unsigned turn;
    assert(timeout == TICK_MS && turn < 40);
    ++clock_ms;
    incoming = -1;
    int enrolling = !strncmp(scenario, "enroll-", 7);
    int timing = !strncmp(scenario, "timeout-", 8);
    if (turn && !strcmp(scenario, "orphan"))
    {
        orphan(turn - 1);
    }
    else
    {
        switch (turn)
        {
            case 0:
                break;
            case 1:
                deliver(
                    DISPLAY,
                    "OKCOMP1 STATUS active=0 locked=0 greeter=0 sessions=0 ready=0\nOKCOMP1 OK "
                    "display=/run/wayland/greeter\n"
                );
                break;
            case 2:
                assert(greeter.pid == GREETER);
                deliver(LISTENER, NULL);
                break;
            case 3:
                deliver(CLIENT, "OKSESS1 ENROLL_LOGIN user=alice secret=6869\n");
                break;
            case 4:
                deliver(RESULT, NULL);
                break;
            case 5:
                gone = !strcmp(scenario, "enroll-before-fork");
                ack = enrolling || (timing && strcmp(scenario, "timeout-launch"));
                assert(login.phase == LAUNCH_REQUESTED);
                deliver(DISPLAY, "OKCOMP1 OK display=/run/wayland/session-1\n");
                break;
            default:
                if (enrolling)
                {
                    enrollment(turn - 6);
                }
                else if (timing)
                {
                    deadline(turn - 6);
                }
                else
                {
                    cancellation(turn - 6);
                }
                break;
        }
    }
    ++turn;
    int events = 0;
    for (nfds_t i = 0; i < count; ++i)
    {
        fds[i].revents = fds[i].fd == incoming ? POLLIN : 0;
        events += !!fds[i].revents;
    }
    assert(events == (incoming >= 0));
    return events;
}

void seat_client_tests(void);

int main(int argc, char** argv)
{
    if (argc == 2)
    {
        scenario = argv[1];
        return sessiond_main(1, argv, NULL);
    }
    seat_client_tests();
    ss_init(&table);
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        clients[i].fd = -1;
    }
    control.fd = 100;
    control.pid = COMPOSITOR;
    clients[0] = (struct client){.fd = 101, .state = WAIT_START};
    clients[1].fd = 102;
    login.phase = LAUNCH_REQUESTED;
    login.id = ss_reserve(&table);
    strcpy(login.name, "alice");
    assert(!control_send(CP_START, login.id, 0));
    request_power(&clients[1], NC_POWEROFF);
    power_step();
    assert(!exchanges);
    compositor_line(&(struct cp_message){.kind = CP_OK, .display = "wayland-1"});
    assert(!launches && !login.id && !ss_find_graphical(&table));
    assert(cancelled == 1 && clients[0].fd == -1);
    assert(control.count == 1 && control.queue[0].request == CP_END && control.queue[0].id == 1);
    compositor_line(&(struct cp_message){.kind = CP_OK});
    power_step();
    power_step();
    assert(exchanges == 1);
    return 0;
}
