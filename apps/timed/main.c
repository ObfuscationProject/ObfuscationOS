#include "../lib/publish.h"
#include "../lib/server_wait.h"
#include "../time/time_service.h"
#include "../time/zone.h"

#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio.h>

static pid_t sync_pid;

static int configure(const struct ts_request* request)
{
    if (request->operation == TS_ZONE)
    {
        unsigned char value[TS_ZONE_SIZE];
        return ts_zone_encode((int)(request->seconds / 60), value) || publish_bytes(TS_ZONE_PATH, value, sizeof(value));
    }
    if (sync_pid > 0)
    {
        return -1;
    }
    sync_pid = fork();
    if (!sync_pid)
    {
        char* args[] = {"/bin/sntp", "-a", "1", 0};
        char* env[] = {0};
        execve(args[0], args, env);
        _Exit(127);
    }
    if (sync_pid < 0)
    {
        return -1;
    }
    publish_value("/run/timed.sync", "pending");
    return 0;
}

int main(int argc, char** argv, char** environment)
{
    struct ts_server server;
    int ready = ts_ready_descriptor(environment);
    (void)argv;
    ts_server_reset(&server);
    if (argc != 1 || getppid() != 1 || geteuid() || getegid() || ready < 0)
    {
        fputs("timed: invalid service launch\n", stderr);
        return 1;
    }
    if (ts_service_open(&server, ready) < 0)
    {
        goto done;
    }
    server.configure = configure;
    for (;;)
    {
        uint64_t now;
        if (ts_clock(&now) < 0)
        {
            break;
        }
        int step = ts_server_step(&server, now);
        if (sync_pid > 0)
        {
            int status;
            pid_t ended = waitpid(sync_pid, &status, WNOHANG);
            if (ended == sync_pid || (ended < 0 && errno != EINTR))
            {
                publish_value(
                    "/run/timed.sync",
                    ended > 0 && WIFEXITED(status) && !WEXITSTATUS(status) ? "ok" : "failed"
                );
                sync_pid = 0;
            }
            else if (!step && server.client.fd < 0)
            {
                struct pollfd wait = {.fd = server.listener, .events = POLLIN};
                if (poll(&wait, 1, 200) < 0 && errno != EINTR)
                {
                    server_backoff(50);
                }
                continue;
            }
        }
        if (server_wait(
                step,
                server.listener,
                server.client.fd,
                server.client.reply.size != 0,
                &server.client.deadline,
                ts_clock
            )
            < 0)
        {
            break;
        }
    }
done:
    perror("timed");
    ts_server_close(&server);
    return 1;
}
