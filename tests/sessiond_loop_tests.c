/* Script the peers at the poll boundary of the service loop. */
#define _GNU_SOURCE
#include "seat_session_model.h"

#include <poll.h>

#include <assert.h>
static int script_poll(struct pollfd* fds, nfds_t count, int timeout);
#include <stdlib.h>
#define poll script_poll
#define kill script_kill
#define waitpid script_waitpid
#define lstat script_lstat
#define read script_read
#define close script_close
#define geteuid script_root
#define getegid script_root
#define OK_CHILD_EVENTS_H
#define child_events_open() 106
#define main sessiond_main
#include "../apps/sessiond/main.c"
#undef main
#include "../apps/sessiond/members.c"

enum model_event
{
    IDLE,
    TIMEOUT,
    FRAME,
    CONTROL_LOST,
    CONTROL_BACK,
    LOGIN,
    SEND_FAILURE,
    REPLY,
    ACK,
    CHILD_EXIT,
    LOCK,
    LOGOUT,
    MODEL_EVENTS
};

enum
{
    DISPLAY = 100,
    CLIENT,
    LISTENER,
    RESULT,
    STARTUP,
    JOBS = 110,
    COMPOSITOR = 450,
    DESKTOP,
    GREETER
};

static int launches, exchanges, cancelled, removed, ends, killed, reap;
static int incoming, ack, hung, offline, gone, replies, fail_start;
static const char* input;
static uint64_t clock_ms;
static const char* scenario;
static int job_leader[2]; /* 0: free, -1: empty */

uid_t script_root(void)
{
    return 0;
}

