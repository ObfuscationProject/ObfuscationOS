"""Hosted actual-code logd rotation policy checks; never guest evidence."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class LoggingRotationTests(unittest.TestCase):
    def test_policy_and_generations(self):
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK']).resolve()
        self.assertTrue((sdk / 'manifest.json').is_file())
        with tempfile.TemporaryDirectory(prefix='ok-logrot-') as temporary:
            binary = Path(temporary) / 'logging-rotation'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-misleading-indentation',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie',
                            '-I', str(ROOT / 'lib/okcrt/include'), '-I', str(sdk / 'include'),
                            '-idirafter', str(ROOT / 'sdk/include'),
                            str(ROOT / 'tests/logging_rotation_tests.c'), '-o', str(binary)], check=True)
            environment = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
            result = subprocess.run([str(binary)], capture_output=True, env=environment, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(b'logd rotation policy controls passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
