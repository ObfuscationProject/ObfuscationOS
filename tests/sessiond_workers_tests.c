/* The actual poll handlers and forked account checks, without a listening socket. */
#include <assert.h>
#include <stdlib.h>
#define st_clock worker_clock
#define main sessiond_main
#include "../apps/sessiond/main.c"
#undef main
#undef st_clock
#include "../apps/login/store.h"

static uint64_t elapsed;

int worker_clock(uint64_t* milliseconds)
{
    *milliseconds = now + elapsed;
    elapsed = 0;
    return 0;
}

static char replies[1024];
static const char* seat_reply;

ssize_t __wrap_st_receive(int fd, void* bytes, size_t size)
{
    assert(fd == 103);
    if (!seat_reply)
    {
        errno = EAGAIN;
        return -1;
    }
    size_t length = strlen(seat_reply);
    assert(length <= size);
    memcpy(bytes, seat_reply, length);
    return (ssize_t)length;
}

static unsigned status_line, confirmed = 7;

int __wrap_st_connect(void)
{
    return 104;
}

int __wrap_st_send_message(int fd, const struct sp_message* m, uint64_t deadline)
{
    assert(fd == 104 && m->kind == SP_STATUS && deadline > now);
    status_line = 0;
    return 0;
}

int __wrap_st_read_line(int fd, char* buffer, size_t* used, char* line, uint64_t deadline)
{
    (void)buffer;
    (void)used;
    assert(fd == 104 && deadline > now);
    if (!status_line++)
    {
        snprintf(line, SP_LINE, "OKSEAT1 STATUS active=%u enables=2 switches=1 revocations=0 forced=0\n", confirmed);
    }
    else if (status_line == 2)
    {
        snprintf(line, SP_LINE, "CLIENT id=7 pid=%d uid=0 state=active grant=1 generation=2 error=0\n", (int)getpid());
    }
    else
    {
        strcpy(line, "END\n");
    }
    return (int)strlen(line);
}

static void check_owner(uint32_t id)
{
    char expected[32];
    snprintf(expected, sizeof(expected), " active=%u\n", id);
    replies[0] = 0;
    struct client listing = {.fd = 102};
    request_list(&listing);
    assert(strstr(replies, expected));
    replies[0] = 0;
}

static void switch_seat(void)
{
    struct ss_session* s = ss_create(&table, 0, 0, 451, 451, "console");
    assert(s);
    clients[0] = (struct client){.fd = 101, .state = WAIT_SEAT};
    activation.fd = 103;
    activation.id = s->id;
    activation.deadline = now + 100;
    activation_step();
    assert(clients[0].fd == 101);
    seat_reply = "OKSEAT1 ";
    activation_step();
    assert(clients[0].fd == 101);
    seat_reply = "OK\n";
    activation_step();
    assert(clients[0].fd == -1);
    struct ss_session* old = ss_create(&table, 0, 0, getsid(0), getsid(0), "tty1");
    assert(old);
    check_owner(old->id);
    for (int rejected = 1; rejected >= 0; --rejected)
    {
        activation.used = 0;
        activation.fd = 103;
        seat_reply = rejected ? "OKSEAT1 ERROR code=no-client\n" : "OKSEAT1 ERROR code=timeout\n";
        activation_step();
        confirmed = 0;
        check_owner(0);
        confirmed = 7;
        check_owner(old->id);
    }
    ss_remove(&table, s);
    check_owner(old->id);
    confirmed = 0;
    check_owner(0);
    ss_remove(&table, old);
}

ssize_t __wrap_st_send(int fd, const void* bytes, size_t size)
{
    (void)fd;
    assert(strlen(replies) + size < sizeof(replies));
    strncat(replies, bytes, size);
    return (ssize_t)size;
}

void pr_close_from(int keep, int other)
{
    for (int i = 3; i < 64; ++i)
    {
        if (i != keep && i != other)
        {
            close(i);
        }
    }
}

int pr_runtime_remove(uint32_t uid, uint64_t deadline)
{
    (void)deadline;
    (void)uid;
    abort();
}

int pr_runtime_make(uint32_t uid, uint32_t gid, const char** step)
{
    (void)uid;
    (void)gid;
    (void)step;
    abort();
}

uint64_t pr_service_retry(void)
{
    return 0;
}

int pr_watch_service(pid_t pid, uint64_t start)
{
    (void)pid;
    (void)start;
    return 0;
}

int pr_console_term(int32_t sid)
{
    (void)sid;
    abort();
}

void pr_signal_all(enum pr_session session, uint64_t start)
{
    (void)session;
    (void)start;
    abort();
}

int pr_ending(enum pr_session session)
{
    (void)session;
    return 0;
}

void pr_cancel_start(enum pr_session session)
{
    (void)session;
    abort();
}

static void ask(enum ss_kind kind)
{
    replies[0] = 0;
    struct ss_message message = {.kind = kind, .text = "ada", .secret = "hi", .secret_size = 2};
    struct ok_ucred peer = {.uid = OK_SYSTEM_GREETER_UID};
    clients[0].fd = 101;
    request(&clients[0], &message, &peer);
}

static void response(struct account_worker* job)
{
    struct pollfd p = {.fd = job->fd, .events = POLLIN};
    assert(poll(&p, 1, 3000) == 1);
    worker_readable(job);
}

