#include "../lib/child_events.h"
#include "../lib/publish.h"
#include "../lib/server_wait.h"
#include "../lib/startup.h"
#include "../time/time_service.h"
#include "../time/zone_save.h"

#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio.h>

static pid_t sync_pid;
static int sync_events = -1;
static const char sync_path[] = "/run/timed.sync";

static void sync_status(const char* state)
{
    if (publish_value(sync_path, state))
    {
        unlink(sync_path);
    }
}

/* A new instance cannot reap the previous instance's SNTP child. */
static void recover_sync(void)
{
    int fd = open(sync_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
    {
        return;
    }
    char state[8];
    ssize_t count;
    do
    {
        count = read(fd, state, sizeof(state));
    } while (count < 0 && errno == EINTR);
    close(fd);
    if (count == 7 && !memcmp(state, "pending", 7))
    {
        sync_status("interrupted");
    }
}

static int configure(const struct ts_request* request)
{
    if (request->operation == TS_ZONE || request->operation == TS_CITY)
    {
        struct ts_zone choice = request->operation == TS_CITY
                                    ? (struct ts_zone){.city = (int)request->seconds}
                                    : (struct ts_zone){.city = -1, .minutes = (int)(request->seconds / 60)};
        int directory = open(TS_ZONE_DIR, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (directory < 0)
        {
            return -1;
        }
        int failed = ts_zone_save(directory, ".timed-zone", choice, fsync);
        return close(directory) || failed;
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
    /* Readiness is level triggered, including an exit before this open. */
    sync_events = child_events_open();
    sync_status("pending");
    return 0;
}

static void prepare(struct ts_server* server)
{
    int directory = open(TS_ZONE_DIR, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory >= 0)
    {
        if (ts_zone_migrate(directory, fsync))
        {
            puts("timed: could not migrate setup time zone");
        }
        close(directory);
    }
    recover_sync();
    server->configure = configure;
}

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
    if (ts_service_open(&server, ready, prepare) < 0)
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
        if (sync_pid > 0)
        {
            int status;
            pid_t ended = waitpid(sync_pid, &status, WNOHANG);
            if (ended == sync_pid || (ended < 0 && errno != EINTR))
            {
                if (sync_events >= 0)
                {
                    close(sync_events);
                    sync_events = -1;
                }
                sync_status(ended > 0 && WIFEXITED(status) && !WEXITSTATUS(status) ? "ok" : "failed");
                sync_pid = 0;
            }
        }
        if (server_wait_with_child(
                step,
                server.listener,
                server.client.fd,
                server.client.reply.size != 0,
                &server.client.deadline,
                ts_clock,
                sync_pid > 0 ? &sync_events : 0
            )
            < 0)
        {
            break;
        }
    }
done:
    perror("timed");
    if (sync_events >= 0)
    {
        close(sync_events);
    }
    ts_server_close(&server);
    return 1;
}
