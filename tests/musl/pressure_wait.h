#ifndef MUSL_PRESSURE_WAIT_H
#define MUSL_PRESSURE_WAIT_H

#include <errno.h>
#include <sys/wait.h>
#include <time.h>

static pid_t pressure_wait(pid_t pid, int* status)
{
    int flags = 0;
    for (;;)
    {
        pid_t done = waitpid(pid, status, flags);
        if (done == pid || (done < 0 && errno == ECHILD))
        {
            return done;
        }
        if (done < 0 && errno == EINTR)
        {
            continue;
        }
        /* A blocking wait may itself need an allocation. */
        flags = WNOHANG;
        const struct timespec delay = {.tv_nsec = 1000000L};
        nanosleep(&delay, 0);
    }
}

static inline int pressure_reap(const pid_t* children, unsigned count, int expected)
{
    int failed = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        int status;
        if (pressure_wait(children[i], &status) != children[i] || !WIFEXITED(status) || WEXITSTATUS(status) != expected)
        {
            failed = 1;
        }
    }
    return failed;
}

#endif
