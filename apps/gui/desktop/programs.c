/* Programs started by the desktop (programs.h). */
#define _GNU_SOURCE
#include "programs.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <string.h>

static void run(char** argv, const char* directory, int status_fd)
{
    static const int reset[] = {SIGTERM, SIGINT, SIGCHLD, SIGPIPE, SIGHUP};
    sigset_t none;
    sigemptyset(&none);
    for (size_t index = 0; index < sizeof(reset) / sizeof(reset[0]); ++index)
    {
        signal(reset[index], SIG_DFL);
    }
    sigprocmask(SIG_SETMASK, &none, NULL);
    int null = open("/dev/null", O_RDONLY);
    if (null > 0)
    {
        dup2(null, 0);
        close(null);
    }
    if (!directory || chdir(directory) != 0)
    {
        (void)!chdir("/");
    }
    execv(argv[0], argv);
    int error = errno;
    (void)!write(status_fd, &error, sizeof(error));
    _exit(127);
}

pg_child* pg_start(pg_table* table, int entry, char** argv, const char* directory)
{
    int fds[2];
    if (table->count == PG_MAX)
    {
        errno = EAGAIN;
        return NULL;
    }
    if (pipe2(fds, O_CLOEXEC))
    {
        return NULL;
    }
    pid_t pid = fork();
    if (pid == 0)
    {
        run(argv, directory, fds[1]);
    }
    int error = errno;
    close(fds[1]);
    if (pid < 0)
    {
        close(fds[0]);
        errno = error;
        return NULL;
    }
    pg_child* child = &table->children[table->count++];
    *child = (pg_child){.pid = pid, .entry = entry, .status_fd = fds[0]};
    return child;
}

int pg_exec_result(int status_fd)
{
    int error = 0;
    ssize_t got;
    do
    {
        got = read(status_fd, &error, sizeof(error));
    } while (got < 0 && errno == EINTR);
    close(status_fd);
    return got == (ssize_t)sizeof(error) ? error : 0;
}

int pg_reap(pg_table* table, pid_t* pid, int* entry, int* status, int* status_fd)
{
    *pid = waitpid(-1, status, WNOHANG);
    if (*pid <= 0)
    {
        return 0;
    }
    *entry = -1;
    *status_fd = -1;
    for (int index = 0; index < table->count; ++index)
    {
        if (table->children[index].pid == *pid)
        {
            *entry = table->children[index].entry;
            *status_fd = table->children[index].status_fd;
            table->children[index] = table->children[--table->count];
            break;
        }
    }
    return 1;
}

static long long now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000LL + now.tv_nsec / 1000000L;
}

void pg_stop_all(pg_table* table, int grace_ms)
{
    /* By the clock: on a busy machine a step lasts far longer than its sleep. */
    const long long deadline = now_ms() + grace_ms;
    const struct timespec step = {.tv_nsec = 20 * 1000000L};
    pid_t pid;
    int entry, status, fd;
    for (int index = 0; index < table->count; ++index)
    {
        kill(table->children[index].pid, SIGTERM);
    }
    for (;;)
    {
        while (pg_reap(table, &pid, &entry, &status, &fd))
        {
            if (fd >= 0)
            {
                close(fd);
            }
        }
        if (!table->count)
        {
            return;
        }
        if (now_ms() >= deadline)
        {
            break;
        }
        nanosleep(&step, NULL);
    }
    for (int index = 0; index < table->count; ++index)
    {
        kill(table->children[index].pid, SIGKILL);
    }
    while (table->count && waitpid(table->children[table->count - 1].pid, &status, WNOHANG) > 0)
    {
        --table->count;
    }
}
