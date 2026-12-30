"""Hosted device ownership and ordering checks with model transports."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs OK_TEST_KERNEL_SDK")
class DesktopDrivers(unittest.TestCase):
    def run_driver(self, name, *flags):
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK'])
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / name
            if name == 'distribution_shutdown':
                kernel = Path(directory) / 'ok/core/kernel.hpp'
                kernel.parent.mkdir(parents=True)
                kernel.write_text('// Kernel service model in the test translation unit.\n')
            subprocess.run(['c++', '-std=c++23', '-O1', '-Wall', '-Wextra', '-Werror', *flags, '-ffunction-sections',
                            '-fdata-sections', '-Wl,--gc-sections', '-I', directory, '-I', sdk / 'include', '-I', ROOT,
                            ROOT / 'tests/drivers' / (name + '_tests.cpp'), '-o', binary], check=True)
            subprocess.run([binary], check=True, timeout=10)

    def test_pci_attach(self):
        for driver in ("NET", "BLOCK", "RNG", "DISPLAY", "INPUT", "XHCI"):
            with self.subTest(driver=driver):
                self.run_driver("pci_attach", "-fno-access-control", "-DTEST_" + driver)

    def test_rng_queue(self):
        self.run_driver("virtio_rng_queue", "-fno-access-control")

    def test_storage(self):
        self.run_driver("storage", "-fno-access-control")

    def test_block_queue(self):
        self.run_driver("virtio_block_queue", "-fno-access-control")

    def test_block_module(self):
        self.run_driver("virtio_block_module")

    def test_block_shutdown(self):
        self.run_driver("virtio_block_shutdown")

    def test_poll(self):
        self.run_driver("virtio_poll")

    def test_explicit_polling(self):
        self.run_driver("virtio_poll", "-DOS_VIRTIO_POLLING=1")

    def test_pc_devices(self):
        self.run_driver("pc_devices")

    def test_hda_controller(self):
        self.run_driver("hda_controller")

    def test_xhci_shutdown(self):
        self.run_driver("xhci_shutdown")

    def test_hid_shutdown(self):
        self.run_driver("usb_hid_shutdown")
        self.run_driver("usb_hid_shutdown", "-DTEST_PARTIAL_HID")
        self.run_driver("usb_hid_shutdown", "-DTEST_BUSY_HID")

    def test_distribution_shutdown(self):
        self.run_driver("distribution_shutdown")

    def test_driver_inventory(self):
        self.run_driver("driver_inventory")

    def test_rng_shutdown(self):
        self.run_driver("virtio_rng_shutdown")

    def test_network_preflight(self):
        self.run_driver("virtio_net_preflight", "-fno-access-control")

    def test_network_events(self):
        self.run_driver("virtio_net_events")

    def test_wired(self):
        self.run_driver("wired", "-fno-access-control")

    def test_wired_order(self):
        self.run_driver("wired_order")

    def test_wired_boot(self):
        self.run_driver("wired_boot", "-fno-access-control")

    def test_wired_irq(self):
        self.run_driver("wired_irq", "-fno-access-control")

    def test_ps2(self):
        self.run_driver("ps2_queue")
        self.run_driver("ps2_queue", "-DTEST_MALTA")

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
