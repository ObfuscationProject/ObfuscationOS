"""Hosted sessiond poll ordering, with process and transport seams."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs OK_TEST_KERNEL_SDK")
class SessionLoopTests(unittest.TestCase):
    def test_workers(self):
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'workers'
            subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-ffunction-sections',
                            '-fdata-sections', '-Wl,--gc-sections', '-idirafter', 'lib/okcrt/include',
                            '-I', sdk / 'include', 'tests/sessiond_workers_tests.c', 'tests/tools/sessiond_host.c',
                            '-D_GNU_SOURCE=', '-Wl,--wrap=st_send,--wrap=st_receive',
                            '-Wl,--wrap=st_connect', 'apps/sessiond/accounts.c',
                            'apps/login/system_users.c', 'apps/session/session.c', 'apps/session/compositor_protocol.c', 'apps/logging/protocol.c',
                            'apps/seat/seat_transport.c', 'apps/seat/seat_protocol.c', '-o', binary], cwd=ROOT, check=True)
            subprocess.run([binary], cwd=directory, env=dict(os.environ, SESSIOND_HOST=directory),
                           check=True, timeout=10)

    def test_window_manager(self):
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'desktop'
            subprocess.run(['cc', '-std=c11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-DSESSIOND_NATIVE',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                            '-idirafter', 'lib/okcrt/include', '-I', sdk / 'include',
                            '-D_GNU_SOURCE=', '-DOK_SDK_MAX_PROCESS_FDS=128', '-no-pie',
                            'tests/sessiond_desktop_tests.c', 'apps/sessiond/process.c', 'apps/logging/protocol.c', '-o', binary], cwd=ROOT, check=True)
            output = subprocess.run([binary], cwd=directory, check=True, timeout=30, stdout=subprocess.PIPE, text=True).stdout
        self.assertRegex(output, r'(?m)^SESSIOND_DESKTOP_PASS checks=\d+ guest=0$')

    def test_seatclient(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'seatclient'
            sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
            subprocess.run(['cc', '-std=c11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror',
                            '-ffunction-sections', '-Wl,--gc-sections,--wrap=ioctl,--wrap=read', '-idirafter', 'lib/okcrt/include', '-I', sdk / 'include',
                            'tests/seatclient_tests.c', '-o', binary], cwd=ROOT, check=True)
            subprocess.run([binary], check=True)

    def test_seat_timeout(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'seatd'
            sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
            subprocess.run(['cc', '-std=c11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror',
                            '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                            '-idirafter', 'lib/okcrt/include', '-I', sdk / 'include', 'tests/seatd_timeout_tests.c',
                            'apps/seat/seat_protocol.c', 'apps/seat/seat_broker.c', '-o', binary], cwd=ROOT, check=True)
            subprocess.run([binary], check=True)

    def test_sessionctl(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'sessionctl'
            sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-idirafter', 'lib/okcrt/include',
                            '-I', sdk / 'include', 'tests/sessionctl_tests.c', 'apps/session/session.c', 'apps/seat/seat_protocol.c',
                            '-o', binary], cwd=ROOT, check=True)
            subprocess.run([binary], check=True)

    @classmethod
    def setUpClass(cls):
        directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(directory.cleanup)
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
        binary = Path(directory.name) / 'loop'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-ffunction-sections', '-fdata-sections',
                        '-Wl,--gc-sections', '-idirafter', 'lib/okcrt/include', '-I', sdk / 'include',
                        'tests/sessiond_loop_tests.c', 'tests/compositor/seat_client_tests.c', 'tests/seat_loop_model.c',
                        'apps/seat/seat_broker.c', 'apps/session/session.c',
                        'apps/session/compositor_protocol.c', 'apps/logging/protocol.c', 'apps/seat/seat_protocol.c', '-o', binary], cwd=ROOT, check=True)
        cls.loop = binary

    def test_loop(self):
        binary = self.loop
        subprocess.run([binary], check=True, timeout=10)
        for case in ('fault-log', 'orphan', 'reap-first', 'reconnect-first', 'start-send', 'collecting',
                     'fork-failed', 'timeout-launch', 'timeout-map', 'timeout-late-map',
                     'timeout-session', 'timeout-lock', 'enroll-before-fork', 'enroll-at-ack', 'gone-while-checked',
                     'enroll-short', 'enroll-zero', 'enroll-error'):
            with self.subTest(case=case):
                result = subprocess.run([binary, case], stdout=subprocess.PIPE, check=True, timeout=10)
                if case.startswith('enroll-'):
                    self.assertNotIn(b'event=created', result.stdout)

    def test_model(self):
        result = subprocess.run([self.loop, 'model'], stdout=subprocess.PIPE, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout.rpartition(b'model seed=')[2])


if __name__ == '__main__':
    unittest.main()
