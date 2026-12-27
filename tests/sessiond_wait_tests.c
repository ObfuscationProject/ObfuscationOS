#define main sessiond_main
#include "../apps/sessiond/main.c"
#undef main

#include <assert.h>

int main(void)
{
    assert(PR_MEMBERS == OK_SDK_MAX_PROCESSES);
    int last = OK_SDK_MAX_PROCESS_FDS - 1;
    assert(dup2(1, last) == last);
    pr_close_from(-1, -1);
    assert(fcntl(last, F_GETFD) == -1 && errno == EBADF);

    ss_init(&table);
    for (unsigned i = 0; i < CLIENTS; ++i)
    {
        clients[i].fd = -1;
    }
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
    assert(wait_timeout() == PROBE_MS);
    table.sessions[0].phase = SS_RUNNING;
    login.phase = LAUNCH_STARTING;
    login.deadline = now + 300;
    assert(wait_timeout() == 300);
    login.phase = LAUNCH_EARLY_MAP;
    assert(wait_timeout() == 300);
    login.phase = LAUNCH_RUNNING;
    assert(wait_timeout() == 300);
    login.phase = LAUNCH_CHECKING;
    assert(wait_timeout() == 300);
    login.phase = LAUNCH_SHOWING;
    login.deadline = 0;
    assert(wait_timeout() == -1);
    graphical.kill.sid = 42;
    assert(wait_timeout() == PROBE_MS);
    graphical.kill.sid = 0;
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
    assert(wait_timeout() == -1);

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
