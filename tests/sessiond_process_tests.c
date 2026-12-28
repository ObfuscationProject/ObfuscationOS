#include <assert.h>

static int state_fd = -1, no_state;
static const char* status_line;

static ssize_t state_read(int fd, void* out, size_t size)
{
    assert(fd == state_fd && size > strlen(status_line));
    memcpy(out, status_line, strlen(status_line));
    return (ssize_t)strlen(status_line);
}

static int state_open(const char* path, int flags, ...)
{
    assert(!strcmp(path, "/proc/47/stat"));
    if (no_state)
    {
        errno = ENFILE;
        return -1;
    }
    return state_fd = host_open("/dev/null", flags);
}

static int gone;

static int state_kill(pid_t pid, int sig)
{
    assert(pid == 47 && !sig);
    errno = ESRCH;
    return gone ? -1 : 0;
}

#undef open
#define open state_open
#define read state_read
#define kill state_kill
#include "../apps/sessiond/process.c"
#undef open
#undef read
#undef kill

enum
{
    JOB = 40
};

static long create_error, fork_error, signal_error, query_error;
static int live, sent, signals, spawned, closed;

static long job_call(long number, long a, long b, long c, long d, long e, long f)
{
    assert(!d && !e && !f);
    if (number == OK_SYS_JOB_CREATE)
    {
        assert(a == OK_JOB_KILL_ON_CLOSE && !b && !c);
        return create_error ? create_error : JOB;
    }
    assert(a == JOB);
    if (number == OK_SYS_JOB_SIGNAL)
    {
        assert(!c);
        ++signals;
        if (signal_error)
        {
            return signal_error;
        }
        sent = (int)b;
        return 0;
    }
    assert(number == OK_SYS_JOB_QUERY && c == sizeof(struct ok_job_info));
    if (!query_error)
    {
        *(struct ok_job_info*)b = (struct ok_job_info){.live = (uint32_t)live};
    }
    return query_error;
}

static long job_result(long result)
{
    if (result < 0)
    {
        errno = (int)-result;
        return -1;
    }
    return result;
}

static pid_t job_spawn(const struct pr_launch* launch, int job, int* exec_fd)
{
    assert(!launch && !exec_fd && job == JOB);
    ++spawned;
    errno = (int)-fork_error;
    return fork_error ? -1 : 47;
}

static int job_close(int fd)
{
    assert(fd == JOB);
    ++closed;
    errno = EIO; /* must not replace the reported error */
    return 0;
}

#define ok_syscall6 job_call
#define ok_syscall_ret job_result
#define pr_spawn job_spawn
#define close job_close
#include "../apps/sessiond/members.c"

static void states(void)
{
    const struct
    {
        const char* line;
        int exited;
    } cases[] = {
        {"47 (app) R 1 47 42\n", 0},
        {"47 (app) Z 1 47 42\n", 1},
        {"47 (a ) S )) Z 1 47 42\n", 1},
        {"47 (a ) Z ) T 1 47 42\n", 0},
        {"47 (a ) Z ", 0},
        {"48 (app) Z 1 47 42\n", 0}
    };

    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i)
    {
        status_line = cases[i].line;
        assert(pr_exited(47) == cases[i].exited);
    }
    no_state = 1;
    assert(!pr_exited(47));
    gone = 1;
    assert(pr_exited(47));
}

static void start(void)
{
    unsigned left;
    create_error = -EAGAIN;
    assert(pr_start(PR_DESKTOP, 0, 0) < 0 && errno == EAGAIN && !spawned && !closed);
    create_error = 0;
    fork_error = -ENOMEM;
    assert(pr_start(PR_DESKTOP, 0, 0) < 0 && errno == ENOMEM && spawned == 1 && closed == 1);
    fork_error = 0;
    assert(!pr_count_live(PR_DESKTOP) && pr_wait_empty(PR_DESKTOP, 0, 0, &left));
    pr_signal_all(PR_DESKTOP, 0);
    pr_cancel_start(PR_DESKTOP, 0);
    assert(!signals && !pr_ending(PR_DESKTOP));
    live = 3;
    assert(pr_start(PR_DESKTOP, 0, 0) == 47 && pr_count_live(PR_DESKTOP) == 3);
    assert(pr_start(PR_DESKTOP, 0, 0) < 0 && errno == EBUSY && spawned == 2 && closed == 1);
    /* A session is not over before its end was asked for. */
    assert(!pr_wait_empty(PR_DESKTOP, 1, 0, &left) && !signals);
}

