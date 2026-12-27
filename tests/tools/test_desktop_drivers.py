"""Hosted device ownership and ordering checks with model transports."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs OK_TEST_KERNEL_SDK")
class DesktopDrivers(unittest.TestCase):
    def run_driver(self, name):
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / name
            subprocess.run(['c++', '-std=c++23', '-O1', '-Wall', '-Wextra', '-Werror', '-ffunction-sections',
                            '-fdata-sections', '-Wl,--gc-sections', '-I', sdk / 'include', '-I', ROOT,
                            ROOT / 'tests/drivers' / (name + '_tests.cpp'), '-o', binary], check=True)
            subprocess.run([binary], check=True, timeout=10)

    def test_block_module(self):
        self.run_driver("virtio_block_module")

    def test_block_shutdown(self):
        self.run_driver("virtio_block_shutdown")

    def test_poll(self):
        self.run_driver("virtio_poll")

    def test_rng_shutdown(self):
        self.run_driver("virtio_rng_shutdown")

    def test_network_events(self):
        self.run_driver("virtio_net_events")

    def test_ps2(self):
        self.run_driver("ps2_queue")

    def test_dispatch(self):
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "dispatch"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", sdk / "include",
                            ROOT / "tests/compositor/input_dispatch_tests.c", "-o", binary], check=True)
            subprocess.run([binary], check=True, timeout=10)

    def test_input(self):
        self.run_driver("virtio_input")

    def test_ramfb(self):
        self.run_driver("ramfb")

    def test_gpu(self):
        self.run_driver('virtio_gpu')


if __name__ == '__main__':
    unittest.main()
