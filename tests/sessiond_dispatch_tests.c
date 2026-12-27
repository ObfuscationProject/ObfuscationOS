/* Drive one pass of the service with synthetic poll results. */
#include "../apps/init/native_control_client.h"
#include "../apps/lib/child_events.h"
#include "../apps/seat/seat_transport.h"
#include "../apps/sessiond/scanner.h"
#include "../apps/sessiond/sessiond.h"

#include <assert.h>
#include <setjmp.h>

static jmp_buf finished;
static int scenario, polls, accepted, batch, full;
static int display[2], account[2], client[2];

static int model_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    (void)timeout;
    if (polls++)
    {
        longjmp(finished, 1);
    }
    if (batch)
    {
        assert(count == 15);
        for (unsigned i = 3; i < count; ++i)
        {
            fds[i].revents = POLLIN;
        }
        return 12;
    }
    assert(count == 5);
    assert(fds[2].fd == display[0] && fds[3].fd == account[0] && fds[4].fd == client[0]);
    if (scenario < 0)
    {
        fds[2].revents = fds[4].revents = (short)-scenario;
        fds[3].revents = POLLIN;
        return 3;
    }
    fds[1].revents = POLLERR; /* Failed poll leaves no usable events. */
    errno = scenario;
    return -1;
}

static int model_accept(void)
{
    ++accepted;
    errno = full ? EMFILE : EAGAIN;
    return -1;
}

static int model_guard(pid_t* pid);
static uint64_t ticks = 1000, elapsed;
static int timed_out, killed, cancelled, resumed, shutdown_reply;
static int attempts, refusal, refuse_send;
static uint64_t first_request;

static int exchange(const char* request, size_t size, struct nc_buffer* reply, uint64_t deadline)
{
    assert(deadline > ticks && deadline <= ticks + 52000);
    assert(strlen(request) == size);
    if (!attempts++)
    {
        first_request = ticks;
    }
    ticks += NC_DEADLINE_MS;
    if (refusal == 2 && strstr(request, "POWEROFF"))
    {
        nc_text(reply, NC_PREFIX "ERROR code=unsupported\nEND\n");
        return 1;
    }
    return refusal == 3 ? -1 : refusal ? 1 : 0;
}

#define nc_exchange_until exchange

static pid_t model_start(
    enum ss_kind kind,
    const char* name,
    const unsigned char* secret,
    size_t size,
    int* fd,
    int* permit
)
{
    (void)kind;
    (void)name;
    (void)secret;
    (void)size;
    *fd = account[0];
    *permit = -1;
    return 110;
}

#define ac_start model_start
static int recovering, refused_start, refused_add, replay, retired, busy;
static int failures[3];

static int model_record(int fd, int32_t sid, int add)
{
    if (recovering)
    {
        assert(fd == 102 && add && sid == (replay ? 104 : 106));
        return ++replay == refused_add ? -1 : 0;
    }
    return 0;
}

#define pr_guard_record model_record
static pid_t exited;

static int model_clock(uint64_t* sample)
{
    *sample = ticks;
    return 0;
}

static ssize_t model_send(int fd, const void* data, size_t size)
{
    if (fd == 109 && refuse_send)
    {
        errno = EAGAIN;
        return -1;
    }
    busy += size == 24 && !memcmp(data, "OKSESS1 ERROR code=busy\n", size);
    shutdown_reply += size == 28 && !memcmp(data, "OKSESS1 ERROR code=shutdown\n", size);
    timed_out = size == 27 && !memcmp(data, "OKSESS1 ERROR code=timeout\n", size);
    return (ssize_t)size;
}

static pid_t model_wait(pid_t pid, int* status, int flags)
{
    assert(pid == -1 && flags == WNOHANG);
    pid_t result = exited;
    exited = 0;
    *status = 0;
    return result;
}

static int model_kill(pid_t pid, int sig)
{
    if (pid == 110)
    {
        assert(sig == SIGKILL || sig == SIGCONT);
        ++*(sig == SIGKILL ? &cancelled : &resumed);
        return 0;
    }
    if (pid == 103 && sig == SIGKILL)
    {
        ++retired;
        return 0;
    }
    assert(pid == 105 && sig == SIGKILL);
    ++killed;
    return 0;
}

