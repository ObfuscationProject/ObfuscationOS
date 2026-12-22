"""The HID report descriptor parser of the usb-hid driver (drivers/usb/hid_report.hpp):
tests/drivers/hid_report_tests.cpp built with the host compiler under ASan and
UBSan (also `xmake -b hid-report-test`); scope=model, no USB device. It needs
the Kernel SDK's ok/core/types.hpp: OK_TEST_KERNEL_SDK names the SDK."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = os.environ.get("OK_TEST_KERNEL_SDK")


@unittest.skipUnless(SDK and shutil.which("c++"), "needs OK_TEST_KERNEL_SDK and a host C++ compiler")
class HidReportTests(unittest.TestCase):
    def test_absolute_pointer_reports(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "hid-report"
            subprocess.run(["c++", "-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                            "-I" + str(Path(SDK) / "include"), "-I" + str(ROOT),
                            str(ROOT / "tests/drivers/hid_report_tests.cpp"), "-o", str(binary)], check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=300)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("checks passed", run.stdout)


if __name__ == "__main__":
    unittest.main()
