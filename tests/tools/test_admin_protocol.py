"""scope=model: apps/admind/protocol.c, sanitized."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class AdminProtocolTests(unittest.TestCase):
    def test_lines_and_strings(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'admin-protocol'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', 'tests/admin_protocol_tests.c', 'apps/admind/protocol.c',
                            '-o', binary], cwd=ROOT, check=True)
            subprocess.run([binary], check=True, timeout=30)


if __name__ == '__main__':
    unittest.main()
