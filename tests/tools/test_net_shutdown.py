"""Virtio NIC shutdown admission: the policy model and the production driver
inactive (drivers/virtio/net.cpp built for the host), against the exported SDK."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
FLAGS = ['-std=c++23', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
         '-fno-sanitize-recover=all', '-fno-omit-frame-pointer']


class NetShutdownTests(unittest.TestCase):
    def build_and_run(self, name, sources, marker):
        self.assertTrue(os.environ.get('OK_TEST_KERNEL_SDK'), 'Set OK_TEST_KERNEL_SDK to an explicit exported SDK')
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK']).resolve()
        with tempfile.TemporaryDirectory(prefix='net-shutdown-') as directory:
            binary = Path(directory) / name
            subprocess.run(['c++', *FLAGS, '-I', str(sdk / 'include'), '-I', str(ROOT),
                            *map(str, sources), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, timeout=30, check=True)
            self.assertIn(marker, result.stdout)

    def test_admission_policy(self):
        self.build_and_run('net-shutdown', [ROOT / 'tests/drivers/virtio_net_shutdown_tests.cpp'],
                           b'NET_SHUTDOWN_PASS')

    def test_inactive_production_driver(self):
        self.build_and_run('net-inactive', [ROOT / 'tests/drivers/virtio_net_inactive_tests.cpp',
                                            ROOT / 'drivers/virtio/net.cpp'], b'NET_INACTIVE_PASS')


if __name__ == '__main__':
    unittest.main()
