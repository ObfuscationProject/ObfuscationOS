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
