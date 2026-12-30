"""Hosted xHCI rings, HID module and SDK seat. Also xmake -b usb-hotplug-test."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = os.environ.get("OK_TEST_KERNEL_SDK")


@unittest.skipUnless(SDK and shutil.which("cc") and shutil.which("c++"),
                     "needs OK_TEST_KERNEL_SDK and host C and C++ compilers")
class UsbHotplugTests(unittest.TestCase):
    def test_root_port_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "usb-hotplug"
            probe = Path(directory) / "seatprobe.o"
            subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Werror",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie",
                            "-I" + str(Path(SDK) / "include"), "-I" + str(ROOT), "-c",
                            str(ROOT / "tests/drivers/usb_seatprobe.c"), "-o", str(probe)], check=True)
            subprocess.run(["c++", "-std=c++23", "-fno-access-control", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
                            "-I" + str(Path(SDK) / "include"), "-I" + str(ROOT),
                            str(ROOT / "tests/drivers/usb_hotplug_tests.cpp"), str(probe), "-o", str(binary)], check=True)
            for args in ([], ["limited"], ["retry"], ["priority"], ["gone"], ["disconnect"], ["late"], ["duplicate"],
                         ["hub"], ["disk"], ["luns"], ["report-luns"], ["disk-root"], ["bounded"], ["pull"], ["reports"], ["stall"], ["uas"],
                         ["streams"]):
                with self.subTest(args=args):
                    run = subprocess.run([str(binary), *args], capture_output=True, text=True, timeout=300)
                    self.assertEqual(run.returncode, 0, run.stderr)
                    self.assertIn("USB_HOTPLUG_PASS", run.stdout)
                    self.assertEqual(run.stderr, "")

    def test_loss_marker_races(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "input-marker"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I" + str(Path(SDK) / "include"), str(ROOT / "tests/compositor/input_marker_tests.c"),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=60)


if __name__ == "__main__":
    unittest.main()