static void end(void)
{
    unsigned left;
    start();
    /* The kernel still sends the last signal. */
    signal_error = -EBUSY;
    pr_signal_all(PR_DESKTOP, 100);
    assert(pr_ending(PR_DESKTOP) && signals == 1 && pr_empty_descriptor(PR_DESKTOP) == JOB);
    signal_error = 0;
    pr_signal_all(PR_DESKTOP, 101);
    assert(signals == 1);
    assert(!pr_wait_empty(PR_DESKTOP, 102, 1, &left) && sent == SIGTERM && signals == 2);
    assert(!pr_wait_empty(PR_DESKTOP, 99 + TERM_MS, 1, &left) && sent == SIGTERM && signals == 2 && !left);
    signal_error = -EINTR;
    assert(!pr_wait_empty(PR_DESKTOP, 100 + TERM_MS, 1, &left) && signals == 3);
    signal_error = 0;
    assert(!pr_wait_empty(PR_DESKTOP, 101 + TERM_MS, 1, &left) && sent == SIGKILL && signals == 4);
    /* Processes in the kernel can outlive KILL. They are reported once. */
    assert(!pr_wait_empty(PR_DESKTOP, 99 + TERM_MS + KILL_MS, 0, &left) && !left);
    assert(!pr_wait_empty(PR_DESKTOP, 100 + TERM_MS + KILL_MS, 0, &left) && left == 3);
    assert(!pr_wait_empty(PR_DESKTOP, 101 + TERM_MS + KILL_MS, 0, &left) && !left && signals == 4);
    live = 0;
    query_error = -EIO;
    assert(pr_count_live(PR_DESKTOP) == -1);
    assert(!pr_wait_empty(PR_DESKTOP, 102 + TERM_MS + KILL_MS, 0, &left) && pr_ending(PR_DESKTOP));
    query_error = 0;
    /* The leader is a zombie that sessiond has not collected yet. */
    assert(!pr_wait_empty(PR_DESKTOP, 103 + TERM_MS + KILL_MS, 1, &left) && closed == 1);
    assert(pr_empty_descriptor(PR_DESKTOP) == -1 && pr_ending(PR_DESKTOP));
    assert(pr_wait_empty(PR_DESKTOP, 104 + TERM_MS + KILL_MS, 0, &left) && closed == 2);
    assert(!pr_ending(PR_DESKTOP) && !pr_count_live(PR_DESKTOP));
}

/* A kernel without TERM for jobs, and a launch given up. */
static void refusals(void)
{
    unsigned left;
    signals = sent = 0;
    live = 1;
    assert(pr_start(PR_GREETER, 0, 0) == 47);
    signal_error = -EOPNOTSUPP;
    pr_signal_all(PR_GREETER, 0);
    assert(!pr_wait_empty(PR_GREETER, 1, 0, &left) && signals == 1);
    signal_error = 0;
    assert(!pr_wait_empty(PR_GREETER, TERM_MS, 0, &left) && sent == SIGKILL);
    live = 0;
    assert(pr_wait_empty(PR_GREETER, TERM_MS + 1, 0, &left));
    live = 1;
    sent = 0;
    assert(pr_start(PR_DESKTOP, 0, 0) == 47);
    /* KILL at once, and survivors are reported like any session's. */
    pr_cancel_start(PR_DESKTOP, 5);
    assert(sent == SIGKILL && pr_ending(PR_DESKTOP));
    sent = 0;
    pr_signal_all(PR_DESKTOP, 6);
    assert(!sent && !pr_wait_empty(PR_DESKTOP, 4 + KILL_MS, 0, &left) && !left);
    assert(!pr_wait_empty(PR_DESKTOP, 5 + KILL_MS, 0, &left) && left == 1 && !sent);
    assert(!pr_wait_empty(PR_DESKTOP, 6 + KILL_MS, 0, &left) && !left);
    live = 0;
    assert(pr_wait_empty(PR_DESKTOP, 7 + KILL_MS, 0, &left));
    assert(closed == 4);
}

int main(void)
{
    states();
    end();
    refusals();
    return 0;
}
