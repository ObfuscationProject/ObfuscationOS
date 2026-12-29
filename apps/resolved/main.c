#include "../lib/publish.h"
#include "../lib/server_wait.h"
#include "../resolver/resolver.h"

#include <errno.h>
#include <unistd.h>

#include <stdio.h>

static struct rs_hosts hosts;
static struct rs_workspace workspace;
static struct rs_server server;

static int configure(const struct rs_request* request)
{
    const char* target = "lease.conf";
    if (strcmp(request->name, "auto"))
    {
        char record[32] = "nameserver ";
        strcpy(record + 11, request->name);
        strcpy(record + strlen(record), "\n");
        if (publish_value("/run/netd/manual.conf", record))
        {
            return -1;
        }
        target = "manual.conf";
    }
    /* Renewals replace lease.conf without disturbing a manual choice. */
    const char* staging = "/run/netd/resolver.new";
    unlink(staging);
    return symlink(target, staging) || rename(staging, "/run/netd/resolv.conf");
}

int main(int argc, char** argv, char** environment)
{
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
    server.configure = configure;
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
