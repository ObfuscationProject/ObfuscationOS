"""The Virtio input event queue bookkeeping (drivers/input/virtio_input_queue.hpp):
tests/drivers/virtio_input_queue_tests.cpp built with the host compiler under
ASan and UBSan (also `xmake -b virtio-input-queue-test`). It needs the Kernel
SDK's ok/core/types.hpp: OK_TEST_KERNEL_SDK names the SDK, as in CI's
artifact-test step."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = os.environ.get("OK_TEST_KERNEL_SDK")


@unittest.skipUnless(SDK and shutil.which("c++"), "needs OK_TEST_KERNEL_SDK and a host C++ compiler")
class VirtioInputQueueTests(unittest.TestCase):
    def test_bursts_reach_seat0_in_order(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "virtio-input-queue"
            subprocess.run(["c++", "-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-pthread",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                            "-I" + str(Path(SDK) / "include"), "-I" + str(ROOT),
                            str(ROOT / "tests/drivers/virtio_input_queue_tests.cpp"), "-o", str(binary)], check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=300)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("checks passed", run.stdout)


if __name__ == "__main__":
    unittest.main()