static ssize_t model_receive(int fd, void* bytes, size_t size)
{
    ticks += elapsed;
    if (batch)
    {
        assert(fd >= 120 && size >= 14);
        memcpy(bytes, "OKSESS1 STATE\n", 14);
        return 14;
    }
    if (fd == 111)
    {
        errno = EAGAIN; /* still connected, nothing sent */
        return -1;
    }
    return read(fd, bytes, size);
}

#undef poll
#define poll model_poll
#define st_peer(fd, peer) ((void)(fd), *(peer) = (struct ok_ucred){0}, 0)
#define st_receive model_receive
#define st_send model_send
#define st_clock model_clock
#define waitpid model_wait
#define kill model_kill
#define pr_kill_begin(k, id, time) ((void)(time), (k)->sid = (id))
#define pr_kill_step(k, time, left) (*(left) = 0, !(k)->sid)
#define ok_accept4(fd, address, length, flags) ((void)(fd), model_accept())
#define pr_guard_start model_guard
#define child_events_open() 101
#define pr_display_directory() 0
#define pr_runtime_resume() ((void)0)
#define st_listen_at(path) 100
#include "../apps/sessiond/members.c"
#define main sessiond_main
#include "../apps/sessiond/main.c"
#undef main

static int model_guard(pid_t* pid)
{
    if (recovering && refused_start)
    {
        assert(refused_start == ENFILE || refused_start == EAGAIN || refused_start == ENOMEM);
        ++failures[refused_start == ENFILE ? 0 : refused_start == EAGAIN ? 1 : 2];
        errno = refused_start;
        *pid = -1;
        return -1;
    }
    *pid = 103;
    if (recovering)
    {
        replay = 0;
        return 102;
    }
    if (batch)
    {
        control.fd = 109;
        power.operation = NC_REBOOT;
        power.next = now + 1;
        power.drain_by = now + 1;
        for (int i = 0; i < CLIENTS; ++i)
        {
            clients[i] = (struct client){.fd = 120 + i, .deadline = now + REQUEST_MS};
        }
        return 102;
    }
    sessions[PR_GREETER].sid = greeter.pid = 104;
    control.fd = display[0];
    control.count = 1;
    control.queue[0].request = CP_END;
    control.queue[0].deadline = now + COMPOSITOR_MS;
    worker.fd = account[0];
    worker.kind = SS_ENROLL;
    worker.deadline = now + 1000;
    worker.permit = -1;
    clients[0] = (struct client){.fd = client[0], .state = WATCHING};
    return 102;
}

static void run(int error)
{
    guard.pid = 0;
    guard.fd = -1;
    memset(sessions, 0, sizeof(sessions));
    scenario = error;
    polls = accepted = accounts_ready = 0;
    assert(!pipe2(display, O_NONBLOCK) && !pipe2(account, O_NONBLOCK) && !pipe2(client, O_NONBLOCK));
    struct ac_result result = {.verdict = AC_GRANTED};
    assert(write(account[1], &result, sizeof(result)) == sizeof(result));
    if (scenario > 0)
    {
        assert(write(display[1], "OKCOMP1 OK\n", 11) == 11);
        assert(write(client[1], "x", 1) == 1);
    }
    if (!setjmp(finished))
    {
        sessiond_main(1, 0, 0);
        abort();
    }
    assert(worker.fd < 0 && accounts_ready);
    assert(clients[0].fd < 0 && accepted == (scenario > 0));
    assert(!control.count && control.fd == (scenario > 0 ? display[0] : -1));
    control_close();
    close(display[1]);
    close(account[1]);
    close(client[1]);
}

/* Out of descriptors: the queued connection must not keep the loop awake. */
static void full_table(void)
{
    full = 1;
    now = ticks;
    accept_client(100);
    full = 0;
    assert(accept_after == ticks + ACCEPT_RETRY_MS);
    assert(wait_timeout() <= ACCEPT_RETRY_MS);
    accept_after = 0;
}

