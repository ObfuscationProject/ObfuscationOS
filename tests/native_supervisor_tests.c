#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    TEST_FDS = 80,
    OK_SDK_MAX_PROCESSES = 71
};

struct test_pipe
{
    unsigned char bytes[16];
    size_t size, offset, chunk;
    int again, interrupted;
};
static struct test_pipe descriptors[TEST_FDS];
static unsigned forks, pipes, closes, waits, reads, signals, event_write_calls;
static int pipe_error, fork_error, close_error, wait_error, read_error, clock_error, signal_error;
static int write_error, write_partial, next_fd, next_pid;
static int wait_empty, wait_repeated_error;
static int poll_broken_fd;
static int poll_timeout, poll_result, poll_error, polls, sleep_ms, poll_advance_ms;
static int finish_exec, high_ready, relocated, old_writer_closed;
static void time_ms(unsigned value);

enum
{
    CHILD_FD = TEST_FDS - 1,
    PROC_FD = CHILD_FD - 1
};

static int child_events_open(void)
{
    return CHILD_FD;
}

static int fake_sleep(const struct timespec* pause, struct timespec* remaining)
{
    assert(!remaining && !pause->tv_sec && pause->tv_nsec > 0 && pause->tv_nsec <= 50000000);
    sleep_ms = (int)(pause->tv_nsec / 1000000);
    return 0;
}

static unsigned wait_advance_ms, read_advance_ms, write_advance_ms, close_advance_ms;

static struct
{
    int pid, status;
} reap_queue[16];

static unsigned reap_begin, reap_end;
static int exit_on_read;
static void reap(int pid, int status);

static struct
{
    int pid, number;
} signal_calls[2 * OK_SDK_MAX_PROCESSES + 2];
static struct timespec clock_value;

static int fake_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    assert(fds && count && count <= TEST_FDS && timeout);
    assert(fds[count - 1].fd == CHILD_FD && fds[count - 1].events == POLLIN);
    for (nfds_t i = 0; i < count; ++i)
    {
        if (fds[i].fd == poll_broken_fd)
        {
            fds[i].revents = POLLERR;
            return 1;
        }
    }
    ++polls;
    poll_timeout = timeout;
    time_ms((unsigned)(clock_value.tv_sec * 1000 + clock_value.tv_nsec / 1000000 + poll_advance_ms));
    errno = poll_error;
    return poll_error ? -1 : poll_result;
}

static char events[32768];
static size_t event_size;
static int child_mode, child_error, child_status, child_execs, identity_fault, identity_mismatch;
static unsigned char child_error_bytes[sizeof(int)];
static size_t child_error_size, child_trace_size;
static char child_trace[64];
static uid_t child_uids[3];
static gid_t child_gids[3];
static jmp_buf child_return;

static void trace_child(char operation)
{
    assert(child_mode && child_trace_size + 1 < sizeof(child_trace));
    child_trace[child_trace_size++] = operation;
    child_trace[child_trace_size] = 0;
}

static int fake_clock(clockid_t id, struct timespec* out)
{
    assert(id == CLOCK_MONOTONIC);
    if (clock_error)
    {
        errno = clock_error;
        return -1;
    }
    *out = clock_value;
    return 0;
}

static int fake_pipe(int ends[2], int flags)
{
    ++pipes;
    assert(flags == (O_CLOEXEC | O_NONBLOCK) || flags == O_CLOEXEC);
    if (pipe_error)
    {
        errno = pipe_error;
        return -1;
    }
    assert(next_fd + 1 < TEST_FDS);
    ends[0] = next_fd++;
    ends[1] = next_fd++;
    return 0;
}

static pid_t fake_fork(void)
{
    ++forks;
    if (fork_error)
    {
        errno = fork_error;
        return -1;
    }
    return child_mode ? 0 : next_pid++;
}

static int fake_close(int fd)
{
    assert(fd >= 3 && fd < TEST_FDS);
    ++closes;
    uint64_t advanced = (uint64_t)clock_value.tv_nsec + (uint64_t)close_advance_ms * 1000000;
    clock_value.tv_sec += (time_t)(advanced / 1000000000);
    clock_value.tv_nsec = (long)(advanced % 1000000000);
    if (child_mode && fd != PROC_FD)
    {
        if (fd == high_ready)
        {
            old_writer_closed = 1;
        }
        trace_child('C');
    }
    if (close_error)
    {
        errno = close_error;
        return -1;
    }
    return 0;
}

static ssize_t fake_read(int fd, void* out, size_t capacity)
{
    assert(fd >= 3 && fd < TEST_FDS);
    ++reads;
    if (fd == exit_on_read)
    {
        exit_on_read = 0;
        reap(9, 0);
    }
    uint64_t advanced = (uint64_t)clock_value.tv_nsec + (uint64_t)read_advance_ms * 1000000;
    clock_value.tv_sec += (time_t)(advanced / 1000000000);
    clock_value.tv_nsec = (long)(advanced % 1000000000);
    struct test_pipe* pipe = &descriptors[fd];
    if (pipe->interrupted)
    {
        pipe->interrupted = 0;
        errno = EINTR;
        return -1;
    }
    if (read_error)
    {
        errno = read_error;
        return -1;
    }
    if (pipe->again)
    {
        errno = EAGAIN;
        return -1;
    }
    size_t count = pipe->size - pipe->offset;
    if (pipe->chunk && count > pipe->chunk)
    {
        count = pipe->chunk;
    }
    if (count > capacity)
    {
        count = capacity;
    }
    memcpy(out, pipe->bytes + pipe->offset, count);
    pipe->offset += count;
    return (ssize_t)count;
}

