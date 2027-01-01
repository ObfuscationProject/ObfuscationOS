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
static int client_closed;
static const char* seat_reply;

/* The broker's answer arrives in two pieces, cut inside a line. */
static unsigned status_part, status_requests, switch_requests, confirmed = 7;

ssize_t __wrap_st_receive(int fd, void* bytes, size_t size)
{
    char status[256];
    const char* reply = seat_reply;
    size_t length = 0;
    if (fd == 101)
    {
        if (client_closed)
        {
            return 0;
        }
        errno = EAGAIN; /* the client waits in silence */
        return -1;
    }
    assert(fd == 103 || fd == 105);
    if (fd == 105)
    {
        reply = status;
        snprintf(
            status,
            sizeof(status),
            "OKSEAT1 STATUS active=%u enables=2 switches=1 revocations=0 forced=0\n"
            "CLIENT id=7 pid=%d uid=0 state=active grant=1 generation=2 error=0\nEND\n",
            confirmed,
            (int)getpid()
        );
        length = status_part++ ? strlen(status) - 80 : 80;
        reply += status_part == 1 ? 0 : 80;
    }
    if (!reply || status_part > 2)
    {
        errno = EAGAIN;
        return -1;
    }
    length = length ? length : strlen(reply);
    assert(length <= size);
    memcpy(bytes, reply, length);
    return (ssize_t)length;
}

int __wrap_st_connect(void)
{
    return 105;
}

static struct client* ask_list(unsigned slot)
{
    clients[slot] = (struct client){.fd = 102, .state = WAIT_LIST};
    return &clients[slot];
}

static void check_owner(uint32_t id)
{
    char expected[32];
    snprintf(expected, sizeof(expected), " active=%u\n", id);
    replies[0] = 0;
    const struct client* c = ask_list(1);
    list_step();
    assert(c->state == WAIT_LIST_SENT && listing.fd == 105);
    list_step();
    assert(c->fd < 0 && listing.fd < 0 && strstr(replies, expected));
    replies[0] = 0;
}

/* Who asks while a status is on its way gets the next one. */
static void share_status(void)
{
    status_requests = 0;
    const struct client *first = ask_list(1), *second = ask_list(2);
    list_step();
    const struct client* late = ask_list(3);
    list_step();
    assert(first->fd < 0 && second->fd < 0 && late->state == WAIT_LIST_SENT && status_requests == 2);
    list_step();
    assert(late->fd < 0 && listing.fd < 0);
    /* A silent broker costs only those who asked. */
    const struct client* unlucky = ask_list(1);
    list_step();
    status_part = 3;
    list_step();
    assert(unlucky->fd == 102 && wait_timeout() <= SEAT_MS);
    now += SEAT_MS;
    replies[0] = 0;
    list_step();
    assert(unlucky->fd < 0 && listing.fd < 0 && strstr(replies, " active=0\n"));
    replies[0] = 0;
}

static void activate_session(const struct ss_session* own)
{
    struct ss_message m = {.kind = SS_ACTIVATE, .id = own->id};
    const struct ok_ucred root = {.pid = getpid()};
    for (int found = 1; found >= 0; --found)
    {
        switch_requests = 0;
        seat_reply = NULL;
        clients[1] = (struct client){.fd = 102};
        m.id = found ? own->id : 1;
        request(&clients[1], &m, &root);
        assert(clients[1].state == WAIT_SEAT && activating() && activation.fd < 0);
        clients[2] = (struct client){.fd = 102};
        request(&clients[2], &m, &root);
        assert(clients[2].fd < 0 && strstr(replies, "code=busy"));
        replies[0] = 0;
        activation_step();
        assert(switch_requests == (unsigned)found && activating() == found);
        if (found)
        {
            assert(activation.fd == 105 && activation.client == 7);
            activation.fd = 103;
            seat_reply = "OKSEAT1 OK\n";
            activation_step();
        }
        assert(clients[1].fd < 0 && !activating() && strstr(replies, found ? "OKSESS1 OK" : "code=no-seat-client"));
        replies[0] = 0;
    }
}

static void limit_watchers(void)
{
    const struct ok_ucred root = {.pid = 1}, greeting = {.pid = 2, .uid = OK_SYSTEM_GREETER_UID};
    struct ss_message m = {.kind = SS_WATCH};
    for (unsigned i = 0; i <= WATCHERS; ++i)
    {
        clients[i] = (struct client){.fd = 102};
        request(&clients[i], &m, &root);
        assert(i < WATCHERS ? clients[i].state == WATCHING : clients[i].fd < 0);
    }
    clients[WATCHERS] = (struct client){.fd = 102, .uid = greeting.uid};
    request(&clients[WATCHERS], &m, &greeting);
    assert(clients[WATCHERS].state == WATCHING);
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        clients[i] = (struct client){.fd = -1};
    }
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
    share_status();
    activate_session(old);
    limit_watchers();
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
    if (fd == 105)
    {
        status_part = 0;
        status_requests += size == 15 && !memcmp(bytes, "OKSEAT1 STATUS\n", size);
        switch_requests += size == 20 && !memcmp(bytes, "OKSEAT1 SWITCH id=7\n", size);
        return (ssize_t)size;
    }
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

