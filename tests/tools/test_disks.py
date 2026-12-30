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
    def test_media_busy(self):
        sdk = Path(os.environ["OK_TEST_KERNEL_SDK"])
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            # media_busy.cpp supplies just the provider constructors and mount hook.
            for header in ("ext4/layout", "fat_fs", "volume", "iso9660"):
                path = out / "include/ok/fs" / (header + ".hpp")
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            flags = ["-O1", "-Wall", "-Wextra", "-Werror", "-ffunction-sections"]
            objects = []
            for source in ("disks/format.c", "disks/service.c", "setupd/partition.c", "setupd/install.c"):
                objects.append(out / (Path(source).stem + ".o"))
                subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", *flags, "-c",
                                ROOT / "apps" / source, "-o", objects[-1]], check=True)
            subprocess.run(["c++", "-std=c++23", "-ffreestanding", *flags, "-I", out / "include", "-I", sdk / "include",
                            ROOT / "tests/disks/media_busy.cpp", *objects,
                            "-Wl,--gc-sections,--wrap=pread,--wrap=pwrite,--wrap=fsync", "-o", out / "busy"], check=True)
            for case in ("inspect", "mount", "unmount", "gone", "flush", "eject", "medium", "format", "gpt",
                         "install", "remove", "error", "write"):
                with self.subTest(case=case):
                    subprocess.run([out / "busy", case], timeout=10, check=True)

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
                            "-Wl,--wrap=send,--wrap=pread", "-o", out / "images"],
                           check=True)
            subprocess.run([out / "images", out / "disk", out / "ext4"], check=True)
            if shutil.which("e2fsck"):
                subprocess.run(["e2fsck", "-fn", out / "ext4"], check=True)
