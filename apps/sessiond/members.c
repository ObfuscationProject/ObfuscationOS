/* Session ownership via kernel session IDs and a guard for service death. */
#include "scanner.h"

#include <errno.h>
#include <signal.h>
#include <unistd.h>

enum
{
    RETRY_MS = 250
};

static struct
{
    pid_t pid;
    int fd;
    uint64_t retry;
} guard = {.fd = -1};

static struct
{
    int32_t sid;
    struct pr_kill scan;
    int ending;
} sessions[PR_SESSIONS];

static void retire_guard(uint64_t now)
{
    /* Keep the writer until reap. EOF would start a partial orphan sweep. */
    kill(guard.pid, SIGKILL);
    guard.retry = now + RETRY_MS;
}

uint64_t pr_service_retry(void)
{
    return guard.retry;
}

int pr_watch_service(pid_t reaped, uint64_t now)
{
    if (reaped)
    {
        if (reaped == guard.pid)
        {
            close(guard.fd);
            guard.fd = -1;
            guard.pid = 0;
            guard.retry = now + RETRY_MS;
        }
        return 0;
    }
    if (now < guard.retry)
    {
        return 0;
    }
    if (guard.fd >= 0)
    {
        if (guard.retry)
        {
            retire_guard(now);
        }
        return 0;
    }
    guard.fd = pr_guard_start(&guard.pid);
    if (guard.fd < 0)
    {
        guard.pid = 0;
        guard.retry = now + RETRY_MS;
        return -1;
    }
    for (unsigned i = 0; i < PR_SESSIONS; ++i)
    {
        int32_t sid = sessions[i].sid;
        if (sid && pr_guard_record(guard.fd, sid, 1) < 0)
        {
            retire_guard(now);
            return -1;
        }
    }
    guard.retry = 0;
    return 0;
}

pid_t pr_start(enum pr_session session, const struct pr_launch* launch, int* exec_fd)
{
    if (guard.fd < 0 || guard.retry || sessions[session].sid)
    {
        errno = EBUSY;
        return -1;
    }
    pid_t pid = pr_spawn(launch, guard.fd, exec_fd);
    if (pid > 0)
    {
        /* Keep the same owner from fork through publication or rollback. */
        sessions[session].sid = pid;
    }
    return pid;
}

void pr_cancel_start(enum pr_session session)
{
    /* The launcher is still our unreaped child. */
    if (sessions[session].sid > 0)
    {
        kill(sessions[session].sid, SIGKILL);
    }
}

void pr_signal_all(enum pr_session session, uint64_t now)
{
    if (sessions[session].sid && !sessions[session].ending)
    {
        sessions[session].ending = 1;
        pr_kill_begin(&sessions[session].scan, sessions[session].sid, now);
    }
}

int pr_ending(enum pr_session session)
{
    return sessions[session].ending;
}

int pr_count_live(enum pr_session session, uint64_t now)
{
    /* A count must not mark new members as already sent TERM. */
    static struct pr_kill counts[PR_SESSIONS];
    struct pr_kill* count = &counts[session];
    int32_t sid = sessions[session].sid;
    if (!sid)
    {
        return 0;
    }
    if (count->sid != sid || !count->retry)
    {
        *count = (struct pr_kill){.sid = sid};
    }
    return pr_scan_count(count, now);
}

int pr_wait_empty(enum pr_session session, uint64_t now, int leader_alive, unsigned* left)
{
    struct pr_kill* scan = &sessions[session].scan;
    int32_t sid = sessions[session].sid;
    *left = 0;
    if (!sessions[session].ending)
    {
        return !sid;
    }
    if (!pr_kill_step(scan, now, left) || leader_alive)
    {
        if (!scan->sid)
        {
            scan->sid = sid;
        }
        return 0;
    }
    if (!guard.retry && pr_guard_record(guard.fd, sid, 0) < 0)
    {
        retire_guard(now);
    }
    sessions[session].sid = 0;
    sessions[session].ending = 0;
    return 1;
}
