/* Session ownership through kernel process jobs. The kernel ends a job when
 * its descriptor closes, so no session outlives sessiond. */
#include <ok/syscall.h>
#include "launch.h"

#include <errno.h>
#include <signal.h>
#include <unistd.h>

/* The leader (wldesktop) gives its programs 2 s of their own before it exits:
 * this is longer, or both would end at once and the leader be killed on its
 * way out. */
enum
{
    TERM_MS = 3500,
    KILL_MS = 5000
};

static struct owned
{
    int job; /* -1: none */
    int ending, asked, killed, empty, reported;
    uint64_t started;
} sessions[PR_SESSIONS] = {{.job = -1}, {.job = -1}};

static int job_signal(int job, int sig)
{
    return (int)ok_syscall_ret(ok_syscall6(OK_SYS_JOB_SIGNAL, job, sig, 0, 0, 0, 0));
}

pid_t pr_start(enum pr_session session, const struct pr_launch* launch, int* exec_fd)
{
    if (sessions[session].job >= 0)
    {
        errno = EBUSY;
        return -1;
    }
    int job = (int)ok_syscall_ret(ok_syscall6(OK_SYS_JOB_CREATE, OK_JOB_KILL_ON_CLOSE, 0, 0, 0, 0, 0));
    if (job < 0)
    {
        return -1;
    }
    pid_t pid = pr_spawn(launch, job, exec_fd);
    if (pid < 0)
    {
        int error = errno;
        close(job);
        errno = error;
        return -1;
    }
    /* Keep the same owner from fork through publication or rollback. */
    sessions[session].job = job;
    return pid;
}

pid_t pr_add(enum pr_session session, const struct pr_launch* launch, int* exec_fd)
{
    if (sessions[session].job < 0 || sessions[session].ending)
    {
        errno = EBUSY;
        return -1;
    }
    return pr_spawn(launch, sessions[session].job, exec_fd);
}

/* A repeated KILL is harmless. TERM waits for the last one's dispatch. */
static void ask(enum pr_session session, uint64_t now)
{
    int job = sessions[session].job;
    if (now - sessions[session].started >= TERM_MS)
    {
        sessions[session].killed |= job_signal(job, SIGKILL) == 0;
    }
    else if (!sessions[session].asked)
    {
        sessions[session].asked = job_signal(job, SIGTERM) == 0 || (errno != EBUSY && errno != EINTR);
    }
}

void pr_signal_all(enum pr_session session, uint64_t now)
{
    if (sessions[session].job >= 0 && !sessions[session].ending)
    {
        sessions[session].ending = 1;
        sessions[session].started = now;
        ask(session, now);
    }
}

void pr_cancel_start(enum pr_session session, uint64_t now)
{
    if (sessions[session].job >= 0 && !sessions[session].ending)
    {
        sessions[session].ending = 1;
        sessions[session].started = now - TERM_MS; /* it showed nothing yet: no TERM */
        ask(session, now);
    }
}

int pr_ending(enum pr_session session)
{
    return sessions[session].ending;
}

int pr_count_live(enum pr_session session)
{
    struct ok_job_info info;
    int job = sessions[session].job;
    if (job < 0)
    {
        return 0;
    }
    long result = ok_syscall6(OK_SYS_JOB_QUERY, job, (long)&info, sizeof(info), 0, 0, 0);
    return ok_syscall_ret(result) < 0 ? -1 : (int)info.live;
}

int pr_wait_empty(enum pr_session session, uint64_t now, int leader_alive, unsigned* left)
{
    *left = 0;
    if (!sessions[session].ending)
    {
        return sessions[session].job < 0;
    }
    int live = pr_count_live(session);
    sessions[session].empty = !live;
    if (live)
    {
        if (!sessions[session].killed)
        {
            ask(session, now);
        }
        if (live > 0 && !sessions[session].reported && now - sessions[session].started >= TERM_MS + KILL_MS)
        {
            sessions[session].reported = 1;
            *left = (unsigned)live;
        }
        return 0;
    }
    if (leader_alive)
    {
        return 0;
    }
    /* Only this descriptor could add a process to the empty job. */
    close(sessions[session].job);
    sessions[session] = (struct owned){.job = -1};
    return 1;
}

int pr_empty_descriptor(enum pr_session session)
{
    /* Readable for good once empty: watch it only until that was seen. */
    return sessions[session].ending && !sessions[session].empty ? sessions[session].job : -1;
}
