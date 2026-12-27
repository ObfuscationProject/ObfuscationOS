"""Hosted actual-code seatd broker policy and protocol checks; never guest evidence."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class SeatBrokerTests(unittest.TestCase):
    def test_closing_connections(self):
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK']).resolve()
        with tempfile.TemporaryDirectory(prefix='ok-seatd-') as temporary:
            binary = Path(temporary) / 'seatd'
            subprocess.run(['cc', '-std=c11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie',
                            '-I', str(ROOT / 'lib/okcrt/include'), '-I', str(sdk / 'include'),
                            str(ROOT / 'tests/seatd_tests.c'), str(ROOT / 'apps/seat/seat_broker.c'),
                            str(ROOT / 'apps/seat/seat_protocol.c'), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True, env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'),
                           capture_output=True, timeout=10)

    def test_policy_and_protocol(self):
        with tempfile.TemporaryDirectory(prefix='ok-seat-broker-') as temporary:
            binary = Path(temporary) / 'seat-broker'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', str(ROOT / 'tests/seat_broker_tests.c'),
                            str(ROOT / 'apps/seat/seat_broker.c'), str(ROOT / 'apps/seat/seat_protocol.c'),
                            '-o', str(binary)], check=True)
            environment = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
            result = subprocess.run([str(binary)], capture_output=True, env=environment, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(b'seat broker policy and protocol controls passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
