"""Hosted actual-code devd inventory and configuration checks; never guest evidence."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DevdInventoryTests(unittest.TestCase):
    def test_inventory_cpulist_and_configuration(self):
        with tempfile.TemporaryDirectory(prefix='ok-devd-') as temporary:
            binary = Path(temporary) / 'devd-inventory'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', str(ROOT / 'tests/devd_inventory_tests.c'),
                            str(ROOT / 'apps/devd/inventory.c'), '-o', str(binary)], check=True)
            environment = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
            result = subprocess.run([str(binary)], capture_output=True, env=environment, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(b'devd inventory, cpulist and configuration controls passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