static pid_t fake_wait(pid_t pid, int* status, int flags)
{
    assert((pid == -1 || pid > 1) && flags == WNOHANG);
    ++waits;
    uint64_t advanced = (uint64_t)clock_value.tv_nsec + (uint64_t)wait_advance_ms * 1000000;
    clock_value.tv_sec += (time_t)(advanced / 1000000000);
    clock_value.tv_nsec = (long)(advanced % 1000000000);
    if (wait_repeated_error)
    {
        errno = wait_repeated_error;
        return -1;
    }
    if (wait_error)
    {
        int error = wait_error;
        wait_error = 0;
        errno = error;
        return -1;
    }
    if (pid > 1)
    {
        for (unsigned i = reap_begin; i < reap_end; ++i)
        {
            if (reap_queue[i].pid == pid)
            {
                *status = reap_queue[i].status;
                reap_queue[i] = reap_queue[reap_begin++];
                return pid;
            }
        }
        return 0;
    }
    if (reap_begin == reap_end)
    {
        if (wait_empty)
        {
            errno = ECHILD;
            return -1;
        }
        return 0;
    }
    if (finish_exec)
    {
        descriptors[3].again = 0;
        descriptors[3].interrupted = 1;
    }
    *status = reap_queue[reap_begin].status;
    return reap_queue[reap_begin++].pid;
}

static int fake_kill(pid_t pid, int number)
{
    assert(signals < sizeof(signal_calls) / sizeof(signal_calls[0]));
    signal_calls[signals].pid = pid;
    signal_calls[signals++].number = number;
    if (pid == 23 || pid == 24)
    {
        errno = pid == 23 ? ESRCH : EOPNOTSUPP;
        return -1;
    }
    if (signal_error)
    {
        errno = signal_error;
        return -1;
    }
    return 0;
}

#ifdef OK_NATIVE_CONSOLE_LEASE
static int gate_failure;

int ok_console_claim(pid_t pid)
{
    assert(pid == 9);
    if (gate_failure == EPIPE)
    {
        return 17;
    }
    errno = gate_failure;
    return -1;
}

int ok_console_revoke(uint32_t epoch)
{
    (void)epoch;
    abort();
}
#endif

static ssize_t fake_write(int fd, const void* in, size_t size)
{
    if (child_mode)
    {
        assert(fd == (high_ready ? high_ready - 2 : 4) && size <= sizeof(int) - child_error_size);
        trace_child('W');
        memcpy(child_error_bytes + child_error_size, in, size);
        child_error_size += size;
        return (ssize_t)size;
    }
#ifdef OK_NATIVE_CONSOLE_LEASE
    if (fd == 6)
    {
        assert(size == 5 && gate_failure == EPIPE);
        errno = EPIPE;
        return -1;
    }
#endif
    assert(fd == STDOUT_FILENO);
    ++event_write_calls;
    uint64_t advanced = (uint64_t)clock_value.tv_nsec + (uint64_t)write_advance_ms * 1000000;
    clock_value.tv_sec += (time_t)(advanced / 1000000000);
    clock_value.tv_nsec = (long)(advanced % 1000000000);
    if (write_error)
    {
        errno = write_error;
        return -1;
    }
    if (write_partial && size)
    {
        --size;
    }
    assert(size <= sizeof(events) - event_size - 1);
    memcpy(events + event_size, in, size);
    event_size += size;
    events[event_size] = 0;
    return (ssize_t)size;
}

static int fake_fcntl(int fd, int command, ...)
{
    if (command == F_DUPFD)
    {
        va_list arguments;
        va_start(arguments, command);
        assert(fd == high_ready && va_arg(arguments, int) == 3);
        va_end(arguments);
        relocated = 1;
        return 3;
    }
    assert((fd == 6 || fd == 3 || fd == high_ready) && command == F_SETFD);
    trace_child('F');
    return 0;
}

static int fake_setresgid(gid_t real, gid_t effective, gid_t saved)
{
    trace_child('G');
    if (identity_fault == 1)
    {
        errno = EACCES;
        return -1;
    }
    child_gids[0] = real;
    child_gids[1] = effective;
    child_gids[2] = saved;
    return 0;
}

static int fake_setresuid(uid_t real, uid_t effective, uid_t saved)
{
    trace_child('U');
    if (identity_fault == 2)
    {
        errno = EACCES;
        return -1;
    }
    child_uids[0] = real;
    child_uids[1] = effective;
    child_uids[2] = saved;
    return 0;
}

static int fake_getresgid(gid_t* real, gid_t* effective, gid_t* saved)
{
    trace_child('g');
    if (identity_fault == 3)
    {
        errno = EIO;
        return -1;
    }
    *real = child_gids[0] + (identity_mismatch == 1);
    *effective = child_gids[1] + (identity_mismatch == 2);
    *saved = child_gids[2] + (identity_mismatch == 3);
    return 0;
}

static int fake_getresuid(uid_t* real, uid_t* effective, uid_t* saved)
{
    trace_child('u');
    if (identity_fault == 4)
    {
        errno = EIO;
        return -1;
    }
    *real = child_uids[0] + (identity_mismatch == 4);
    *effective = child_uids[1] + (identity_mismatch == 5);
    *saved = child_uids[2] + (identity_mismatch == 6);
    return 0;
}

static const char* child_program = "/bin/oksh";

static int fake_execve(const char* path, char* const argv[], char* const environment[])
{
    if (high_ready)
    {
        assert(relocated && old_writer_closed && !strcmp(environment[6], "OK_SERVICE_READY_FD=3"));
    }
    trace_child('X');
    ++child_execs;
    assert(!strcmp(path, child_program) && !strcmp(argv[0], path) && !argv[1] && environment[0]);
    errno = ENOENT;
    return -1;
}