static void verdict(struct account_worker* job)
{
    response(job);
    if (job->fd >= 0)
    {
        response(job);
    }
    assert(clients[0].fd == -1);
}

static void collect(pid_t pid)
{
    for (int i = 0; i < 1000; ++i)
    {
        reap_children();
        if (kill(pid, 0) < 0 && errno == ESRCH)
        {
            return;
        }
        usleep(1000);
    }
    abort();
}

int main(void)
{
    ss_init(&table);
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        clients[i].fd = -1;
    }
    switch_seat();
    ask(SS_STATE);
    assert(clients[0].state == WAIT_QUERY);
    verdict(&query);
    assert(strstr(replies, "accounts=unconfigured"));
    ask(SS_ENROLL);
    verdict(&worker);
    assert(strstr(replies, "OKSESS1 OK"));
    ask(SS_USERS);
    verdict(&query);
    assert(strstr(replies, "USER uid=0 name=ada\nUSER uid=1000 name=bob\nEND\n"));
    close(creat("lock-timeout", 0600));
    ask(SS_USERS);
    verdict(&query);
    assert(strstr(replies, "code=lock-timeout") && !strstr(replies, "END"));
    unlink("lock-timeout");
    close(creat("bad-users", 0600));
    ask(SS_USERS);
    verdict(&query);
    assert(strstr(replies, "code=user-store") && !strstr(replies, "USER "));
    unlink("bad-users");
    control.fd = 100;
    close(creat("change", 0600));
    ask(SS_AUTHENTICATE);
    verdict(&worker);
    assert(strstr(replies, "code=failed") && !login.id);

    /* Deadline after permission: finish both writes, suppress the verdict. */
    accounts_ready = 0;
    unlink("account");
    ask(SS_ENROLL);
    response(&worker);
    assert(worker.fd >= 0);
    now = worker.deadline;
    assert(expire_worker(&worker) && strstr(replies, "code=failed"));
    assert(worker.fd >= 0 && !expire_worker(&worker));
    verdict(&worker);
    assert(!strstr(replies, "OKSESS1 OK"));
    assert(!access("account", F_OK));

    /* The deadline can pass while handling another ready descriptor. */
    accounts_ready = 0;
    unlink("account");
    ask(SS_ENROLL_LOGIN);
    response(&worker);
    assert(worker.committing);
    now = worker.deadline - 1;
    elapsed = 1;
    response(&worker);
    assert(worker.fd < 0 && strstr(replies, "code=failed") && !login.id && !strstr(replies, "START"));
    assert(!access("account", F_OK));

    accounts_ready = 0;
    unlink("account");
    ask(SS_ENROLL_LOGIN);
    pid_t waiting = worker.pid;
    now = worker.deadline - 1;
    elapsed = 1;
    response(&worker);
    assert(worker.fd < 0 && strstr(replies, "code=failed"));
    collect(waiting);
    assert(access("account", F_OK));

    ask(SS_ENROLL);
    verdict(&worker);
    assert(strstr(replies, "OKSESS1 OK"));

    /* The same gate covers completion of a pending console enrollment. */
    struct ok_account_store saved;
    assert(!ok_account_store_open(&saved) && saved.account.state == OK_ACCOUNT_ACTIVE);
    saved.account.state = OK_ACCOUNT_PENDING;
    int account = open("account", O_WRONLY);
    assert(account >= 0 && write(account, &saved.account, sizeof(saved.account)) == sizeof(saved.account));
    close(account);
    unlink("change");
    ask(SS_AUTHENTICATE);
    response(&worker);
    assert(worker.fd >= 0);
    now = worker.deadline;
    assert(expire_worker(&worker) && worker.fd >= 0);
    verdict(&worker);
    assert(!login.id && strstr(replies, "code=failed"));
    assert(!ok_account_store_open(&saved) && saved.account.state == OK_ACCOUNT_ACTIVE);

    close(creat("stall", 0600));
    ask(SS_AUTHENTICATE);
    pid_t pid = worker.pid;
    now = worker.deadline - 1;
    assert(!expire_worker(&worker));
    ++now;
    assert(expire_worker(&worker) && strstr(replies, "code=failed"));
    collect(pid);

    unlink("waiting");
    ask(SS_USERS);
    assert(clients[0].state == WAIT_QUERY);
    clients[1].fd = 102;
    request_list(&clients[1]);
    assert(strstr(replies, "LIST sessions=0"));
    pid = query.pid;
    for (int i = 0; i < 1000 && access("waiting", F_OK); ++i)
    {
        usleep(1000);
    }
    assert(!access("waiting", F_OK));
    unlink("stall");
    accounts_ready = 0;
    unlink("account");
    clients[2] = clients[0];
    clients[2].fd = 104;
    ask(SS_ENROLL);
    response(&worker);
    clients[1].fd = 102;
    request_power(&clients[1], NC_REBOOT);
    assert(query.fd == -1 && strstr(replies, "code=shutdown"));
    collect(pid);
    power_step();
    assert(access("power", F_OK) && worker.fd >= 0);
    verdict(&worker);
    assert(!access("account", F_OK));
    power_step();
    assert(!access("power", F_OK));
    return 0;
}
