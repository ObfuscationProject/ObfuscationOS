#include "../lib/server_wait.h"
#include "../lib/startup.h"
#include "../time/time_service.h"

#include <errno.h>
#include <unistd.h>

#include <stdio.h>

int main(int argc, char** argv, char** environment)
{
    STARTUP("timed", "start");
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
    STARTUP("timed", "ready");
    for (;;)
    {
        uint64_t now;
        if (ts_clock(&now) < 0)
        {
            break;
        }
        int step = ts_server_step(&server, now);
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