void pr_cancel_start(enum pr_session session, uint64_t time)
{
    (void)session, (void)time;
    abort();
}

static void ask_password(enum ss_kind kind, const char* password)
{
    replies[0] = 0;
    struct ss_message message = {.kind = kind, .text = "ada", .secret_size = strlen(password)};
    memcpy(message.secret, password, message.secret_size);
    if (kind == SS_AUTHENTICATE)
    {
        strcpy(message.text, "root");
    }
    struct ok_ucred peer = {.uid = OK_SYSTEM_GREETER_UID};
    clients[0].fd = 101;
    request(&clients[0], &message, &peer);
}

static void ask(enum ss_kind kind)
{
    ask_password(kind, "hi");
}

/* Both accounts of the first start, and nothing half done. */
static void published(void)
{
    struct ok_users users;
    int fd = open("users", O_RDONLY);
    assert(fd >= 0 && read(fd, &users, sizeof(users)) == (ssize_t)sizeof(users) && !close(fd));
    assert(users.count == 1 && users.entries[0].uid == 1000 && !strcmp(users.entries[0].name, "ada"));
    assert(!access("account", F_OK) && !access("prepared-ada", F_OK) && access("staged-add", F_OK));
}

/* As on a new disk. */
static void forget(void)
{
    accounts_ready = 0;
    unlink("account");
    unlink("users");
    unlink("staged-add");
    rmdir("prepared-ada");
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
    now += 1350000;
    assert(!expire_worker(&worker) && worker.deadline > now);
    verdict(&worker);
    assert(strstr(replies, "OKSESS1 OK"));
    ask(SS_USERS);
    verdict(&query);
    assert(strstr(replies, "USER uid=0 name=root\nUSER uid=1000 name=ada\nEND\n"));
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
    ask(SS_ENROLL_LOGIN);
    verdict(&worker);
    assert(strstr(replies, "code=configured"));

    /* The first ADD never reaches staging: nothing is selected. */
    forget();
    close(creat("fail-add", 0600));
    ask(SS_ENROLL_LOGIN);
    verdict(&worker);
    assert(strstr(replies, "code=failed") && access("account", F_OK) && access("users", F_OK));
    assert(!unlink("fail-add"));

    /* Alpha 2 could leave root alone. Its password completes the setup. */
    ask(SS_ENROLL);
    verdict(&worker);
    assert(strstr(replies, "OKSESS1 OK") && !access("account", F_OK) && !unlink("users") && !rmdir("prepared-ada"));
    ask_password(SS_ENROLL_LOGIN, "wrong");
    verdict(&worker);
    assert(strstr(replies, "code=denied") && access("users", F_OK));
    ask(SS_ENROLL_LOGIN);
    pid_t disconnected = worker.pid;
    client_closed = 1;
    client_readable(clients);
    client_closed = 0;
    assert(worker.fd < 0 && !replies[0]);
    collect(disconnected);
    assert(access("users", F_OK));
    ask(SS_ENROLL_LOGIN);
    assert(clients[0].state == WAIT_WORKER);
    response(&worker);
    assert(worker.committing);
    response(&worker);
    assert(login.uid == 1000 && !strcmp(login.name, "ada") && strstr(replies, "START"));
    published();
    clear_launch();
    control.count = 0;
    clients[0].fd = -1;
    close(creat("change", 0600));
    ask(SS_AUTHENTICATE);
    verdict(&worker);
    assert(strstr(replies, "code=failed") && !login.id);

    /* Deadline after permission: finish both writes, suppress the verdict. */
    forget();
    ask(SS_ENROLL);
    response(&worker);
    assert(worker.fd >= 0);
    now = worker.deadline;
    assert(expire_worker(&worker) && strstr(replies, "code=failed"));
    assert(worker.fd >= 0 && !expire_worker(&worker));
    verdict(&worker);
    assert(!strstr(replies, "OKSESS1 OK"));
    published();

    /* The deadline can pass while handling another ready descriptor. */
    forget();
    ask(SS_ENROLL_LOGIN);
    response(&worker);
    assert(worker.committing);
    now = worker.deadline - 1;
    elapsed = 1;
    response(&worker);
    assert(worker.fd < 0 && strstr(replies, "code=failed") && !login.id && !strstr(replies, "START"));
    published();

    forget();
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
    ask_list(1);
    list_step();
    assert(strstr(replies, "LIST sessions=0"));
    pid = query.pid;
    for (int i = 0; i < 1000 && access("waiting", F_OK); ++i)
    {
        usleep(1000);
    }
    assert(!access("waiting", F_OK));
    unlink("stall");
    forget();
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
    published();
    power_step();
    assert(!access("power", F_OK));
    return 0;
}
