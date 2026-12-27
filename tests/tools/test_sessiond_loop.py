"""Hosted sessiond poll ordering, with process and transport seams."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs OK_TEST_KERNEL_SDK")
class SessionLoopTests(unittest.TestCase):
    def test_loop(self):
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'loop'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-ffunction-sections', '-fdata-sections',
                            '-Wl,--gc-sections', '-idirafter', 'lib/okcrt/include', '-I', sdk / 'include',
                            'tests/sessiond_loop_tests.c', 'apps/session/session.c',
                            'apps/session/compositor_protocol.c', '-o', binary], cwd=ROOT, check=True)
            subprocess.run([binary], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