static void deadlines(void)
{
    assert(!pipe(client) && !pipe(display));
    now = ticks;
    elapsed = 1;
    clients[0] = (struct client){.fd = client[0], .deadline = now + 1};
    assert(write(client[1], "OKSESS1 WATCH\n", 14) == 14);
    client_readable(&clients[0]);
    assert(timed_out && clients[0].fd == -1);
    close(client[1]);

    now = ticks;
    control.fd = display[0];
    control.pid = 105;
    control.count = 1;
    control.queue[0].request = CP_END;
    control.queue[0].deadline = now + 1;
    assert(write(display[1], "OKCOMP1 OK\n", 11) == 11);
    compositor_readable();
    expire_control();
    assert(killed && control.fd < 0);
    close(display[1]);

    ticks += SEAT_MS;
    sessions[PR_GREETER].ending = 0;
    exited = greeter.pid;
    reap_children();
    assert(!greeter.pid && greeter.next == ticks + BACKOFF_MS);
}

static void guard_recovery(void)
{
    recovering = 1;
    memset(sessions, 0, sizeof(sessions));
    elapsed = 0;
    control.fd = 108;
    sessions[PR_DESKTOP].sid = 106;
    pr_signal_all(PR_DESKTOP, now);
    sessions[PR_GREETER].sid = 104;
    pr_signal_all(PR_GREETER, now);
    assert(pr_ending(PR_GREETER));
    table.sessions[0] = (struct ss_session){.id = 2, .phase = SS_ENDING, .sid = 106, .leader = 106};
    int errors[] = {ENFILE, EAGAIN, ENOMEM};
    exited = guard.pid;
    reap_children();
    assert(!guard.pid && guard.retry == ticks + BACKOFF_MS);
    ticks = guard.retry;
    for (unsigned i = 0; i < sizeof(errors) / sizeof(*errors); ++i)
    {
        now = ticks;
        refused_start = errors[i];
        reap_children();
        assert(failures[i] == 1);
        assert(
            guard.fd < 0 && !guard.pid && sessions[PR_DESKTOP].scan.sid == 106 && sessions[PR_GREETER].scan.sid == 104
        );
        struct client c = {.fd = 109};
        request(&c, &(struct ss_message){.kind = SS_CREATE}, &(struct ok_ucred){0});
        assert(c.fd < 0 && busy == (int)i + 1);
        assert(wait_timeout() == PROBE_MS);
        ticks += BACKOFF_MS;
    }
    refused_start = 0;
    for (int fail = 1; fail <= 2; ++fail)
    {
        now = ticks;
        refused_add = fail;
        reap_children();
        assert(retired == fail && replay == fail && guard.pid == 103 && guard.fd == 102);
        /* A partially restored guard must not see EOF. */
        ticks += BACKOFF_MS;
        exited = 103;
        reap_children();
        assert(!guard.pid && guard.fd < 0);
        ticks += BACKOFF_MS;
    }
    now = ticks;
    refused_add = 0;
    reap_children();
    assert(guard.pid == 103 && guard.fd == 102 && replay == 2);
    for (int failed = 0; failed < 2; ++failed)
    {
        ss_init(&table);
        sessions[PR_DESKTOP].ending = failed;
        sessions[PR_DESKTOP].scan.sid = failed ? 106 : 0;
        login.pid = failed ? 0 : 106;
        exited = guard.pid;
        reap_children();
        now = ticks = pr_service_retry();
        reap_children();
        assert(!pr_service_retry() && replay == 2);
    }
    login.pid = 0;
    recovering = 0;
}

static void lost_display(void)
{
    struct ss_session* s = &table.sessions[0];
    for (int scenario = 0; scenario < 5; ++scenario)
    {
        *s = (struct ss_session){.id = 7, .phase = SS_RUNNING, .sid = 107, .leader = 107};
        memset(&graphical, 0, sizeof(graphical));
        memset(sessions, 0, sizeof(sessions));
        sessions[PR_DESKTOP].sid = s->sid;
        elapsed = killed = 0;
        now = ticks;
        uint64_t finish = now + COMPOSITOR_MS;
        control.fd = scenario ? 109 : -1;
        control.pid = 105;
        if (scenario == 3)
        {
            lock_session(s);
        }
        else
        {
            end_session(s, "test");
        }
        control_close();
        for (int retry = 1; retry <= 3; ++retry)
        {
            now = ticks + COMPOSITOR_MS * retry / 4;
            if (scenario > 1)
            {
                control.fd = 109;
                resume();
                assert(control.count == 1);
                if (scenario == 4 && retry == 3)
                {
                    compositor_line(&(struct cp_message){.kind = CP_ERROR, .code = "refused"});
                    break;
                }
                control_close();
            }
        }
        now = ticks = finish - 1;
        control.retry = finish + 100;
        assert(!compositor_expired());
        if (scenario < 4)
        {
            assert(wait_timeout() == 1);
        }
        ++ticks;
        expire_control();
        assert(killed == 1);
        assert(!control.ending && sessions[PR_DESKTOP].scan.sid == 107);
        assert(!compositor_expired());
        control_close();
        control.pid = 0;
    }
    memset(&graphical, 0, sizeof(graphical));
    ss_init(&table);
}

