#include <assert.h>
#include <setjmp.h>

static jmp_buf done;
static int reads, pauses, fault, result;

static ssize_t guard_read(int fd, void* out, size_t size)
{
    assert(fd == 99 && size == 2 * sizeof(int32_t));
    int32_t record[] = {42, 1};
    if (!reads++)
    {
        memcpy(out, record, size);
        return size;
    }
    if (reads <= 4)
    {
        errno = fault;
        return fault ? -1 : 1;
    }
    return 0;
}

static int guard_pause(const struct timespec* delay, struct timespec* rest)
{
    assert(!rest && !delay->tv_sec && delay->tv_nsec > 0 && delay->tv_nsec <= 50000000L);
    ++pauses;
    return 0;
}

static _Noreturn void guard_exit(int status)
{
    result = status;
    longjmp(done, 1);
}

#undef _Exit
#define _Exit guard_exit
#define read guard_read
#define nanosleep guard_pause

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

static void guard_faults(void)
{
    int errors[] = {ENOMEM, EAGAIN, EINTR, EIO, 0};
    for (volatile unsigned i = 0; i < sizeof(errors) / sizeof(*errors); ++i)
    {
        reads = pauses = listed = 0;
        fault = errors[i];
        if (!setjmp(done))
        {
            guard_main(99);
        }
        if (fault == ENOMEM || fault == EAGAIN || fault == EINTR)
        {
            assert(reads == 5 && result == 0 && pauses == (fault == EINTR ? 1 : 4));
        }
        else
        {
            assert(reads == 2 && result && !pauses);
        }
    }
}

int main(void)
{
    guard_faults();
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
