"""Hosted actual-code sessiond session table and protocol checks; never guest evidence."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class SessionTableTests(unittest.TestCase):
    def test_table_and_protocol(self):
        with tempfile.TemporaryDirectory(prefix='ok-session-') as temporary:
            binary = Path(temporary) / 'session-table'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', str(ROOT / 'tests/session_tests.c'),
                            str(ROOT / 'apps/session/session.c'), str(ROOT / 'apps/session/compositor_protocol.c'),
                            '-o', str(binary)], check=True)
            environment = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
            result = subprocess.run([str(binary)], capture_output=True, env=environment, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(b'session table and protocol controls passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
