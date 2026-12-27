"""The virtio-gpu model test with sanitizers."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = os.environ.get("OK_TEST_KERNEL_SDK")


@unittest.skipUnless(SDK and shutil.which("g++"), "needs OK_TEST_KERNEL_SDK and a host C++ compiler")
class VirtioGpuTests(unittest.TestCase):
    def test_control_queue(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "virtio-gpu"
            subprocess.run(["g++", "-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                            "-ffunction-sections", "-Wl,--gc-sections", "-I", str(Path(SDK) / "include"),
                            "-I", str(ROOT), str(ROOT / "tests/drivers/virtio_gpu_tests.cpp"),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
