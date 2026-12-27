#include <assert.h>

static int fail_open, fail_read, member, sent, listed, forks;

static int proc_open(const char* path, int flags, ...)
{
    assert(!strcmp(path, "/proc"));
    listed = 0;
    if (fail_open)
    {
        errno = ENFILE;
        return -1;
    }
    return host_open("/dev/null", flags & ~O_DIRECTORY);
}

static ssize_t proc_read(int fd, void* buffer, size_t size)
{
    assert(fd >= 0 && size >= 24);
    if (fail_read)
    {
        errno = ENOMEM;
        return -1;
    }
    if (!member || listed++)
    {
        return 0;
    }
    uint16_t length = 24;
    memcpy((char*)buffer + 16, &length, 2);
    memcpy((char*)buffer + 19, "47", 3);
    return length;
}

static pid_t proc_sid(pid_t pid)
{
    assert(pid == 47);
    return 42;
}

static int proc_kill(pid_t pid, int sig)
{
    assert(pid == 47);
    if (!member)
    {
        errno = ESRCH;
        return -1;
    }
    if (sig)
    {
        sent = sig;
    }
    return 0;
}

#undef open
#undef getdents64
#define open proc_open
#define getdents64 proc_read
#define getsid proc_sid
#define kill proc_kill
#define fork() (++forks, errno = EAGAIN, -1)
#include "../apps/sessiond/process.c"

int main(void)
{
    struct pr_kill sweep;
    unsigned left;
    member = fail_open = 1;
    pr_kill_begin(&sweep, 42, 0);
    assert(!pr_kill_step(&sweep, 100, &left) && sweep.sid == 42);
    fail_open = 0;
    assert(!pr_kill_step(&sweep, 200, &left) && sent == SIGTERM && !left);
    assert(!pr_kill_step(&sweep, PR_TERM_MS, &left) && sent == SIGKILL);
    assert(!pr_kill_step(&sweep, PR_TERM_MS + PR_KILL_MS, &left) && left == 1 && sweep.sid == 42);
    sent = 0;
    assert(!pr_kill_step(&sweep, PR_TERM_MS + PR_KILL_MS + 50, &left) && sent == SIGKILL);
    member = 0;
    fail_read = 1;
    assert(!pr_kill_step(&sweep, PR_TERM_MS + PR_KILL_MS + 75, &left) && sweep.sid == 42);
    fail_read = 0;
    assert(pr_kill_step(&sweep, PR_TERM_MS + PR_KILL_MS + 100, &left) && !left && !sweep.sid);
    assert(!forks);
    return 0;
}
