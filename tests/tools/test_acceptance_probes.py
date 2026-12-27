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
