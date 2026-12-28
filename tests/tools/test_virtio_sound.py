"""Hosted Virtio sound models. OK_TEST_KERNEL_SDK selects the headers under test."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INCLUDE = Path(os.environ.get("OK_TEST_KERNEL_SDK", "")) / "include"


@unittest.skipUnless((INCLUDE / "ok/audio/device.hpp").is_file(), "needs playback headers")
class SoundTests(unittest.TestCase):
    def model(self, name, *extra):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / name
            subprocess.run(["g++", "-std=c++23", "-O1", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-fsanitize=address,undefined",
                            "-fno-omit-frame-pointer", "-I", INCLUDE, "-I", ROOT, *extra,
                            ROOT / f"tests/drivers/virtio_{name}_tests.cpp", "-o", binary], check=True)
            subprocess.run([binary], check=True, timeout=30)

    def test_optional_boot(self):
        self.model("sound_boot", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections")

    def test_playback(self):
        self.model("sound")

    def test_exit_reports(self):
        self.model("sound", "-DOK_NATIVE_EXIT_REPORTS=1")

    def test_forced_polling(self):
        self.model("sound", "-DOS_VIRTIO_POLLING=1")

    def test_byte_swaps(self):
        self.model("sound", "-U__BYTE_ORDER__", "-D__BYTE_ORDER__=__ORDER_BIG_ENDIAN__")

    def test_split_queue(self):
        self.model("sound_queue")


if __name__ == "__main__":
    unittest.main()
