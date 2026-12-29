"""Hosted removable disk operations on private, sparse images."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class Disks(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs OK_TEST_KERNEL_SDK")
    def test_bridge(self):
        sdk = Path(os.environ["OK_TEST_KERNEL_SDK"])
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "bridge"
            subprocess.run(["c++", "-std=c++23", "-O2", "-Wall", "-Wextra", "-Werror", "-I", sdk / "include",
                            ROOT / "tests/disks/bridge.cpp", "-o", binary], check=True)
            subprocess.run([binary], check=True)

    def test_desktop_removal(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "desktop"
            subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-parameter", "-ffunction-sections", "-Wl,--gc-sections", "-Ilib/gui",
                            "tests/disks/desktop.c", "apps/gui/files/files.c", "apps/disks/protocol.c",
                            "-o", binary], cwd=ROOT, check=True)
            subprocess.run([binary], check=True)

    def test_endpoints(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            sources = [ROOT / "apps/disks" / f"{name}.c"
                       for name in ("protocol", "service", "device", "format", "probe")]
            subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=0", "-Wno-unused-parameter",
                            ROOT / "tests/disks/endpoints.c", *sources,
                            "-Wl,--wrap=open,--wrap=fstat,--wrap=statvfs,--wrap=pwrite,--wrap=write", "-o", out / "endpoints"],
                           check=True)
            subprocess.run([out / "endpoints"], cwd=out, check=True)

    def test_images(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            sources = [ROOT / "apps/disks" / f"{name}.c"
                       for name in ("protocol", "client", "service", "device", "format", "probe")]
            subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-parameter", ROOT / "tests/disks/images.c", *sources,
                            "-Wl,--wrap=send", "-o", out / "images"],
                           check=True)
            subprocess.run([out / "images", out / "disk", out / "ext4"], check=True)
            if shutil.which("e2fsck"):
                subprocess.run(["e2fsck", "-fn", out / "ext4"], check=True)
