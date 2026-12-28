"""Hosted module rollback and transport tests with the exported SDK."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = os.environ.get("OK_TEST_KERNEL_SDK")


@unittest.skipUnless(SDK and shutil.which("g++"), "needs OK_TEST_KERNEL_SDK and a host C++ compiler")
class VirtioDriverTests(unittest.TestCase):
    def run_model(self, name, *flags):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / name
            subprocess.run(["g++", "-std=c++23", "-O1", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", *flags,
                            "-I", str(Path(SDK) / "include"), "-I", str(ROOT),
                            str(ROOT / f"tests/drivers/virtio_{name}_tests.cpp"),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=30)

    def test_probe(self):
        self.run_model("probe")

    def test_transport(self):
        self.run_model("transport")

    def test_block_queue(self):
        # Let the linker discard the unused device and its kernel IRQ dependencies.
        self.run_model("block_queue", "-fno-access-control", "-ffunction-sections", "-fdata-sections",
                       "-Wl,--gc-sections", "--param=asan-globals=0")

    def test_input(self):
        self.run_model("input")


if __name__ == "__main__":
    unittest.main()