static void power_during_check(void)
{
    for (int kind = 0; kind < 3; ++kind)
    {
        for (int stage = 0; stage < 3; ++stage)
        {
            assert(!pipe2(account, O_NONBLOCK));
            clients[0] = (struct client){.fd = 111};
            struct client requester = {.fd = 112};
            struct ss_message m = {.kind = kind == 0 ? SS_AUTHENTICATE : kind == 1 ? SS_UNLOCK : SS_ENROLL};
            start_worker(&clients[0], &m, "ada");
            assert(clients[0].state == WAIT_WORKER);
            struct ac_result r = {.verdict = stage == 2 ? AC_DENIED : AC_GRANTED};
            if (stage)
            {
                assert(write(account[1], &r, sizeof(r)) == sizeof(r));
            }
            if (stage == 2)
            {
                exited = 110;
                reap_children();
            }
            shutdown_reply = cancelled = 0;
            request_power(&requester, NC_POWEROFF);
            assert(worker.fd < 0 && shutdown_reply == 1 && clients[0].fd < 0);
            assert(cancelled == (stage != 2) && !login.id);
            close(account[1]);
            if (stage != 2)
            {
                exited = 110;
                reap_children();
            }
            power.operation = NC_INVALID;
        }
    }
}

/* The sweep never reports empty. Run the timers even after all input stops. */
enum display_fault
{
    DIED,
    SILENT,
    REFUSED,
    LATE_OK,
    SEND_FAILED
};

static void power_trial(enum ss_phase phase, enum display_fault fault, int starting)
{
    ss_init(&table);
    memset(&power, 0, sizeof(power));
    memset(&graphical, 0, sizeof(graphical));
    memset(&greeter, 0, sizeof(greeter));
    memset(sessions, 0, sizeof(sessions));
    memset(&control, 0, sizeof(control));
    control.fd = 109;
    control.pid = 105;
    worker.fd = -1;
    attempts = shutdown_reply = 0;
    uint64_t start = now = ticks;
    struct ss_session* s = &table.sessions[0];
    if (starting)
    {
        /* Authentication succeeded but START has no answer yet. */
        sessions[PR_GREETER].sid = greeter.pid = 104;
        clients[0] = (struct client){.fd = 111, .state = WAIT_WORKER};
        worker.client = clients;
        worker.kind = SS_AUTHENTICATE;
        worker_done(&worker, &(struct ac_result){.verdict = AC_GRANTED});
        assert(login.id && clients[0].state == WAIT_START);
    }
    else
    {
        *s = (struct ss_session){.id = 7, .phase = SS_RUNNING, .sid = 107, .leader = 107};
        sessions[PR_DESKTOP].sid = s->sid;
        graphical.leader_alive = 1;
        if (phase == SS_LOCKING)
        {
            lock_session(s);
        }
        if (phase == SS_LOCKED || phase == SS_UNLOCKING)
        {
            s->phase = SS_LOCKED;
            sessions[PR_GREETER].sid = greeter.pid = 104;
            if (phase == SS_UNLOCKING)
            {
                clients[0] = (struct client){.fd = 111, .state = WAIT_WORKER};
                worker.client = clients;
                worker.kind = SS_UNLOCK;
                worker.id = s->id;
                worker_done(&worker, &(struct ac_result){.verdict = AC_GRANTED});
            }
        }
        if (phase == SS_ENDING)
        {
            end_session(s, "logout");
        }
        assert(s->phase == phase);
    }

    refuse_send = fault == SEND_FAILED;
    struct client c = {.fd = 112};
    request_power(&c, NC_POWEROFF);
    refuse_send = 0;
    if (fault == DIED)
    {
        compositor_dead();
        exited = s->id ? 107 : 104;
        reap_children();
    }
    else if (fault == REFUSED || fault == LATE_OK)
    {
        while (control.count)
        {
            compositor_line(&(
                struct cp_message
            ){.kind = fault == REFUSED ? CP_ERROR : CP_OK, .display = "session", .code = "refused"});
        }
    }
    control_close();
    control.retry = UINT64_MAX;
    for (int step = 0; step < 600 && power.operation && power.next != UINT64_MAX; ++step)
    {
        if (compositor_expired())
        {
            expire_control();
            control.retry = UINT64_MAX;
        }
        graphical_step();
        greeter_step();
        power_step();
        assert(!login.id && (starting ? !s->id && shutdown_reply == 1 : s->phase == SS_ENDING));
        if (!step)
        {
            /* Repeating it is fine, asking for something else is not. */
            int refused = busy;
            c.fd = 112;
            request_power(&c, NC_POWEROFF);
            assert(busy == refused);
            c.fd = 112;
            request_power(&c, NC_REBOOT);
            assert(busy == refused + 1 && c.fd < 0);
        }
        if (power.operation && power.next != UINT64_MAX)
        {
            int delay = wait_timeout();
            assert(delay >= 0 && delay <= 40000);
            now = ticks += delay;
        }
    }
    assert(first_request == start + 40000 && ticks <= start + 52000);
    assert(attempts == (refusal ? POWER_TRIES + (refusal == 2) : 1));
    assert(refusal ? power.operation == NC_INVALID : power.next == UINT64_MAX);
    assert(s->id ? !control.ending && sessions[PR_DESKTOP].scan.sid == 107 : sessions[PR_GREETER].scan.sid == 104);
}

