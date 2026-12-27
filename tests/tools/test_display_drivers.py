"""Hosted display clients, without a guest."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = os.environ.get("OK_TEST_KERNEL_SDK")


@unittest.skipUnless(SDK, "needs OK_TEST_KERNEL_SDK")
class DisplayDriverTests(unittest.TestCase):
    def model(self, source, *flags):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "model"
            subprocess.run([*flags, "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-omit-frame-pointer", "-I", str(Path(SDK) / "include"),
                            str(ROOT / "tests" / source), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=30)

    def test_display_retry(self):
        self.model("display_retry_tests.c", "cc", "-std=c11")


if __name__ == "__main__":
    unittest.main()
