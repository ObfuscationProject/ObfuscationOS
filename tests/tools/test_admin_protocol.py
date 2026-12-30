"""Hosted admind protocol and listener models."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class AdminProtocolTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "requires OK_TEST_KERNEL_SDK")
    def test_idle_listener(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'admind-idle'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-ffunction-sections',
                            '-Wl,--gc-sections', '-DOK_SDK_MAX_PROCESS_FDS=128', '-Ilib/okcrt/include',
                            '-I', Path(os.environ["OK_TEST_KERNEL_SDK"]) / 'include',
                            'tests/admind_idle_tests.c', 'apps/seat/seat_protocol.c', '-o', binary], cwd=ROOT, check=True)
            subprocess.run([binary], check=True, timeout=5)

    def test_lines_and_strings(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'admin-protocol'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', 'tests/admin_protocol_tests.c', 'apps/admind/protocol.c',
                            '-o', binary], cwd=ROOT, check=True)
            subprocess.run([binary], check=True, timeout=30)


if __name__ == '__main__':
    unittest.main()
