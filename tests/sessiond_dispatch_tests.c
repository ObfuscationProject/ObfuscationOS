/* Drive one pass of the service with synthetic poll results. */
#include "../apps/lib/child_events.h"
#include "../apps/seat/seat_transport.h"
#include "../apps/sessiond/sessiond.h"

#include <assert.h>
#include <setjmp.h>

static jmp_buf finished;
static int scenario, polls, accepted;
static int display[2], account[2], client[2];

static int model_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    (void)timeout;
    if (polls++)
    {
        longjmp(finished, 1);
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
    errno = EAGAIN;
    return -1;
}

static int model_guard(pid_t* pid);
static uint64_t ticks = 1000, elapsed;
static int timed_out, killed;
static pid_t exited;

static int model_clock(uint64_t* sample)
{
    *sample = ticks;
    return 0;
}

static ssize_t model_send(int fd, const void* data, size_t size)
{
    (void)fd;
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
    assert(pid == 105 && sig == SIGKILL);
    ++killed;
    return 0;
}

static ssize_t model_receive(int fd, void* bytes, size_t size)
{
    ticks += elapsed;
    return read(fd, bytes, size);
}

#undef poll
#define poll model_poll
#define st_receive model_receive
#define st_send model_send
#define st_clock model_clock
#define waitpid model_wait
#define kill model_kill
#define pr_kill_begin(k, id, time) ((k)->sid = (id))
#define ok_accept4(fd, address, length, flags) ((void)(fd), model_accept())
#define pr_guard_start model_guard
#define child_events_open() 101
#define pr_display_directory() 0
#define st_listen_at(path) 100
#define main sessiond_main
#include "../apps/sessiond/main.c"
#undef main

static int model_guard(pid_t* pid)
{
    *pid = 103;
    greeter.pid = 104;
    control.fd = display[0];
    control.count = 1;
    control.queue[0].request = CP_END;
    control.queue[0].deadline = now + COMPOSITOR_MS;
    worker.fd = account[0];
    worker.kind = SS_ENROLL;
    clients[0] = (struct client){.fd = client[0], .state = WATCHING};
    return 102;
}

static void run(int error)
{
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
    compositor_step();
    assert(killed && control.fd < 0);
    close(display[1]);

    ticks += SEAT_MS;
    greeter.kill.sid = 0;
    exited = greeter.pid;
    reap_children();
    assert(!greeter.pid && greeter.next == ticks + BACKOFF_MS);
}

int main(void)
{
    run(ENOMEM);
    run(EAGAIN);
    run(-POLLERR);
    run(-POLLNVAL);
    run(-(POLLIN | POLLERR));
    deadlines();
    return 0;
}