static void power_budget(void)
{
    for (refusal = 0; refusal < 4; ++refusal)
    {
        for (int fault = DIED; fault <= SEND_FAILED; ++fault)
        {
            power_trial(SS_RUNNING, fault, 1);
            for (int phase = SS_RUNNING; phase <= SS_ENDING; ++phase)
            {
                power_trial(phase, fault, 0);
            }
        }
    }
    /* Recovery and enrollment both need the service to survive publication. */
    ss_init(&table);
    memset(&greeter, 0, sizeof(greeter));
    memset(sessions, 0, sizeof(sessions));
    memset(&graphical, 0, sizeof(graphical));
    attempts = refusal = 0;

    const enum ss_kind kinds[] = {SS_ENROLL, SS_ENROLL_LOGIN, SS_AUTHENTICATE, SS_UNLOCK};

    for (unsigned i = 0; i < sizeof(kinds) / sizeof(*kinds); ++i)
    {
        assert(!pipe2(account, O_NONBLOCK));
        worker = (struct account_worker){.kind = kinds[i], .fd = account[0], .permit = -1, .committing = 1, .pid = 110};
        struct client c = {.fd = 112};
        resumed = cancelled = 0;
        request_power(&c, NC_REBOOT);
        assert(resumed == 1 && !cancelled);
        assert(wait_timeout() == POWER_DRAIN_MS && worker.detached);
        ticks += POWER_DRAIN_MS;
        power_step();
        assert(!attempts && power.operation == NC_INVALID && worker.fd == account[0]);
        struct ac_result r = {.verdict = AC_GRANTED};
        assert(write(account[1], &r, sizeof(r)) == sizeof(r));
        worker_readable(&worker);
        assert(worker.fd < 0 && !login.id && !control.count);
        close(account[1]);
    }
    struct client c = {.fd = 112};
    request_power(&c, NC_REBOOT);
    ticks += 51000;
    power_step();
    assert(!attempts && power.operation == NC_INVALID);
}

/* The drain deadline passes during the first of twelve ready STATE calls. */
static void dispatch_budget(void)
{
    polls = attempts = refusal = accounts_ready = 0;
    guard.pid = 0;
    guard.fd = -1;
    batch = 1;
    elapsed = 250;
    uint64_t start = ticks;
    if (!setjmp(finished))
    {
        sessiond_main(1, 0, 0);
        abort();
    }
    assert(attempts == 1 && first_request == start + elapsed);
    assert(query.fd < 0);
}

int main(void)
{
    run(ENOMEM);
    run(EAGAIN);
    run(-POLLERR);
    run(-POLLNVAL);
    run(-(POLLIN | POLLERR));
    deadlines();
    full_table();
    lost_display();
    power_during_check();
    guard_recovery();
    power_budget();
    dispatch_budget();
    return 0;
}
