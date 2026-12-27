#include <assert.h>
#include <setjmp.h>

static jmp_buf done;
static int reads, pauses, fault, result;
static int state_fd = -1, no_state;
static const char* status_line = "47 (app) R 1 47 42\n";

static ssize_t guard_read(int fd, void* out, size_t size)
{
    if (fd == state_fd)
    {
        assert(size > strlen(status_line));
        memcpy(out, status_line, strlen(status_line));
        return strlen(status_line);
    }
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

static int fail_open, fail_read, member, sent, listed, forks, opens, rewinds;

static int churn, high, late, samples, batches, cursor, departure;

static inline ssize_t proc_bound(int fd, void* out, size_t size, off_t offset)
{
    assert(fd >= 0 && offset == 0);
    ++samples;
    return snprintf(out, size, "0.00 0.00 0.00 1/4 %d\n", churn ? high : 47);
}

#define pread proc_bound

static inline off_t proc_seek(int fd, off_t offset, int whence)
{
    assert(fd >= 0 && offset >= 0);
    if (whence == SEEK_CUR)
    {
        return cursor;
    }
    assert(whence == SEEK_SET);
    ++rewinds;
    listed = 0;
    return cursor = (int)offset;
}

#define lseek proc_seek

static int proc_open(const char* path, int flags, ...)
{
    if (!strcmp(path, "/proc/loadavg"))
    {
        return host_open("/dev/null", flags);
    }
    if (!strcmp(path, "/proc/47/stat") || !strcmp(path, "/proc/171/stat"))
    {
        if (no_state)
        {
            errno = ENFILE;
            return -1;
        }
        return state_fd = host_open("/dev/null", flags);
    }
    assert(!strcmp(path, "/proc"));
    ++opens;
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
    if (churn)
    {
        ++batches;
        uint16_t length = 32;
        for (int i = 0; i < 8; ++i)
        {
            char* entry = (char*)buffer + i * length;
            memcpy(entry + 16, &length, 2);
            snprintf(entry + 19, length - 19, "%d", ++cursor);
        }
        high = cursor + 80;
        return 8 * length;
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
    if (churn)
    {
        if (pid == late)
        {
            /* The target arrives after the first boundary was sampled. */
            return 42;
        }
        return 9;
    }
    assert(pid == 47);
    if (departure < 0)
    {
        errno = ENOMEM;
        return -1;
    }
    return departure ? 47 : 42;
}

static int proc_kill(pid_t pid, int sig)
{
    assert(pid == 47 || (churn && pid == late));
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
#undef read
#include "../apps/sessiond/members.c"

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
    pid_t pid;
    fail_open = 1;
    assert(pr_guard_start(&pid) < 0 && !forks);
    fail_open = opens = 0;
    assert(pr_guard_start(&pid) < 0 && forks == 1 && opens == 2);
    forks = 0;
    guard_faults();
    struct pr_kill sweep;
    unsigned left;
    member = fail_open = no_state = 1;
    pr_kill_begin(&sweep, 42, 0);
    assert(!pr_kill_step(&sweep, 100, &left) && sweep.sid == 42);
    assert(sent == SIGTERM && rewinds && opens == 2);
    fail_open = no_state = 0;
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
    member = 1;
    sent = 0;
    status_line = "47 (a ) S )) Z 1 47 42\n";
    pr_kill_begin(&sweep, 42, 0);
    assert(pr_kill_step(&sweep, 1, &left) && !sent);
    status_line = "47 (a ) Z ) T 1 47 42\n";
    pr_kill_begin(&sweep, 42, 0);
    assert(sent == SIGTERM);
    status_line = "47 (a ) Z ";
    assert(!pr_kill_step(&sweep, 1, &left));
    no_state = 1;
    assert(!pr_kill_step(&sweep, PR_TERM_MS, &left) && sent == SIGKILL);
    no_state = sent = 0;
    status_line = "47 (app) Z 1 47 42\n";
    assert(pr_kill_step(&sweep, PR_TERM_MS + 1, &left) && !sent);
    status_line = "47 (app) S 1 47 42\n";
    pr_kill_begin(&sweep, 42, 0);
    assert(sent == SIGTERM && sweep.count == 1);
    departure = -1;
    sent = 0;
    assert(!pr_kill_step(&sweep, PR_TERM_MS, &left) && !sent && sweep.count == 1);
    departure = 1;
    assert(pr_kill_step(&sweep, PR_TERM_MS + 1, &left) && !sent && !sweep.count);
    departure = 0;
    for (int pass = 0; pass < 2; ++pass)
    {
        churn = 1;
        high = 112;
        batches = samples = sent = 0;
        late = pass ? 171 : 0;
        no_state = 1;
        pr_kill_begin(&sweep, 42, 0);
        for (int step = 1; step <= 20 && sweep.sid && !sent; ++step)
        {
            int before = batches;
            pr_kill_step(&sweep, step * 100, &left);
            assert(batches - before <= 4);
        }
        assert(pass ? (sent == SIGTERM && sweep.sid) : (!sweep.sid && !sent));
        assert(samples >= 2 && batches > 8);
    }
    /* Counting must neither signal members nor convert an incomplete walk to zero. */
    churn = sent = 0;
    fail_read = 1;
    sessions[PR_DESKTOP].sid = 42;
    assert(pr_count_live(PR_DESKTOP, 1) < 0 && !sent);
    fail_read = 0;
    assert(pr_count_live(PR_DESKTOP, 2) == 1 && !sent);
    assert(!pr_count_live(PR_GREETER, 2));
    int records[2];
    assert(!pipe(records));
    guard.fd = records[1];
    assert(pr_start(PR_DESKTOP, 0, 0) < 0 && errno == EBUSY && !forks);
    member = 0;
    pr_signal_all(PR_DESKTOP, 3);
    assert(!sent && pr_ending(PR_DESKTOP));
    member = 1;
    assert(pr_count_live(PR_DESKTOP, 4) == 1 && !sent);
    assert(!pr_wait_empty(PR_DESKTOP, 5, 0, &left) && sent == SIGTERM);
    assert(!pr_wait_empty(PR_DESKTOP, PR_TERM_MS + 3, 0, &left) && sent == SIGKILL);
    member = 0;
    assert(!pr_wait_empty(PR_DESKTOP, PR_TERM_MS + 4, 1, &left));
    assert(pr_wait_empty(PR_DESKTOP, PR_TERM_MS + 5, 0, &left));
    assert(!pr_ending(PR_DESKTOP) && !pr_count_live(PR_DESKTOP, PR_TERM_MS + 6));
    struct guard_record removed;
    assert(read(records[0], &removed, sizeof(removed)) == sizeof(removed));
    assert(removed.sid == 42 && !removed.add);
    close(records[0]);
    close(records[1]);
    assert(!forks);
    return 0;
}
