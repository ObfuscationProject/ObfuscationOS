"""The account store's writer lock (apps/login/lock.c), run with real processes.

Hosted: the actual code over the host's kernel, with okcrt's directory entry
and /run replaced by the host's getdents64 and a temporary directory. It
establishes the exclusion protocol, not a guest's RAM filesystem.
"""
import os
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

DRIVER = r'''
#include "lock.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* COUNTER file: read, pause, write back plus one. Lost updates show overlap. */
static int contend(const char *path, int rounds)
{
    for (int i = 0; i < rounds; ++i) {
        struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
        if (ok_account_lock(&lock, 60000) < 0) { perror("lock"); return 1; }
        char text[32] = {0};
        int fd = open(path, O_RDWR);
        long value = pread(fd, text, sizeof(text) - 1, 0) > 0 ? atol(text) : 0;
        usleep(300);
        int size = snprintf(text, sizeof(text), "%ld\n", value + 1);
        if (pwrite(fd, text, (size_t)size, 0) != size) return 1;
        close(fd);
        ok_account_unlock(&lock);
        ok_account_unlock(&lock);
        if (i % 3 == 0) usleep(200);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "contend")) {
        int workers = atoi(argv[3]), failed = 0;
        for (int i = 0; i < workers; ++i)
            if (!fork()) _exit(contend(argv[2], atoi(argv[4])));
        for (int status; wait(&status) > 0;) failed |= status;
        return failed != 0;
    }
    struct ok_account_lock lock = OK_ACCOUNT_LOCK_FREE;
    if (ok_account_lock(&lock, argc > 2 ? (uint32_t)atoi(argv[2]) : 200) < 0) {
        printf("refused %d\n", errno);
        return 2;
    }
    puts("held");
    fflush(stdout);
    if (!strcmp(argv[1], "hold")) pause();
    ok_account_unlock(&lock);
    return 0;
}
'''


class AccountLockTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix='account-lock-')
        base = Path(cls.temporary.name)
        cls.directory = base / 'lock'
        (base / 'ok').mkdir()
        (base / 'ok/dirent.h').write_text('#include <dirent.h>\n#include <sys/syscall.h>\n#include <unistd.h>\n'
                                          '#include <sys/types.h>\n'
                                          '#include <stdlib.h>\n'
                                          'static inline ssize_t host_getdents64(int fd, void *buffer, size_t size)\n'
                                          '{ /* LATE=N: N listings find another claim in their second call. */\n'
                                          '  static int calls; const char *late = getenv("LATE");\n'
                                          '  if (late && calls < 2 * atoi(late) && ++calls % 2 == 0) return 24;\n'
                                          '  return syscall(SYS_getdents64, fd, buffer, size); }\n'
                                          '#define getdents64 host_getdents64\n')
        (base / 'driver.c').write_text(DRIVER)
        # The owner check is root's in the guest; here the directory is the test user's.
        source = (ROOT / 'apps/login/lock.c').read_text()
        assert source.count('info.st_uid ||') == 1
        (base / 'lock.c').write_text(source.replace('info.st_uid ||', 'info.st_uid != geteuid() ||'))
        header = (ROOT / 'apps/login/lock.h').read_text()
        assert header.count('"/run/accounts.lock"') == 1
        (base / 'lock.h').write_text(header.replace('"/run/accounts.lock"', f'"{cls.directory}"'))
        cls.program = base / 'driver'
        subprocess.run(['cc', '-std=c11', '-D_GNU_SOURCE', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', str(base),
                        str(base / 'driver.c'), str(base / 'lock.c'), '-o', str(cls.program)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def setUp(self):
        shutil.rmtree(self.directory, ignore_errors=True)

    def claims(self):
        return sorted(path.name for path in self.directory.iterdir())

    def once(self, timeout='200', **environment):
        return subprocess.run([self.program, 'once', timeout], capture_output=True, text=True, env=os.environ | environment)

    def test_a_claim_made_during_the_listing_is_waited_for(self):
        self.assertEqual(self.once('5000', LATE='2').stdout, 'held\n')
        self.assertEqual(self.once('0', LATE='1').stdout, 'refused 110\n')  # PID 1 does not wait
        self.assertEqual(self.claims(), [])

    def test_contending_processes_never_overlap(self):
        counter = Path(self.temporary.name) / 'counter'
        counter.write_text('0\n')
        subprocess.run([self.program, 'contend', str(counter), '6', '40'], check=True, timeout=120)
        self.assertEqual(counter.read_text(), '240\n')
        self.assertEqual(self.claims(), [])

    def test_a_live_holder_refuses_and_a_killed_one_does_not(self):
        holder = subprocess.Popen([self.program, 'hold'], stdout=subprocess.PIPE, text=True)
        try:
            self.assertEqual(holder.stdout.readline(), 'held\n')
            self.assertEqual(self.claims(), [str(holder.pid)])
            refused = self.once()
            self.assertEqual((refused.returncode, refused.stdout), (2, 'refused 110\n'))
            self.assertEqual(self.claims(), [str(holder.pid)])
        finally:
            holder.send_signal(signal.SIGKILL)
            holder.communicate()
        self.assertEqual(self.claims(), [str(holder.pid)])
        self.assertEqual(self.once().stdout, 'held\n')
        self.assertEqual(self.claims(), [])

    def test_a_foreign_or_open_directory_is_refused(self):
        self.directory.mkdir(mode=0o755)
        self.assertEqual(self.once().stdout, 'refused 13\n')
        self.directory.chmod(0o700)
        (self.directory / 'not-a-claim').touch()
        self.assertEqual(self.once().stdout, 'refused 5\n')
        shutil.rmtree(self.directory)
        target = Path(self.temporary.name) / 'elsewhere'
        target.mkdir(mode=0o700, exist_ok=True)
        os.symlink(target, self.directory)
        try:
            self.assertEqual(self.once().returncode, 2)
        finally:
            self.directory.unlink()


if __name__ == '__main__':
    unittest.main()
