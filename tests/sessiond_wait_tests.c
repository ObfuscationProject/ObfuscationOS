#include "../apps/seat/seat_transport.h"

static ssize_t model_send(int fd, const void* data, size_t size)
{
    return write(fd, data, size);
}

#define st_send model_send
#include "../apps/sessiond/members.c"
#define main sessiond_main
#include "../apps/sessiond/main.c"
#undef main

#include <assert.h>

static void shutdown_during_start(void)
{
    int display[2], pending[2], requester[2];
    assert(!pipe(display));
    assert(!pipe(pending));
    assert(!pipe(requester));
    control.fd = display[1];
    control.pid = 450;
    login.phase = LAUNCH_REQUESTED;
    login.id = 7;
    clients[0] = (struct client){.fd = pending[1], .state = WAIT_START};
    clients[1].fd = requester[1];
    assert(!control_send(CP_START, login.id, 1000));
    request_power(&clients[1], NC_REBOOT);
    assert(!login.id && clients[0].fd == -1);
    assert(control.count == 2 && control.queue[1].request == CP_END && control.queue[1].id == 7);
    char reply[64] = {0};
    assert(read(pending[0], reply, sizeof(reply)) > 0 && strstr(reply, "code=shutdown"));
    compositor_line(&(struct cp_message){.kind = CP_OK, .display = "/run/wayland/session-7"});
    assert(control.count == 1 && !ss_find_graphical(&table));
    assert(control.ending == 7 && control.deadline == now + COMPOSITOR_MS);
    compositor_line(&(struct cp_message){.kind = CP_OK});
    control.pid = 0;
    control_close();
    close(display[0]);
    close(pending[0]);
    close(requester[0]);
    power.operation = NC_INVALID;
}

int main(void)
{
    int last = OK_SDK_MAX_PROCESS_FDS - 1;
    assert(dup2(1, last) == last);
    pr_close_from(-1, -1);
    assert(fcntl(last, F_GETFD) == -1 && errno == EBADF);

    ss_init(&table);
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        clients[i].fd = -1;
    }
    shutdown_during_start();
    now = 1000;
    control.retry = now + 50;
    assert(wait_timeout() == 50);
    control.fd = 8;
    greeter.pid = 42;
    assert(wait_timeout() == -1);

    worker.fd = 9;
    worker.deadline = now + 35;
    query.fd = 10;
    query.deadline = now + 25;
    activation.fd = 11;
    activation.deadline = now + 15;
    assert(wait_timeout() == 15);
    activation.fd = -1;
    assert(wait_timeout() == 25);
    query.fd = -1;
    assert(wait_timeout() == 35);
    worker.detached = 1;
    assert(wait_timeout() == -1);
    worker.fd = -1;

    control.count = 1;
    control.queue[0].deadline = now + 350;
    assert(wait_timeout() == 350);
    clients[1] = (struct client){.fd = 9, .deadline = now + 7};
    assert(wait_timeout() == 7);
    now += 7;
    assert(!wait_timeout());
    clients[1].state = WATCHING;
    control.count = 0;
    table.sessions[0] = (struct ss_session){.id = 1, .phase = SS_CONSOLE};
    console_due = now + CONSOLE_MS;
    assert(wait_timeout() == 1000);
    now += 990;
    assert(wait_timeout() == 10);
    table.sessions[0].phase = SS_RUNNING;
    login.phase = LAUNCH_STARTING;
    login.deadline = now + 300;
    assert(wait_timeout() == 300);
    login.phase = LAUNCH_RUNNING;
    assert(wait_timeout() == 300);
    login.phase = LAUNCH_CHECKING;
    assert(wait_timeout() == 300);
    for (int ready = 0; ready <= 1; ++ready)
    {
        control.count = 1;
        control.queue[0].request = CP_STATUS;
        control.queue[0].id = 1;
        compositor_line(&(struct cp_message){.kind = CP_STATUS_REPLY, .active = 1, .ready = ready});
        assert(table.sessions[0].phase == SS_RUNNING);
        if (!ready)
        {
            assert(login.phase == LAUNCH_RUNNING && login.deadline > now + 30000);
            now = login.deadline;
            login.phase = LAUNCH_CHECKING;
            login.deadline = now + COMPOSITOR_MS;
        }
    }
    assert(login.phase == LAUNCH_SHOWING && !login.deadline);
    assert(wait_timeout() == -1);
    assert(pr_empty_descriptor(PR_DESKTOP) == -1);
    sessions[PR_DESKTOP] = (struct owned){.job = 12};
    assert(pr_empty_descriptor(PR_DESKTOP) == -1);
    sessions[PR_DESKTOP].ending = 1;
    assert(wait_timeout() == PROBE_MS && pr_empty_descriptor(PR_DESKTOP) == 12);
    /* An empty job stays readable. Its leader may still need collection. */
    sessions[PR_DESKTOP].empty = 1;
    assert(pr_empty_descriptor(PR_DESKTOP) == -1);
    sessions[PR_DESKTOP] = (struct owned){.job = -1};
    table.sessions[0].phase = SS_ENDING;
    control.ending = 1;
    control.deadline = now + 18;
    assert(wait_timeout() == 18);
    control.fd = -1;
    control.retry = now + 500;
    assert(wait_timeout() == 18);
    control.deadline = 0;
    control.ending = 0;
    control.fd = 8;
    assert(wait_timeout() == PROBE_MS);
    table.sessions[0].id = greeter.pid = 0;
    greeter.next = now + 250;
    assert(wait_timeout() == 250);
    power.operation = NC_HALT;
    power.drain_by = now + POWER_DRAIN_MS;
    power.next = now + 1000;
    assert(wait_timeout() == 1000);
    login.id = 1;
    login.phase = LAUNCH_REQUESTED;
    login.deadline = now + 30;
    control.fd = -1;
    assert(wait_timeout() == 30);
    login.phase = LAUNCH_FAILED;
    assert(wait_timeout() == 500);
    control.fd = 8;
    assert(wait_timeout() == POWER_DRAIN_MS);
    login.id = 0;
    activation.fd = 11;
    activation.deadline = now + POWER_DRAIN_MS + 1;
    assert(wait_timeout() == POWER_DRAIN_MS);

    int children = child_events_open();
    assert(children >= 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid)
    {
        _Exit(17);
    }
    siginfo_t info;
    assert(!waitid(P_PID, pid, &info, WEXITED | WNOWAIT));
    struct pollfd wait[] = {{-1, POLLIN, 0}, {children, POLLIN, 0}};
    assert(poll(wait, 2, 1000) == 1 && wait[1].revents == POLLIN);
    int status;
    assert(waitpid(-1, &status, WNOHANG) == pid && WEXITSTATUS(status) == 17);
    assert(!poll(wait, 2, 0));
    return 0;
}