int script_close(int fd)
{
    if (fd == JOBS || fd == JOBS + 1)
    {
        assert(job_leader[fd - JOBS]);
        job_leader[fd - JOBS] = 0;
    }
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

static unsigned logs, attempts;
static int log_error, log_short;
static const char* suffix = "";

int st_connect_to(const char* path)
{
    assert(!strcmp(path, LG_PATH));
    ++attempts;
    if (log_error)
    {
        errno = log_error;
        return -1;
    }
    return 245;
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

pid_t ac_start(
    enum ss_kind kind,
    const char* name,
    const unsigned char* secret,
    size_t size,
    const char* locale,
    int* fd,
    int* permit
)
{
    (void)name;
    (void)secret;
    (void)size;
    (void)locale;
    assert(kind == SS_ENROLL_LOGIN || kind == SS_AUTHENTICATE);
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

int pr_exited(pid_t pid)
{
    (void)pid;
    return 0;
}

int pr_console_term(int32_t sid)
{
    return script_kill(-sid, SIGTERM);
}

int pr_display_directory(void)
{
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
    assert(sig != SIGKILL);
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

void ok_password_clear(void* memory, size_t size)
{
    memset(memory, 0, size);
}

ssize_t st_send(int fd, const void* data, size_t size)
{
    if (fd == 245)
    {
        if (log_short == 2)
        {
            --log_short;
            errno = EAGAIN;
            return -1;
        }
        if (log_short == 1)
        {
            --log_short;
            return 4;
        }
        if (fault_log.sent)
        {
            assert(fault_log.sent == 4 && data == fault_log.frame + 4);
            data = fault_log.frame;
            size += 4;
        }
        char expected[96] = "desktop fault app=files signal=11";
        strcat(expected, suffix);
        size_t length;
        assert(lg_request(data, size, &length) == 1 && length == strlen(expected));
        assert(!memcmp((const char*)data + LG_HEADER, expected, length));
        ++logs;
    }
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
    if (fd == DISPLAY && fail_start && memmem(data, size, "START id=", 9))
    {
        fail_start = 0;
        errno = EPIPE;
        return -1;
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

int nc_exchange_until(const char* request, size_t size, struct nc_buffer* reply, uint64_t deadline)
{
    (void)deadline;
    (void)request;
    (void)size;
    (void)reply;
    ++exchanges;
    return 0;
}

long ok_syscall6(long number, long a, long b, long c, long d, long e, long f)
{
    assert(!d && !e && !f);
    if (number == OK_SYS_JOB_CREATE)
    {
        assert(a == OK_JOB_KILL_ON_CLOSE && !b && !c);
        int job = job_leader[0] ? 1 : 0;
        assert(!job_leader[job]);
        job_leader[job] = -1;
        return JOBS + job;
    }
    const pid_t leader = job_leader[a - JOBS];
    assert(leader > 0);
    if (number == OK_SYS_JOB_QUERY)
    {
        /* Everything but the leader is gone at once. */
        assert(c == sizeof(struct ok_job_info));
        *(struct ok_job_info*)b = (struct ok_job_info){0};
        return 0;
    }
    assert(number == OK_SYS_JOB_SIGNAL && !c && (b == SIGTERM || b == SIGKILL));
    if (b == SIGKILL)
    {
        assert(leader == DESKTOP);
        ++killed;
    }
    if (scenario && !strcmp(scenario, "model") && leader == DESKTOP && (b == SIGKILL || graphical.leader_alive))
    {
        reap = DESKTOP;
    }
    return 0;
}

long ok_syscall_ret(long result)
{
    return result;
}

pid_t pr_spawn(const struct pr_launch* launch, int fd, int* exec_fd)
{
    assert(job_leader[fd - JOBS] == -1);
    if (!exec_fd)
    {
        return job_leader[fd - JOBS] = GREETER;
    }
    ++launches;
    if (!strcmp(scenario, "fork-failed"))
    {
        errno = EAGAIN;
        return -1;
    }
    *exec_fd = STARTUP;
    (void)launch;
    return job_leader[fd - JOBS] = DESKTOP;
}

void pr_runtime_resume(void)
{
}

int pr_keep_session(uint32_t id, uint32_t uid, uint32_t gid, int32_t leader, const char* tty)
{
    (void)id, (void)uid, (void)gid, (void)leader, (void)tty;
    return 0;
}

void pr_forget_session(uint32_t id)
{
    (void)id;
}

int pr_keep_power(uint32_t operation)
{
    (void)operation;
    return 0;
}

uint32_t pr_restore(struct ss_table* sessions)
{
    (void)sessions;
    return 0;
}

void pr_runtime_step(uint64_t time)
{
    (void)time;
}

uint64_t pr_runtime_due(void)
{
    return UINT64_MAX;
}

int pr_runtime_remove(uint32_t uid)
{
    assert(!uid);
    ++removed;
    return 0;
}

int pr_permit(int exec_fd)
{
    assert(exec_fd == STARTUP && ss_find_graphical(&table));
    return 0;
}

int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step)
{
    (void)uid;
    (void)gid;
    (void)step;
    return 0;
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
    assert(removed == launches && !login.id && !control.ending);
    exit(0);
}

static void disconnected(unsigned turn)
{
    static uint64_t limit;
    switch (turn)
    {
        case 0:
            assert(!fail_start && control.fd < 0 && control.pid == COMPOSITOR && !control.count && !control.ending);
            assert(control.pending == CP_STATUS && control.deadline == now + COMPOSITOR_MS);
            limit = control.deadline;
            offline = 1;
            reap = login.pid;
            clock_ms += RECONNECT_MS;
            break;
        case 1:
            assert(!login.id && control.deadline == limit && !hung);
            clock_ms = limit - 1;
            break;
        case 2:
            assert(!hung && control.deadline == limit);
            break;
        default:
            assert(hung == 1 && !control.pid && !control.deadline);
            exit(0);
    }
}

static int script_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    static unsigned turn;
    assert(turn < 40 && fds[1].fd == 106 && (fds[1].events & POLLIN));
    if (control.deadline)
    {
        assert(timeout >= 0 && timeout <= poll_until(-1, now, control.deadline));
    }
    if (starting() || login.phase == LAUNCH_RUNNING || login.phase == LAUNCH_CHECKING)
    {
        assert(timeout >= 0 && timeout <= poll_until(-1, now, login.deadline));
    }
    ++clock_ms;
    incoming = -1;
    int enrolling = !strncmp(scenario, "enroll-", 7);
    int timing = !strncmp(scenario, "timeout-", 8);
    int failed_send = !strcmp(scenario, "start-send");
    int collecting = !strcmp(scenario, "collecting");
    int hangup = failed_send && turn == 4;
    if (!strcmp(scenario, "fault-log"))
    {
        if (!turn)
        {
            assert(!timeout && !logs);
            log_error = EAGAIN;
        }
        else if (turn == 1)
        {
            assert(attempts == 1 && !logs && timeout >= 0 && timeout <= FAULT_RETRY_MS);
            clock_ms = fault_log.due;
            log_error = 0;
        }
        else if (turn == 2)
        {
            assert(logs == 1 && fault_log.count == 1);
            deliver(245, "OKL1 OK 0000000000000001\n");
        }
        else
        {
            assert(!fault_log.count && logs == 1 && fault_log.fd < 0);
            exit(0);
        }
    }
    else if (failed_send && turn >= 5)
    {
        disconnected(turn - 5);
    }
    else if (collecting && turn >= 6)
    {
        if (turn == 6)
        {
            deliver(CLIENT, "");
        }
        else if (turn == 7)
        {
            assert(killed && control.ending && login.phase == LAUNCH_FAILED);
            deliver(DISPLAY, "OKCOMP1 OK\n");
        }
        else if (turn == 8)
        {
            assert(!control.ending && login.pid == DESKTOP);
            deliver(DISPLAY, "");
        }
        else
        {
            disconnected(turn - 9);
        }
    }
    else if (turn && !strcmp(scenario, "orphan"))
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
                gone = 0;
                deliver(
                    CLIENT,
                    failed_send ? "OKSESS1 AUTHENTICATE user=alice secret=6869\n"
                                : "OKSESS1 ENROLL_LOGIN user=alice secret=6869\n"
                );
                break;
            case 4:
                fail_start = failed_send;
                gone = !strcmp(scenario, "gone-while-checked");
                deliver(RESULT, NULL);
                break;
            case 5:
                if (!strcmp(scenario, "gone-while-checked"))
                {
                    /* The right password opens nothing for nobody. */
                    assert(login.phase == LAUNCH_IDLE && !login.id && !control.count && !replies && accounts_ready);
                    assert(clients[0].fd == -1);
                    exit(0);
                }
                gone = !strcmp(scenario, "enroll-before-fork");
                ack = enrolling || (timing && strcmp(scenario, "timeout-launch"));
                assert(login.phase == LAUNCH_REQUESTED);
                deliver(DISPLAY, "OKCOMP1 OK display=/run/wayland/session-1\n");
                break;
            default:
                if (!strcmp(scenario, "fork-failed"))
                {
                    assert(launches == 1 && !replies && !login.id && !ss_count(&table));
                    assert(sessions[PR_DESKTOP].job < 0 && removed == 1 && ends == 1);
                    assert(control.ending == 1 && control.deadline == now + COMPOSITOR_MS);
                    exit(0);
                }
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
        fds[i].revents = fds[i].fd == incoming ? POLLIN : hangup && fds[i].fd == DISPLAY ? POLLHUP : 0;
        events += !!fds[i].revents;
    }
    assert(events == (incoming >= 0) + hangup);
    return events;
}

static void check_session(void)
{
    const struct ss_session* s = ss_find_graphical(&table);
    int timed = login.phase == LAUNCH_REQUESTED || starting() || login.phase == LAUNCH_RUNNING
                || login.phase == LAUNCH_CHECKING;
    if (timed)
    {
        assert(login.deadline > now && login.deadline <= now + READY_MS);
    }
    if (login.phase == LAUNCH_FAILED)
    {
        assert((login.pid && reap == login.pid) || pr_ending(PR_DESKTOP));
    }
    if (control.fd < 0)
    {
        assert(!control.count && control.retry > now);
        assert(!control.pid || timed || control.deadline);
    }
    for (unsigned i = 0; i < control.count; ++i)
    {
        assert(control.queue[i].deadline > now && control.queue[i].deadline <= now + COMPOSITOR_MS);
    }
    if (control.deadline)
    {
        assert(control.pid && control.deadline > now && control.deadline <= now + COMPOSITOR_MS);
    }
    if (control.ending)
    {
        assert(control.deadline && control.pending == CP_END);
    }
    if (s && (s->phase == SS_LOCKING || s->phase == SS_UNLOCKING))
    {
        assert(control.deadline && control.pending == (s->phase == SS_LOCKING ? CP_LOCK : CP_UNLOCK));
    }
    if (s && s->phase == SS_ENDING)
    {
        assert(control.ending || pr_ending(PR_DESKTOP) || reap == s->leader);
    }
    if (login.phase == LAUNCH_SHOWING || login.phase == LAUNCH_RUNNING || login.phase == LAUNCH_CHECKING)
    {
        assert(s && s->phase != SS_ENDING);
    }
}

static void model_requester(void)
{
    clients[0] = (struct client){.fd = CLIENT, .state = WAIT_WORKER};
}

static void session_event(enum model_event event, int frame)
{
    struct ss_session* s = ss_find_graphical(&table);
    struct ac_result granted = {.verdict = AC_GRANTED, .name = "alice"};
    ack = event == ACK;
    if (event == CONTROL_LOST)
    {
        offline = 1;
        if (control.fd >= 0)
        {
            control_close();
        }
    }
    if (event == CONTROL_BACK)
    {
        offline = 0;
    }
    if ((event == LOGIN || event == SEND_FAILURE) && control.fd >= 0 && !s && !login.id && !control.ending)
    {
        fail_start = event == SEND_FAILURE;
        model_requester();
        worker_done(&(struct account_worker){.kind = SS_AUTHENTICATE, .client = clients}, &granted);
        fail_start = 0;
    }
    if (event == REPLY && control.count)
    {
        enum cp_request request = control.queue[0].request;
        struct cp_message reply = {.kind = CP_OK};
        if (request == CP_STATUS)
        {
            reply.kind = CP_STATUS_REPLY;
            reply.active = s ? s->id : starting() ? login.id : 0;
            reply.ready = login.phase == LAUNCH_SHOWING;
        }
        if (request == CP_START)
        {
            strcpy(reply.display, "wayland-1");
        }
        compositor_line(&reply);
    }
    if (event == FRAME && frame && control.fd >= 0 && (starting() || s))
    {
        compositor_line(&(struct cp_message){.kind = CP_READY, .id = s ? s->id : login.id});
    }
    if (event == CHILD_EXIT && (login.pid || (s && graphical.leader_alive)))
    {
        reap = DESKTOP;
    }
    if (event == LOCK && s)
    {
        if (s->phase == SS_LOCKED)
        {
            model_requester();
            worker_done(&(struct account_worker){.kind = SS_UNLOCK, .id = s->id, .client = clients}, &granted);
        }
        else
        {
            lock_session(s);
        }
    }
    if (event == LOGOUT && s)
    {
        end_session(s, "logout");
    }
    reap_children();
    launch_step();
    if (control.fd < 0)
    {
        connect_compositor();
    }
    graphical_step();
    check_session();
}

static void run_model(uint32_t first, uint32_t seeds)
{
    unsigned phases = 0, session_phases = 0;
    for (uint32_t seed = first; seed < first + seeds; ++seed)
    {
        uint32_t bits = seed;
        printf("model seed=%u\n", seed);
        fflush(stdout);
        model_seat_run(seed);
        ss_init(&table);
        memset(&control, 0, sizeof(control));
        memset(&login, 0, sizeof(login));
        memset(&graphical, 0, sizeof(graphical));
        for (int i = 0; i < PR_SESSIONS; ++i)
        {
            sessions[i] = (struct owned){.job = -1};
            job_leader[i] = 0;
        }
        for (unsigned i = 0; i < CLIENTS; ++i)
        {
            clients[i].fd = -1;
        }
        offline = reap = 0;
        control.fd = -1;
        now = clock_ms = 1;
        connect_compositor();
        model_seat_start(seed);
        for (int step = 0; step < 192; ++step)
        {
            bits ^= bits << 13;
            bits ^= bits >> 17;
            bits ^= bits << 5;
            enum model_event event = bits % MODEL_EVENTS;
            /* Give pending replies a chance to beat unrelated faults. */
            if ((bits & 0x80000000u) && (control.count || starting()))
            {
                event = control.count ? REPLY : ACK;
            }
            clock_ms += event == TIMEOUT ? READY_MS : RECONNECT_MS;
            now = clock_ms;
            int before = hung;
            expire_control();
            int frame = model_seat_step(now, hung != before);
            session_event(event, frame);
            phases |= 1u << login.phase;
            struct ss_session* s = ss_find_graphical(&table);
            if (s)
            {
                session_phases |= 1u << s->phase;
            }
        }
        /* Withhold control replies and let each recovery interval expire. */
        for (int i = 0; i < 6; ++i)
        {
            clock_ms += READY_MS;
            now = clock_ms;
            expire_control();
            session_event(TIMEOUT, 0);
        }
        assert(!control.count && !control.deadline && !control.ending && (!control.pid || control.fd >= 0));
        assert(login.phase == LAUNCH_IDLE || login.phase == LAUNCH_SHOWING);
        struct ss_session* s = ss_find_graphical(&table);
        assert(!s || s->phase == SS_RUNNING || s->phase == SS_LOCKED);
        model_seat_calm();
    }
    if (seeds < 256)
    {
        return;
    }
    assert(phases == (1u << (LAUNCH_FAILED + 1)) - 1);
    assert(session_phases == (1u << (SS_ENDING + 1)) - (1u << SS_RUNNING));
}

static void test_fault_queue(void)
{
    struct pollfd fd;
    log_error = EAGAIN;
    fault_step(0, 0);
    assert(!fault_poll(&fd) && attempts == 1 && !logs);
    fault_step(1, 0);
    assert(attempts == 1);
    log_error = ECONNREFUSED;
    fault_step(FAULT_RETRY_MS, 0);
    log_error = ENOENT;
    fault_step(2 * FAULT_RETRY_MS, 0);
    assert(attempts == 3 && !logs);
    log_error = 0;
    uint64_t t = 3 * FAULT_RETRY_MS;
    log_short = 2;
    fault_step(t, 0);
    assert(!fault_poll(&fd) && !logs && fault_log.resume == t + FAULT_RETRY_MS);
    t += FAULT_RETRY_MS;
    fault_step(t, 0);
    assert(fault_poll(&fd) && fd.events == POLLOUT && !logs);
    fault_step(t, POLLOUT);
    assert(logs == 1 && fault_poll(&fd) && fd.fd == 245 && fd.events == POLLIN);
    deliver(245, "");
    fault_step(t, POLLHUP);
    fault_step(t + 1, 0);
    assert(!fault_poll(&fd) && logs == 1);
    t += FAULT_RETRY_MS;
    fault_step(t, 0);
    deliver(245, "OKL1 OK ");
    fault_step(t, POLLIN);
    assert(fault_log.count == 1);
    deliver(245, "00000000000000af\n");
    fault_step(t, POLLIN | POLLHUP);
    fault_step(t + LG_PERSISTENCE_DEADLINE, 0);
    assert(logs == 2 && !fault_log.count && !fault_poll(&fd));

    for (unsigned i = 0; i < FAULT_RECORDS; ++i)
    {
        assert(!log_fault("files", 11));
    }
    assert(log_fault("files", 11) && log_fault("files", 11));
    suffix = " dropped=2";
    fault_step(t, 0);
    t += LG_PERSISTENCE_DEADLINE;
    fault_step(t, 0);
    assert(!fault_poll(&fd) && logs == 3);
    t += FAULT_RETRY_MS;
    fault_step(t, 0);
    deliver(245, "OKL1 OK 0000000000000000\n");
    fault_step(t, POLLIN);
    assert(logs == 4 && fault_log.count == FAULT_RECORDS - 1 && fault_log.dropped == 3);
    suffix = " dropped=3";
    t += FAULT_RETRY_MS;
    while (fault_log.count)
    {
        fault_step(t, 0);
        deliver(245, "OKL1 OK 0000000000000001\n");
        fault_step(t, POLLIN);
        suffix = "";
    }
    assert(!fault_log.dropped && logs == FAULT_RECORDS + 3);
}

void seat_client_tests(void);

int main(int argc, char** argv)
{
    if (argc >= 2)
    {
        scenario = argv[1];
        if (!strcmp(scenario, "model"))
        {
            /* model [FIRST [COUNT]]; MODEL_TRACE=1 prints the seat's events. */
            uint32_t from = argc > 2 ? (uint32_t)atoi(argv[2]) : 1;
            run_model(from, argc > 3 ? (uint32_t)atoi(argv[3]) : argc > 2 ? 1 : 256);
            return 0;
        }
        if (!strcmp(scenario, "fault-log"))
        {
            assert(!log_fault("files", 11));
        }
        return sessiond_main(1, argv, NULL);
    }
    seat_client_tests();
    ss_init(&table);
    struct ss_message fault;
    const char line[] = "OKSESS1 FAULT app=files signal=11\n";
    assert(!ss_parse(line, sizeof(line) - 1, &fault));
    struct ss_session* running = ss_create_graphical(&table, 1, 1000, 1000, DESKTOP, "alice");
    assert(running);
    struct client c = {.fd = CLIENT};
    struct ok_ucred peer = {.pid = DESKTOP + 1, .uid = 1000};
    request(&c, &fault, &peer);
    peer.pid = DESKTOP;
    peer.uid = 0;
    c.fd = CLIENT;
    request(&c, &fault, &peer);
    assert(!logs);
    peer.uid = 1000;
    c.fd = CLIENT;
    request(&c, &fault, &peer);
    assert(!logs && fault_log.count == 1);
    fault.signal = SIGKILL;
    c.fd = CLIENT;
    request(&c, &fault, &peer);
    assert(!logs && fault_log.count == 1);
    test_fault_queue();
    ss_init(&table);
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        clients[i].fd = -1;
    }
    control.fd = 100;
    control.pid = COMPOSITOR;
    login.requester = clients;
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
    assert(!log_fault("files", 11));
    log_error = ECONNREFUSED;
    clock_ms += FAULT_DRAIN_MS - 1;
    fault_step(clock_ms, 0);
    power_step();
    assert(!exchanges && wait_timeout() <= 1);
    ++clock_ms;
    power_step();
    assert(exchanges == 1);
    return 0;
}
