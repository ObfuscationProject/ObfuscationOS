"""Hosted actual-code devd inventory and configuration checks; never guest evidence."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DevdInventoryTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get('OK_TEST_KERNEL_SDK'), 'requires OK_TEST_KERNEL_SDK')
    def test_policy_retry_and_readiness(self):
        with tempfile.TemporaryDirectory(prefix='ok-devd-policy-') as temporary:
            base = Path(temporary)
            (base / 'dev/input').mkdir(parents=True)
            (base / 'dev/input/event0').touch()
            binary = base / 'devd'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-idirafter', ROOT / 'sdk/include', '-idirafter', ROOT / 'lib/okcrt/include',
                            '-idirafter', Path(os.environ['OK_TEST_KERNEL_SDK']) / 'include',
                            ROOT / 'tests/devd_policy_tests.c', ROOT / 'apps/devd/inventory.c', '-o', binary],
                           check=True)
            result = subprocess.run([binary], cwd=base, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(result.stderr.count(b'devd: publish'), 2)
            self.assertRegex(result.stdout, rb'OK_DEVD ready pid=\d+ generation=0 nodes=')
            self.assertIn('generation=4 ', (base / 'published').read_text())
            self.assertIn('mode=0600 uid=71 gid=71', (base / 'published').read_text())
            events = [line for line in result.stdout.decode().splitlines() if line.startswith('OK_DEVD event=')]
            self.assertEqual(events, [
                'OK_DEVD event=changed kind=node name=/dev/input/event0 generation=2',
                'OK_DEVD event=changed kind=node name=/dev/input generation=3',
                'OK_DEVD event=changed kind=node name=/dev/input/event0 generation=3',
                'OK_DEVD event=added kind=disk name=sata40p2 generation=4',
            ])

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