static _Noreturn void fake_exit(int status)
{
    trace_child('E');
    child_status = status;
    assert(child_error_size == sizeof(int));
    memcpy(&child_error, child_error_bytes, sizeof(int));
    longjmp(child_return, 1);
}

#define NS_HOSTED 1
static unsigned proc_opens, proc_batch;
static int proc_error, proc_full, proc_churn;
static unsigned rewinds;
static unsigned proc_advance_ms;
static const char* stopped_pid;

static int fake_open(const char* path, int flags, ...)
{
    if (!strcmp(path, "/proc"))
    {
        if (proc_full)
        {
            errno = ENFILE;
            return -1;
        }
        assert(flags == (O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        ++proc_opens;
        proc_batch = 0;
        return PROC_FD;
    }
    /* All process nodes may be pinned by open descriptors. */
    errno = ENOENT;
    return -1;
}

static off_t fake_lseek(int fd, off_t offset, int whence)
{
    assert(fd == PROC_FD && !offset && whence == SEEK_SET);
    ++rewinds;
    proc_batch = 0;
    return 0;
}

static ssize_t fake_getdents(int fd, void* bytes, size_t size)
{
    assert(fd == PROC_FD && size == 4096);
    if (proc_error && (!proc_churn || proc_batch))
    {
        if (proc_error == EIO)
        {
            errno = EIO;
            return -1;
        }
        memset(bytes, '9', 24);
        uint16_t length = proc_error == EINVAL ? 0 : 24;
        memcpy((char*)bytes + 16, &length, 2);
        return 24;
    }
    time_ms((unsigned)(clock_value.tv_sec * 1000 + clock_value.tv_nsec / 1000000 + proc_advance_ms));
    const char* first[] = {".", "..", "self", "0", "1", "-1", "2x", "4294967298", "22", "23", 0};
    const char* second[] = {"24", "25", stopped_pid, "1073741823", 0};
    char changing[3][16];
    const char* stream[] = {"self", changing[0], changing[1], changing[2], 0};
    if (proc_churn)
    {
        assert(proc_batch < (OK_SDK_MAX_PROCESSES + 2) / 3);
        for (unsigned i = 0; i < 3; ++i)
        {
            snprintf(changing[i], sizeof(changing[i]), "%u", 1 + proc_batch * 3 + i);
        }
    }
    else if (proc_batch == 2)
    {
        return 0;
    }
    const char** names = proc_churn ? stream : proc_batch ? second : first;
    ++proc_batch;
    size_t used = 0;
    for (; *names; ++names)
    {
        uint16_t length = (uint16_t)(20 + strlen(*names));
        assert(used + length <= size);
        char* entry = (char*)bytes + used;
        memcpy(entry + 16, &length, sizeof(length));
        strcpy(entry + 19, *names);
        used += length;
    }
    return (ssize_t)used;
}

#define open fake_open
#define lseek fake_lseek
#define getdents64 fake_getdents
#define nanosleep fake_sleep
#define clock_gettime fake_clock
#define pipe2 fake_pipe
#define fork fake_fork
#define close fake_close
#define read fake_read
#define poll fake_poll
#define waitpid fake_wait
#define write fake_write
#define kill fake_kill
#define fcntl fake_fcntl
#define setresgid fake_setresgid
#define setresuid fake_setresuid
#define getresgid fake_getresgid
#define getresuid fake_getresuid
#define execve fake_execve
#define _Exit fake_exit
#include "../apps/init/native_supervisor.c"
#undef open
#undef lseek
#undef getdents64
#undef nanosleep
#undef clock_gettime
#undef pipe2
#undef fork
#undef close
#undef read
#undef poll
#undef waitpid
#undef write
#undef kill
#undef fcntl
#undef setresgid
#undef setresuid
#undef getresgid
#undef getresuid
#undef execve
#undef _Exit

static struct service_manifest manifest;

static struct ns_runtime actor_config(const char* configuration)
{
    forks = pipes = closes = waits = reads = signals = event_write_calls = 0;
    pipe_error = fork_error = close_error = wait_error = read_error = clock_error = signal_error = 0;
    write_error = write_partial = 0;
    proc_opens = proc_batch = proc_error = proc_advance_ms = proc_full = proc_churn = rewinds = 0;
    stopped_pid = "26";
    high_ready = relocated = old_writer_closed = 0;
    next_pid = 9;
    next_fd = 3;
    reap_begin = reap_end = 0;
    wait_empty = wait_repeated_error = 0;
    poll_broken_fd = -1;
    poll_timeout = -2;
    poll_error = poll_result = polls = sleep_ms = poll_advance_ms = finish_exec = 0;
    wait_advance_ms = read_advance_ms = write_advance_ms = close_advance_ms = 0;
    event_size = 0;
    memset(events, 0, sizeof(events));
    memset(descriptors, 0, sizeof(descriptors));
    clock_value = (struct timespec){1, 0};
    child_mode = child_error = child_status = child_execs = identity_fault = identity_mismatch = 0;
    child_error_size = child_trace_size = 0;
    memset(child_trace, 0, sizeof(child_trace));
    memset(child_uids, 0, sizeof(child_uids));
    memset(child_gids, 0, sizeof(child_gids));
    assert(!sm_parse(&manifest, configuration, strlen(configuration)));
    struct ns_runtime runtime;
    assert(!ns_init(&runtime, &manifest));
    return runtime;
}

static struct ns_runtime actor(void)
{
    return actor_config("OK_SERVICE_MANIFEST 1\nservice console simple /bin/oksh -\n");
}

static void time_ms(unsigned value)
{
    clock_value = (struct timespec){value / 1000, (long)(value % 1000) * 1000000};
}

static void reap(int pid, int status)
{
    assert(reap_end < 16);
    reap_queue[reap_end].pid = pid;
    reap_queue[reap_end++].status = status;
}

static int launch_next(struct ns_runtime* runtime, unsigned index)
{
    struct sg_action action = sg_next(&runtime->graph, runtime->now);
    assert(action.kind == SG_LAUNCH && action.token.index == index);
    int result = ns_launch(runtime, action);
    if (!result && runtime->channels[index].ready_fd >= 0)
    {
        descriptors[runtime->channels[index].ready_fd].again = 1;
    }
    return result;
}

/* Retains the previous single-console channel, reap and error controls. */
static void channels_and_reaping(void)
{
    struct ns_runtime runtime = actor();
    assert(!launch_next(&runtime, 0) && forks == 1 && closes == 1 && runtime.channels[0].exec_fd == 3);
    reap(9, 127 << 8);
    assert(!ns_collect(&runtime));
    assert(strstr(events, "event=reap service=console pid=9 generation=1") && !strstr(events, "simple-ready"));
    assert(runtime.graph.services[0].pid == 0 && runtime.graph.services[0].next_ms == 1050 && closes == 2);
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    int error = ENOENT;
    memcpy(descriptors[3].bytes, &error, sizeof(error));
    descriptors[3].size = sizeof(error);
    descriptors[3].chunk = 1;
    descriptors[3].interrupted = 1;
    reap(9, 127 << 8);
    assert(!ns_collect(&runtime));
    assert(runtime.channels[0].exec.state == NS_EXEC_ERROR && runtime.channels[0].exec.error == ENOENT);
    assert(!strstr(events, "simple-ready") && strstr(events, "errno=2 status=127") && closes == 2 && reads >= 6);
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    descriptors[3].size = 1;
    reap(9, 127 << 8);
    assert(
        ns_collect(&runtime) < 0 && errno == EIO && !strstr(events, "simple-ready") && !strstr(events, "event=reap")
    );
    assert(waits == 0 && runtime.graph.services[0].pid == 9);
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    descriptors[3].size = sizeof(int) + 1;
    assert(ns_collect(&runtime) < 0 && errno == EIO && !strstr(events, "simple-ready"));
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    descriptors[3].again = 1;
    assert(!ns_collect(&runtime) && !runtime.channels[0].ready && runtime.channels[0].exec_fd == 3);
    descriptors[3].again = 0;
    assert(!ns_collect(&runtime) && runtime.channels[0].ready && closes == 2);
    assert(strstr(events, "\nNATIVE_PID1 scope=hardware profile=direct-child-v1 event=simple-ready"));
    assert(!ns_collect(&runtime) && closes == 2);
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    wait_error = EIO;
    assert(ns_collect(&runtime) < 0 && errno == EIO && !strstr(events, "simple-ready"));
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    wait_error = ECHILD;
    assert(ns_collect(&runtime) < 0 && !strstr(events, "simple-ready"));
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    read_error = EBADF;
    assert(ns_collect(&runtime) < 0 && errno == EBADF && waits == 0 && !strstr(events, "simple-ready"));
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    wait_error = EINTR;
    assert(!ns_collect(&runtime) && runtime.channels[0].ready && waits == 2);
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    reap(10, 0);
    assert(!ns_collect(&runtime) && runtime.graph.other_exits == 1 && runtime.graph.services[0].pid == 9);
}

static void launch_failures(void)
{
    struct ns_runtime runtime = actor();
    pipe_error = EMFILE;
    assert(!launch_next(&runtime, 0) && !forks && !closes && !runtime.graph.services[0].launches);
    assert(
        runtime.graph.services[0].next_ms == 1050 && strstr(events, "event=launch-failed") && strstr(events, "errno=24")
    );
    runtime = actor();
    fork_error = EAGAIN;
    assert(!launch_next(&runtime, 0) && forks == 1 && closes == 2 && !runtime.graph.services[0].pid);
    assert(runtime.graph.services[0].next_ms == 1050 && strstr(events, "errno=11"));
    runtime = actor();
    close_error = EIO;
    assert(launch_next(&runtime, 0) < 0 && runtime.graph.services[0].pid == 9);
    assert(sg_next(&runtime.graph, UINT64_MAX).kind != SG_LAUNCH && forks == 1);
    runtime = actor();
    clock_error = EIO;
    assert(launch_next(&runtime, 0) < 0 && runtime.graph.services[0].pid == 9);
    runtime = actor();
    write_partial = 1;
    assert(launch_next(&runtime, 0) < 0 && errno == EIO && runtime.graph.services[0].pid == 9);
    runtime = actor();
    write_error = EPIPE;
    assert(launch_next(&runtime, 0) < 0 && errno == EPIPE && runtime.graph.services[0].pid == 9);
    runtime = actor();
    runtime.graph.services[0].launches = runtime.graph.services[0].generation = ~0u;
    assert(!ns_step(&runtime) && forks == 1 && runtime.graph.services[0].launches == (uint64_t)UINT32_MAX + 1);
    runtime = actor();
    runtime.graph.services[0].generation = UINT64_MAX;
    assert(ns_step(&runtime) < 0 && !pipes && !forks);
    runtime = actor();
    assert(!launch_next(&runtime, 0));
    runtime.graph.other_exits = ~0u;
    reap(20, 0);
    assert(!ns_collect(&runtime) && runtime.graph.other_exits == ~0u && runtime.channels[0].ready);
    assert(strstr(events, "event=other-child service=none pid=20"));
}

/* This intercepts the actual child branch. It never changes hosted credentials. */
static void child_identity_case(
    const char* configuration,
    int fault,
    int mismatch,
    const char* trace,
    int error,
    unsigned execs
)
{
    struct ns_runtime runtime = actor_config(configuration);
    identity_fault = fault;
    identity_mismatch = mismatch;
    child_mode = 1;
    if (!setjmp(child_return))
    {
        (void)launch_next(&runtime, 0);
        assert(!"fork child returned without exit");
    }
    child_mode = 0;
    assert(child_status == 127 && child_error == error && child_execs == (int)execs);
    assert(!strcmp(child_trace, trace));
}

static void high_ready_writer(int writer)
{
    struct ns_runtime runtime = actor_config("OK_SERVICE_MANIFEST 1\nservice delayed notify /bin/oksh -\n");
    high_ready = writer;
    next_fd = writer - 3;
    child_mode = 1;
    if (!setjmp(child_return))
    {
        (void)launch_next(&runtime, 0);
        assert(!"fork child returned without exit");
    }
    child_mode = 0;
    assert(child_execs == 1 && child_error == ENOENT);
}

static void permanent_child_identities(void)
{
    static const char selected[] = "OK_SERVICE_MANIFEST 2\nservice console notify /bin/oksh - 1001 2002\n";
    child_identity_case(selected, 0, 0, "CCFGUguXWE", ENOENT, 1);
    for (unsigned i = 0; i < 3; ++i)
    {
        assert(child_uids[i] == 1001 && child_gids[i] == 2002);
    }
    static const char* traces[] = {"", "CCFGWE", "CCFGUWE", "CCFGUgWE", "CCFGUguWE"};
    for (int fault = 1; fault <= 4; ++fault)
    {
        child_identity_case(selected, fault, 0, traces[fault], fault < 3 ? EACCES : EIO, 0);
    }
    for (int mismatch = 1; mismatch <= 6; ++mismatch)
    {
        child_identity_case(selected, 0, mismatch, "CCFGUguWE", EPERM, 0);
    }
    child_identity_case("OK_SERVICE_MANIFEST 1\nservice console notify /bin/oksh -\n", 0, 0, "CCFGUguXWE", ENOENT, 1);
    for (unsigned i = 0; i < 3; ++i)
    {
        assert(!child_uids[i] && !child_gids[i]);
    }
}

/* Built twice by native-init-model-test: the login PID1's fallback (with
 * OK_NATIVE_CONSOLE_LOGIN, init-login.elf) must exec getty as root, never the
 * maintenance root shell. */
static void missing_configuration_fallback(void)
{
    struct ns_runtime runtime = actor_config("OK_SERVICE_MANIFEST 1\nservice other simple /bin/hello -\n");
    assert(!ns_manifest_fallback(&manifest) && manifest.count == 1);
    assert(!strcmp(manifest.records[0].name, "console") && manifest.records[0].mode == SG_SIMPLE);
    assert(!ns_init(&runtime, &manifest));
#ifdef OK_NATIVE_CONSOLE_LOGIN
    child_program = "/bin/getty";
    assert(!strstr(ns_fallback, "oksh"));
#else
    assert(!strstr(ns_fallback, "getty") && !strstr(ns_fallback, "login"));
#endif
    child_mode = 1;
    if (!setjmp(child_return))
    {
        (void)launch_next(&runtime, 0);
        assert(!"fork child returned without exit");
    }
    child_mode = 0;
    child_program = "/bin/oksh";
    assert(child_status == 127 && child_error == ENOENT && child_execs == 1 && !strcmp(child_trace, "CGUguXWE"));
    for (unsigned i = 0; i < 3; ++i)
    {
        assert(!child_uids[i] && !child_gids[i]);
    }
}

static const char graph_configuration[] =
    "OK_SERVICE_MANIFEST 1\n"
    "service setup oneshot /bin/setup -\nservice provider notify /bin/provider setup\n"
    "service dependent simple /bin/dependent provider\n";

static struct ns_runtime live_graph(void)
{
    struct ns_runtime runtime = actor_config(graph_configuration);
    assert(!launch_next(&runtime, 0) && sg_next(&runtime.graph, runtime.now).kind == SG_NONE);
    reap(9, 0);
    assert(!ns_collect(&runtime) && runtime.graph.services[0].phase == SG_READY);
    assert(strstr(events, "event=oneshot-ready service=setup pid=9 generation=1"));
    assert(!launch_next(&runtime, 1));
    assert(!ns_collect(&runtime));
    assert(runtime.graph.services[1].phase == SG_STARTING && sg_next(&runtime.graph, runtime.now).kind == SG_NONE);
    int fd = runtime.channels[1].ready_fd;
    descriptors[fd].bytes[0] = 'R';
    descriptors[fd].size = 1;
    descriptors[fd].again = 0;
    assert(!ns_collect(&runtime) && runtime.graph.services[1].phase == SG_READY);
    assert(!launch_next(&runtime, 2) && !ns_collect(&runtime));
    assert(runtime.graph.services[2].phase == SG_READY && forks == 3);
    return runtime;
}

static void dependencies_and_restarts(void)
{
    struct ns_runtime runtime = live_graph();
    reap(10, 42 << 8);
    assert(!ns_step(&runtime));
    assert(runtime.graph.services[1].phase == SG_WAIT && runtime.graph.services[2].phase == SG_RETIRING);
    assert(signals == 1 && signal_calls[0].pid == 11 && signal_calls[0].number == SIGTERM);
    struct ns_wait wait;
    ns_prepare_wait(&runtime, &wait);
    assert(wait.timed && wait.deadline == 1000 + PID1_STOP_TERM_MS);
    reap(11, SIGTERM);
    assert(!ns_step(&runtime) && runtime.graph.services[2].pid == 0);
    time_ms(1050);
    assert(!ns_now(&runtime) && !launch_next(&runtime, 1));
    assert(runtime.graph.services[1].generation == 2 && runtime.graph.services[2].generation == 1);
    assert(!ns_collect(&runtime) && sg_next(&runtime.graph, runtime.now).kind == SG_NONE);
    int fd = runtime.channels[1].ready_fd;
    descriptors[fd].bytes[0] = 'R';
    descriptors[fd].size = 1;
    descriptors[fd].again = 0;
    assert(!ns_collect(&runtime) && !launch_next(&runtime, 2));
    assert(runtime.graph.services[2].generation == 2);
    runtime = live_graph();
    reap(10, 42 << 8);
    assert(!ns_step(&runtime));
    time_ms(2500);
    assert(!ns_step(&runtime));
    assert(signals >= 2 && signal_calls[1].pid == 11 && signal_calls[1].number == SIGKILL);
    time_ms(3000);
    assert(!ns_step(&runtime) && !runtime.graph.failed && signals == 3 && signal_calls[2].number == SIGKILL);
    assert(runtime.graph.services[2].pid == 11 && runtime.graph.services[2].phase == SG_RETIRING);
    time_ms(3499);
    assert(!ns_step(&runtime) && signals == 3);
    reap(11, SIGKILL);
    assert(!ns_step(&runtime) && runtime.graph.services[2].phase == SG_WAIT);
    runtime = live_graph();
    reap(10, 42 << 8);
    signal_error = EIO;
    assert(ns_step(&runtime) < 0 && runtime.graph.services[2].pid == 11 && !runtime.graph.services[2].term_sent);
}

static void signal_pressure(void)
{
    const int errors[] = {EOPNOTSUPP, EAGAIN, ENOMEM, EINTR};
    for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i)
    {
        struct ns_runtime runtime = live_graph();
        reap(10, 42 << 8);
        signal_error = errors[i];
        assert(!ns_step(&runtime) && signals == 1 && runtime.graph.services[2].term_sent);
        assert(runtime.graph.services[2].pid == 11 && !runtime.graph.failed);
        time_ms(2500);
        assert(!ns_step(&runtime) && signals == 2 && runtime.graph.services[2].kill_sent);
        signal_error = 0;
        time_ms(3000);
        assert(!ns_step(&runtime) && signals == 3 && signal_calls[2].number == SIGKILL);
        reap(11, SIGKILL);
        assert(!ns_step(&runtime) && runtime.graph.services[2].phase == SG_WAIT);
    }
}

static void withheld_seat(void)
{
    for (int grant = 0; grant < 2; grant++)
    {
        struct ns_runtime runtime = actor_config(
            "OK_SERVICE_MANIFEST 1\nservice compositor notify /bin/compositor -\nservice gui simple /bin/gui "
            "compositor\n"
        );
        assert(!launch_next(&runtime, 0) && !ns_collect(&runtime));
        struct test_pipe* p = &descriptors[runtime.channels[0].ready_fd];
        for (unsigned t = 6000; t <= 61000; t += 5000)
        {
            time_ms(t);
            *p = (struct test_pipe){.bytes = {'W'}, .size = 1};
            assert(!ns_collect(&runtime) && runtime.graph.services[0].phase == SG_STARTING);
            assert(sg_next(&runtime.graph, runtime.now).kind == SG_NONE);
            struct ns_wait wait;
            ns_prepare_wait(&runtime, &wait);
            assert(wait.timed && wait.deadline == t + SG_READY_MS);
        }
        if (grant)
        {
            *p = (struct test_pipe){.bytes = {'W', 'R'}, .size = 2};
            assert(!ns_collect(&runtime) && runtime.graph.services[0].phase == SG_READY);
            assert(!launch_next(&runtime, 1));
        }
        else
        {
            p->again = 1;
            time_ms(61000 + SG_READY_MS);
            assert(!ns_step(&runtime) && signals == 1);
        }
    }
}

static void late_ready(unsigned read_ms)
{
    struct ns_runtime runtime = actor_config("OK_SERVICE_MANIFEST 1\nservice delayed notify /bin/notify -\n");
    assert(!launch_next(&runtime, 0) && !ns_collect(&runtime));
    struct test_pipe* p = &descriptors[runtime.channels[0].ready_fd];
    *p = (struct test_pipe){.bytes = {'R'}, .size = 1};
    time_ms(1000 + SG_READY_MS - read_ms);
    read_advance_ms = read_ms;
    assert(!ns_drain_ready(&runtime, 0));
    assert(runtime.graph.services[0].phase == SG_RETIRING && !runtime.channels[0].notified);
    assert(!ns_step(&runtime) && signals == 1);
}

static void independent_failure_and_notify(void)
{
    struct ns_runtime runtime = actor_config(
        "OK_SERVICE_MANIFEST 1\n"
        "service missing simple /missing -\nservice console simple /bin/oksh -\n"
    );
    assert(!launch_next(&runtime, 0) && !launch_next(&runtime, 1));
    int error = ENOENT;
    memcpy(descriptors[3].bytes, &error, sizeof(error));
    descriptors[3].size = sizeof(error);
    reap(9, 127 << 8);
    assert(!ns_collect(&runtime));
    assert(runtime.graph.services[0].phase == SG_WAIT && runtime.graph.services[1].phase == SG_READY);
    assert(strstr(events, "event=exec-failed service=missing") && strstr(events, "event=simple-ready service=console"));
    runtime = actor_config("OK_SERVICE_MANIFEST 1\nservice delayed notify /bin/notify -\n");
    assert(!launch_next(&runtime, 0));
    descriptors[runtime.channels[0].ready_fd].again = 0;
    assert(!ns_step(&runtime) && runtime.graph.services[0].phase == SG_RETIRING && signals == 1);
    assert(!strstr(events, "notify-ready") && strstr(events, "notify-failed"));
    runtime = actor_config("OK_SERVICE_MANIFEST 1\nservice delayed notify /bin/notify -\n");
    assert(!launch_next(&runtime, 0));
    descriptors[3].again = 1;
    time_ms(1000 + SG_READY_MS);
    assert(!ns_step(&runtime) && signals == 1);
    descriptors[3].again = 0;
    reap(9, SIGTERM);
    assert(!ns_collect(&runtime) && !runtime.graph.services[0].pid && !strstr(events, "notify-ready"));
}

static void exit_during_notify(unsigned adopted)
{
    struct ns_runtime runtime = actor_config(
        "OK_SERVICE_MANIFEST 1\nservice provider notify /bin/provider -\nservice client simple /bin/client provider\n"
    );
    assert(!launch_next(&runtime, 0) && !ns_collect(&runtime));
    for (unsigned i = 0; i < adopted; ++i)
    {
        reap(20 + i, 0);
    }
    exit_on_read = runtime.channels[0].ready_fd;
    descriptors[exit_on_read] = (struct test_pipe){.bytes = {'R'}, .size = 1};
    assert(!ns_step(&runtime));
    assert(forks == 1 && !strstr(events, "notify-ready"));
    assert(!runtime.graph.services[0].pid && runtime.graph.other_exits == adopted);
}

static void readiness_at_deadline(int interrupted)
{
    struct ns_runtime runtime = actor_config("OK_SERVICE_MANIFEST 1\nservice delayed notify /bin/notify -\n");
    assert(!launch_next(&runtime, 0) && !ns_collect(&runtime));
    int fd = runtime.channels[0].ready_fd;
    descriptors[fd] = (struct test_pipe){.bytes = {'R'}, .size = 1, .interrupted = interrupted};
    time_ms(1000 + SG_READY_MS - 1);
    read_advance_ms = 1;
    assert(!ns_step(&runtime) && !runtime.graph.failed && !runtime.channels[0].notified && descriptors[fd].offset == 1);
    assert(runtime.graph.services[0].phase == SG_RETIRING && signals == 1 && signal_calls[0].number == SIGTERM);
    assert(!strstr(events, "notify-ready") && !strstr(events, "notify-failed"));
    reap(9, SIGTERM);
    assert(!ns_step(&runtime) && runtime.graph.services[0].phase == SG_WAIT);
    time_ms((unsigned)runtime.graph.services[0].next_ms);
    assert(!ns_step(&runtime) && runtime.graph.services[0].generation == 2);
}

static void event_waits(void)
{
    struct ns_runtime runtime = actor();
    struct ns_wait wait;
    assert(!ns_step(&runtime) && !ns_step(&runtime));
    ns_prepare_wait(&runtime, &wait);
    assert(wait.count == 1 && !wait.timed && wait.fds[0].fd == CHILD_FD);
    poll_error = ENOMEM;
    assert(!ns_wait_events(&runtime) && sleep_ms == PID1_BACKOFF_BASE_MS && poll_timeout == -1);
    poll_error = 0;
    /* The exit happens after the last empty WNOHANG and before poll. */
    reap(9, 42 << 8);
    unsigned before = waits;
    poll_result = 1;
    assert(!ns_wait_events(&runtime) && waits == before && polls == 2 && forks == 1 && poll_timeout == -1);
    wait_empty = 1;
    assert(!ns_step(&runtime) && strstr(events, "event=reap service=console pid=9 generation=1"));
    assert(strstr(events, "status=42") && !runtime.graph.other_exits);
    time_ms(1020);
    poll_error = EINTR;
    assert(!ns_wait_events(&runtime) && poll_timeout == 30);
    time_ms(1049);
    assert(!ns_step(&runtime) && !ns_wait_events(&runtime) && poll_timeout == 1);
    time_ms(1050);
    assert(!ns_step(&runtime) && runtime.graph.services[0].generation == 2);

    runtime = actor_config(graph_configuration);
    assert(!ns_step(&runtime));
    ns_prepare_wait(&runtime, &wait);
    assert(wait.count == 2 && wait.fds[0].fd == 3 && wait.deadline == 1000 + SG_READY_MS);
    poll_result = 1;
    assert(!ns_wait_events(&runtime) && polls == 1 && poll_timeout == SG_READY_MS && forks == 1);
    reap(9, 0);
    assert(!ns_wait_events(&runtime) && polls == 2 && !signals && forks == 1);
    assert(!ns_step(&runtime) && !runtime.graph.other_exits && runtime.graph.services[0].phase == SG_READY);
    ns_prepare_wait(&runtime, &wait);
    assert(wait.count == 3 && wait.fds[0].fd == 5 && wait.fds[1].fd == 7);
    poll_error = ENOMEM;
    assert(!ns_wait_events(&runtime) && sleep_ms == PID1_BACKOFF_BASE_MS && polls == 3);
    time_ms(1000 + SG_READY_MS - 3);
    poll_advance_ms = 1;
    assert(!ns_wait_events(&runtime) && poll_timeout == 3 && sleep_ms == 2);
    poll_error = EAGAIN;
    sleep_ms = 0;
    poll_advance_ms = 2;
    assert(!ns_wait_events(&runtime) && poll_timeout == 2 && !sleep_ms);
    assert(!ns_step(&runtime) && signals == 1 && signal_calls[0].number == SIGTERM);
    poll_error = 0;
    assert(!ns_wait_events(&runtime) && poll_timeout == PID1_STOP_TERM_MS);
    poll_error = EIO;
    assert(ns_wait_events(&runtime) < 0 && errno == EIO);

    runtime = live_graph();
    sg_shutdown(&runtime.graph, runtime.now);
    assert(!ns_step(&runtime));
    ns_prepare_wait(&runtime, &wait);
    assert(wait.timed && wait.deadline == 2500 && wait.count == 1);
    time_ms(2500);
    assert(!ns_step(&runtime));
    ns_prepare_wait(&runtime, &wait);
    assert(wait.timed && wait.deadline == 3000);
    assert(poll_until(-1, 1, UINT64_MAX) == INT32_MAX && poll_until(10, 2, 1) == 0);
}

static void reap_time_precedes_exec_cleanup(void)
{
    struct ns_runtime runtime = actor();
    assert(!launch_next(&runtime, 0));
    descriptors[3].again = 1;
    sg_shutdown(&runtime.graph, runtime.now);
    assert(!ns_step(&runtime));
    time_ms(2500);
    assert(!ns_step(&runtime) && runtime.graph.services[0].kill_sent);
    /* First read returns EAGAIN at 2999. The final drain crosses 3000. */
    time_ms(2997);
    read_advance_ms = 2;
    finish_exec = 1;
    reap(9, SIGKILL);
    assert(!ns_step(&runtime) && runtime.now > 3000 && sg_stopped(&runtime.graph) && !runtime.graph.failed);
    assert(strstr(events, "event=reap service=console pid=9 generation=1 time_ms=2999"));

    runtime = actor();
    assert(!launch_next(&runtime, 0));
    runtime.graph.services[0].failures = 1;
    descriptors[3].again = 1;
    int error = ENOENT;
    memcpy(descriptors[3].bytes, &error, sizeof(error));
    descriptors[3].size = sizeof(error);
    time_ms(1000 + PID1_STABLE_MS - 3);
    read_advance_ms = 2;
    finish_exec = 1;
    reap(9, 127 << 8);
    assert(!ns_collect(&runtime) && runtime.graph.services[0].failures == 2);
    assert(strstr(events, "event=exec-failed service=console pid=9 generation=1 time_ms=5999"));
    assert(runtime.graph.services[0].next_ms == 1000 + PID1_STABLE_MS - 1 + 2 * PID1_BACKOFF_BASE_MS);

    runtime = actor_config(graph_configuration);
    assert(!launch_next(&runtime, 0));
    descriptors[3].again = 1;
    time_ms(1000 + SG_READY_MS - 3);
    read_advance_ms = 2;
    finish_exec = 1;
    reap(9, 0);
    assert(!ns_collect(&runtime) && runtime.graph.services[0].phase == SG_READY);
}

static void pure_boundaries(void)
{
    char digits[21];
    ns_decimal(digits, UINT64_MAX);
    assert(!strcmp(digits, "18446744073709551615"));
    ns_decimal(digits, 0);
    assert(!strcmp(digits, "0"));
    uint64_t value;
    assert(ns_clock_value(-1, 0, &value) < 0 && ns_clock_value(0, -1, &value) < 0);
    assert(ns_clock_value(0, 1000000000, &value) < 0);
    uint64_t last = UINT64_MAX / 1000, fraction = UINT64_MAX % 1000;
    assert(!ns_clock_value((int64_t)last, (int64_t)fraction * 1000000, &value) && value == UINT64_MAX);
    assert(ns_clock_value((int64_t)last, (int64_t)(fraction + 1) * 1000000, &value) < 0);
    struct ns_runtime runtime = actor();
    clock_value.tv_sec = 0;
    assert(ns_now(&runtime) < 0 && errno == EOVERFLOW && runtime.now == 1000);
    static const char* vectors[] = {
        "OK_SERVICE_MANIFEST 1\nservice console simple /bin/oksh -\n",
        "OK_SERVICE_MANIFEST 1\nservice console notify /bin/oksh -\n",
        "OK_SERVICE_MANIFEST 1\nservice console oneshot /bin/oksh -\n",
        "OK_SERVICE_MANIFEST 1\nservice first simple /bin/hello -\nservice second simple /bin/oksh first\n"
    };
    for (unsigned i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i)
    {
        assert(!sm_parse(&manifest, vectors[i], strlen(vectors[i])));
        assert(ns_manifest_supported(&manifest));
    }
    manifest.records[0].dependencies = 1;
    assert(!ns_manifest_supported(&manifest));
    assert(!ns_manifest_supported(0));
    for (int error = -1; error <= 4096; error += 4097)
    {
        struct ns_exec_channel channel = {0};
        ns_channel_bytes(&channel, (unsigned char*)&error, sizeof(error));
        ns_channel_eof(&channel);
        assert(channel.state == NS_EXEC_BROKEN);
    }
}

int main(void)
{
    readiness_at_deadline(0);
    readiness_at_deadline(1);
    event_waits();
    reap_time_precedes_exec_cleanup();
    channels_and_reaping();
    launch_failures();
    pure_boundaries();
    signal_pressure();
    dependencies_and_restarts();
    withheld_seat();
    late_ready(0);
    late_ready(1);
    independent_failure_and_notify();
    exit_during_notify(0);
    exit_during_notify(8);
    high_ready_writer(32);
    high_ready_writer(40);
    permanent_child_identities();
    missing_configuration_fallback();
#ifdef OK_NATIVE_CONSOLE_LOGIN
    puts("NATIVE_PID1_MODEL_FALLBACK console=/bin/getty uid=0 gid=0");
#else
    puts("NATIVE_PID1_MODEL_FALLBACK console=/bin/oksh");
#endif
    puts(
        "NATIVE_PID1_MODEL_PASS protocol=bounded readiness=reap-checked launch=owned restart=bounded graph=shared "
        "dependency=retired"
    );
    return 0;
}
