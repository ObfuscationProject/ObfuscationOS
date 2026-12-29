#include "../lib/server_wait.h"
#include "../lib/startup.h"
#include "../resolver/resolver.h"

#include <errno.h>
#include <unistd.h>

#include <stdio.h>

static struct rs_hosts hosts;
static struct rs_workspace workspace;
static struct rs_server server;

int main(int argc, char** argv, char** environment)
{
    STARTUP("resolved", "start");
    int ready = rs_ready_descriptor(environment);
    (void)argv;
    rs_server_reset(&server);
    if (argc != 1 || getppid() != 1 || geteuid() || getegid() || ready < 0)
    {
        fputs("resolved: invalid service launch\n", stderr);
        return 1;
    }
    if (rs_service_open(&server, &hosts, &workspace, ready) < 0)
    {
        goto done;
    }
    STARTUP("resolved", "ready");
    for (;;)
    {
        uint64_t now;
        if (rs_clock(&now) < 0)
        {
            break;
        }
        int step = rs_server_step(&server, now);
        if (server_wait(
                step,
                server.listener,
                server.client.fd,
                server.client.reply.size != 0,
                &server.client.deadline,
                rs_clock
            )
            < 0)
        {
            break;
        }
    }
done:
    perror("resolved");
    rs_server_close(&server);
    return 1;
}
