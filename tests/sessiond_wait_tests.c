#include "../apps/seat/seat_transport.h"

static ssize_t model_send(int fd, const void* data, size_t size)
{
    return write(fd, data, size);
}

#define st_send model_send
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
    control_close();
    close(display[0]);
    close(pending[0]);
    close(requester[0]);
    power.operation = NC_INVALID;
}

int main(void)
{
    assert(PR_MEMBERS == OK_SDK_MAX_PROCESSES);
    int last = OK_SDK_MAX_PROCESS_FDS - 1;
    assert(dup2(1, last) == last);
    pr_close_from(-1);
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
    graphical.mapped_by = now + 300;
    assert(wait_timeout() == 300);
    graphical.mapped = 1;
    assert(wait_timeout() == -1);
    graphical.kill.sid = 42;
    assert(wait_timeout() == PROBE_MS);
    graphical.kill.sid = 0;
    table.sessions[0].phase = SS_ENDING;
    graphical.closed = 1;
    assert(wait_timeout() == PROBE_MS);
    table.sessions[0].id = greeter.pid = 0;
    greeter.next = now + 250;
    assert(wait_timeout() == 250);
    power.operation = NC_HALT;
    power.next = now + 1000;
    assert(wait_timeout() == 1000);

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
