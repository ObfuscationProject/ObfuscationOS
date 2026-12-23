/*
 * The client a compositor started with `-- CLIENT` runs (the gates' mode):
 * spawning it, following its connection, reaping it through libwayland's
 * signalfd SIGCHLD source, and ending with it (--exit-with-client).
 */
#define _GNU_SOURCE
#include "compositor.h"

#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

/* SIGCHLD through libwayland's signalfd source: reap the client. */
static int child_signal(int signal_number, void* data)
{
    (void)signal_number;
    struct comp_server* server = data;
    int status = 0;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0)
    {
        comp_log("OK_COMPOSITOR sigchld=signalfd pid=%d status=%d\n", (int)pid, status);
        if (pid == server->client_pid)
        {
            server->client_status = status;
            server->client_reaped = 1;
            if (server->client_gone && server->exit_with_client)
            {
                server->quit = 1;
            }
        }
    }
    return 0;
}

static int reap_timeout(void* data)
{
    struct comp_server* server = data;
    comp_log("OK_COMPOSITOR sigchld=timeout pid=%d\n", (int)server->client_pid);
    server->quit = 1;
    return 0;
}

/* Session */

static void client_destroyed(struct wl_listener* listener, void* data)
{
    (void)data;
    struct comp_server* server = wl_container_of(listener, server, client_destroy);
    comp_log("OK_COMPOSITOR client=disconnected pid=%d\n", (int)server->client_pid);
    server->client = NULL;
    server->client_gone = 1;
    /* With --exit-with-client: once the signalfd source reaped it, or after 3 s. */
    if (server->exit_with_client)
    {
        if (server->client_reaped)
        {
            server->quit = 1;
        }
        else
        {
            wl_event_source_timer_update(server->reap_timeout, 3000);
        }
    }
}

static void client_created(struct wl_listener* listener, void* data)
{
    struct comp_server* server = wl_container_of(listener, server, client_destroy);
    struct wl_client* client = data;
    pid_t pid = 0;
    wl_client_get_credentials(client, &pid, NULL, NULL);
    if (server->client || pid != server->client_pid)
    {
        return;
    }
    server->client = client;
    wl_list_remove(&listener->link);
    server->client_destroy.notify = client_destroyed;
    wl_client_add_destroy_listener(client, &server->client_destroy);
    comp_log("OK_COMPOSITOR client=connected pid=%d\n", (int)pid);
}

static pid_t spawn_client(char** argv)
{
    pid_t pid = fork();
    if (pid == 0)
    {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGPIPE, SIG_DFL);
        execv(argv[0], argv);
        comp_log("OK_COMPOSITOR fail=client-exec errno=%d\n", errno);
        _exit(127);
    }
    return pid;
}

/* SIGTERM, how PID1 stops the service: an orderly end. */
static int stop_signal(int signal_number, void* data)
{
    struct comp_server* server = data;
    comp_log("OK_COMPOSITOR stopping signal=%d\n", signal_number);
    server->quit = 1;
    return 0;
}

int comp_launch_init(struct comp_server* server, int with_client)
{
    /* libwayland's signal source is a signalfd, its timer a timerfd. The
     * kernel allows 64 descriptors a process: only the signal each mode needs. */
    server->signal_source = with_client ? wl_event_loop_add_signal(server->loop, SIGCHLD, child_signal, server)
                                        : wl_event_loop_add_signal(server->loop, SIGTERM, stop_signal, server);
    server->reap_timeout = wl_event_loop_add_timer(server->loop, reap_timeout, server);
    return server->signal_source && server->reap_timeout ? 0 : -1;
}

int comp_launch_client(struct comp_server* server, char** argv)
{
    server->client_destroy.notify = client_created;
    wl_display_add_client_created_listener(server->display, &server->client_destroy);
    server->client_pid = spawn_client(argv);
    if (server->client_pid < 0)
    {
        return -1;
    }
    comp_log("OK_COMPOSITOR client=spawned pid=%d\n", (int)server->client_pid);
    return 0;
}

int comp_launch_finish(struct comp_server* server)
{
    if (server->client_pid <= 0)
    {
        return -1;
    }
    if (server->client)
    {
        wl_client_destroy(server->client);
    }
    int status = server->client_status;
    if (!server->client_reaped)
    {
        pid_t reaped;
        do
        {
            reaped = waitpid(server->client_pid, &status, 0);
        } while (reaped < 0 && errno == EINTR);
        if (reaped != server->client_pid)
        {
            status = 128 << 8;
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}
