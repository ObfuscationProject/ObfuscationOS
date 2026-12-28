"""Hosted syscall models for the native and cumulative musl acceptance paths."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class AcceptanceProbeTests(unittest.TestCase):
    def run_model(self, source):
        with tempfile.TemporaryDirectory() as directory:
            program = Path(directory) / 'check'
            subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                            # The cumulative probe deliberately passes bad pointers to libc.
                            '-U_FORTIFY_SOURCE', '-Wno-nonnull',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            '-I', str(ROOT), '-x', 'c', '-', '-o', str(program)],
                           input=source, text=True, check=True)
            subprocess.run([str(program)], timeout=10, check=True)

    def test_pipe_capacity(self):
        self.run_model(r'''
#include <assert.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

static size_t limit, used, attempts;
static ssize_t put(int fd, const void *data, size_t count)
{
    assert(fd == 4 && count <= 4096 && ++attempts < 100);
    assert(((const char*)data)[0] == 'p');
    if (used + count > limit)
    {
        errno = EAGAIN;
        return -1;
    }
    used += count;
    return count;
}
static ssize_t take(int fd, void *data, size_t count)
{
    assert(fd == 3 && count <= 4096 && count <= used);
    used -= count;
    memset(data, 'p', count);
    return count;
}
#define write put
#define read take
#include "apps/lib/pipe_probe.h"
int main(void)
{
    char bytes[4096];
    memset(bytes, 'p', sizeof(bytes));
    for (limit = 4096; limit <= 65536; limit *= 2)
    {
        attempts = 0;
        size_t capacity = probe_fill_pipe(4, bytes);
        assert(capacity == limit && used == limit && errno == EAGAIN);
        assert(!probe_drain_pipe(3, bytes, capacity) && !used);
    }
    limit = 1024 * 1024;
    attempts = 0;
    assert(!probe_fill_pipe(4, bytes));
}
''')

    def test_broken_pipe_restores_disposition(self):
        self.run_model(r'''
#define main guest_main
#define OK_SDK_MAX_PROCESSES 64
#define OK_SDK_MAX_PROCESS_FDS 64
#include "tests/musl/fds.c"
#undef main
#include <assert.h>

int main(void)
{
    int fd[2];
    struct sigaction action = {.sa_handler = SIG_DFL};
    sigset_t mask;
    assert(!sigemptyset(&mask) && !sigprocmask(SIG_SETMASK, &mask, 0));
    assert(!sigaction(SIGPIPE, &action, 0));
    assert(!pipe(fd) && !close(fd[0]));
    assert(!broken_pipe_errno(fd[1]));
    assert(!sigaction(SIGPIPE, 0, &action) && action.sa_handler == SIG_DFL);
    assert(!close(fd[1]));
}
''')

    def test_masked_poll_and_select(self):
        self.run_model(r'''
#define main guest_main
#define OK_SDK_MAX_PROCESSES 64
#define OK_SDK_MAX_PROCESS_FDS 64
#include "tests/musl/fds.c"
#undef main
#include <assert.h>
#include <sys/resource.h>

int main(void)
{
    struct rlimit limit = {64, 64};
    assert(!setrlimit(RLIMIT_NOFILE, &limit));
    int fd = open("/dev/null", O_RDWR);
    assert(fd >= 0 && fd < 31);
    assert(!raw_poll_checks(RAW_PPOLL, sizeof(long) == 8));
    assert(!raw_pselect_checks(RAW_PSELECT, sizeof(long) == 8, fd));
    assert(!close(fd));
}
''')

    def test_global_pipe_pressure_releases_holders(self):
        self.run_model(r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

/* Allocations are serialized by each holder's report. */
static int limit, error;
static struct {
    pid_t owner[128];
    int used, exhausted;
} *pool;

static void release(pid_t pid)
{
    for (int i = 0; i < limit; ++i)
    {
        if (pool->owner[i] == pid)
        {
            pool->owner[i] = 0;
            --pool->used;
        }
    }
}

static int limited_pipe(int pair[2])
{
    if (limit && pool->used == limit)
    {
        pool->exhausted = 1;
        errno = error;
        return -1;
    }
    int result = pipe(pair);
    if (!result && limit)
    {
        assert(pool->used < limit);
        pool->owner[pool->used++] = getpid();
    }
    return result;
}

#include <sys/wait.h>

static int retries, bad_status;
static pid_t waiting;
static pid_t pressure_waitpid(pid_t pid, int* status, int flags)
{
    if (!waiting)
    {
        waiting = pid;
        retries = 0;
    }
    assert(pid == waiting);
    if (retries++ == 0)
    {
        errno = EINTR;
        return -1;
    }
    if (retries == 2)
    {
        errno = ENOMEM;
        return -1;
    }
    assert(flags == WNOHANG);
    if (retries == 3)
        return 0;
    pid_t done = waitpid(pid, status, flags);
    if (done == pid)
    {
        release(pid);
        if (bad_status && !--bad_status)
            *status = 0;
        waiting = 0;
    }
    return done;
}
#define waitpid pressure_waitpid
static long limited_syscall(long number, ...);
#define main guest_main
#define OK_SDK_MAX_PROCESSES 64
#define OK_SDK_MAX_PROCESS_FDS 32
#define pipe limited_pipe
#define syscall limited_syscall
#include "tests/musl/fds.c"
#undef main
#undef pipe
#undef syscall
#undef waitpid

static long limited_syscall(long number, ...)
{
    if (limit == 0)
        return syscall(number, (void*)-1, 0);
    assert(number == SYS_pipe2 && pool->used == limit);
    errno = ENFILE;
    return -1;
}

int main(void)
{
    struct rlimit table = {32, 32};
    assert(!setrlimit(RLIMIT_NOFILE, &table));
    pool = mmap(0, sizeof(*pool), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    assert(pool != MAP_FAILED);
    assert(!local_pipe_pressure());
    for (limit = 96; limit <= 128; limit += 32)
    {
        for (int pass = 0; pass < 3; ++pass)
        {
            pool->exhausted = 0;
            error = pass == 1 ? ENOMEM : ENFILE;
            bad_status = pass == 2 ? 2 : 0;
            assert(global_pipe_pressure() == (pass == 2 ? 249 : pass ? 246 : 0));
            assert(!bad_status);
            assert(pool->exhausted);
            assert(!waiting && waitpid(-1, 0, WNOHANG) == -1 && errno == ECHILD);
            /* Gate and report ends are gone once the last holder is collected. */
            for (int fd = 3; fd < 32; ++fd)
                assert(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
            release(getpid());
            assert(!pool->used);
            int pair[2];
            assert(!limited_pipe(pair) && pair[0] == 3 && pair[1] == 4);
            assert(pool->used == 1 && !close(pair[0]) && !close(pair[1]));
            release(getpid());
            assert(!pool->used);
        }
    }
}
''')

    def test_heap_pressure_requires_limit_enforcement(self):
        self.run_model(r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

static int fault, allocations;
static struct rlimit reported = {RLIM_INFINITY, RLIM_INFINITY};

static int model_get(int resource, struct rlimit *out)
{
    assert(resource == RLIMIT_AS);
    *out = reported;
    return 0;
}

static int model_set(int resource, const struct rlimit *value)
{
    assert(resource == RLIMIT_AS);
    if (fault != 1)
        reported = *value;
    return 0;
}

static void *model_alloc(size_t size)
{
    if (++allocations == 4)
    {
        errno = ENOMEM;
        return NULL;
    }
    return malloc(size);
}

static inline void *model_map(void *base, size_t size, int prot, int flags, int fd, off_t offset)
{
    if (fault == 3 || (fault != 2 && reported.rlim_cur != RLIM_INFINITY))
    {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return mmap(base, size, prot, flags, fd, offset);
}

#define REQUIRE(check, code) do { if (!(check)) return code; } while (0)
#define failure(code, n) (code)
#define malloc model_alloc
#define getrlimit model_get
#define setrlimit model_set
#define mmap model_map
#include "tests/musl/heap_pressure.h"
int main(void)
{
    /* Refuse a no-op, a reported but unenforced quota and unrelated exhaustion. */
    for (fault = 0; fault <= 3; ++fault)
        assert(heap_pressure() == (fault ? 82 : 0));
}
''')

    def test_heap_pressure_before_descriptor_checks(self):
        for probe in ('fds', 'paths', 'process', 'bootstrap'):
            with self.subTest(probe=probe):
                self.run_model(r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdarg.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

/* Guest brk boundaries, real host allocation, limits, fork and wait. */
static long model_syscall(long number, ...)
{
    static unsigned char heap[8193];
    static int calls;
    assert(number == SYS_brk);
    unsigned long base = (unsigned long)heap;
    if (!(calls++ % 6))
    {
        for (size_t i = 0; i < sizeof(heap); ++i)
            heap[i] = 0;
        return base;
    }
    va_list args;
    va_start(args, number);
    unsigned long target = va_arg(args, unsigned long);
    va_end(args);
    return target - base <= sizeof(heap) ? target : base;
}
#define main guest_main
#define OK_SDK_MAX_PROCESSES 64
#define OK_SDK_MAX_PROCESS_FDS 64
#define syscall model_syscall
#include "tests/musl/PROBE.c"
#undef syscall
#undef main
int main(void)
{
    struct rlimit saved, after;
    assert(!getrlimit(RLIMIT_AS, &saved));
    for (int i = 0; i < 2; ++i)
    {
        assert(!musl_heap_tests());
        assert(!getrlimit(RLIMIT_AS, &after) && saved.rlim_cur == after.rlim_cur &&
               saved.rlim_max == after.rlim_max);
        assert(waitpid(-1, 0, WNOHANG) == -1 && errno == ECHILD);
        int pair[2];
        assert(!pipe(pair) && pair[0] == 3 && pair[1] == 4);
        assert(!close(pair[0]) && !close(pair[1]));
    }
}
'''.replace('PROBE.c', probe + '.c'))
