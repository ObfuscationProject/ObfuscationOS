"""The machine `xmake qemu-desktop` starts and what it does with its disk.
QEMU is a stand-in script here; scripts/test_desktop_workflow.py boots it."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import qemu_desktop as desktop
from test_display_input import MMIO, RAMFB

ARCHES = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc")


class QemuDesktopTests(unittest.TestCase):
    def command(self, arch, **options):
        kernel = Path("/k.bin" if arch in ("i386", "x86_64") else "/k")
        return desktop.desktop_command(Path("/q"), arch, kernel, Path("/d.img"), **options)

    def test_every_profile_gets_one_screen_with_a_keyboard_and_a_tablet(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                command = self.command(arch)
                bus = "device" if arch in MMIO else "pci"
                self.assertIn(f"virtio-gpu-{bus},id=gpu0,xres=1024,yres=768", command)
                self.assertIn(f"virtio-keyboard-{bus},id=seatkbd,display=gpu0", command)
                self.assertIn(f"virtio-tablet-{bus},id=seattablet,display=gpu0", command)
                self.assertFalse([item for item in command if "ramfb" in item or "gpu1" in item or "seatmouse" in item])
                self.assertIn("-no-reboot", command)
                self.assertEqual(command[command.index("-nic") + 1], "none")
                if arch in MMIO:  # the kernel's console takes the lowest-addressed keyboard, the last one here
                    self.assertLess(command.index(f"virtio-keyboard-{bus},id=seatkbd,display=gpu0"),
                                    command.index("virtio-keyboard-device"))

    def test_options(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                full = arch in ("rv32", "rv64")  # eight virtio-mmio slots
                command = self.command(arch, size=(800, 600), network="user", mouse=not full, text_console=True, restart=True)
                self.assertTrue(any(item.endswith("id=gpu0,xres=800,yres=600") for item in command))
                self.assertIn("user,id=net0", command)
                self.assertEqual(sum("netdev=net0" in item for item in command), 1)
                self.assertEqual(any("id=seatmouse" in item for item in command), not full)
                if full:
                    self.assertEqual(sum(bool(re.match(r"virtio-\w+-device", item)) for item in command), 8)
                    with self.assertRaises(ValueError):
                        self.command(arch, mouse=True)
                self.assertEqual("ramfb,id=ramfb0" in command, arch in RAMFB)
                self.assertNotIn("-no-reboot", command)
        for arch in ARCHES:
            command = self.command(arch, memory="1024M")
            self.assertEqual((command.count("-m"), command[command.index("-m") + 1]), (1, "1024M"))
        self.assertIn("socket,id=net0,fd=7", self.command("rv64", network="socket,fd=7"))

    def test_the_disk_is_kept_until_a_fresh_one_is_asked_for(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            for name, backends in (("qemu", "user"), ("bare", "socket")):
                (work / name).write_text(f"#!/bin/sh\n[ \"$2\" = help ] && echo {backends}\n[ \"$2\" = help ] || echo \"$@\"\n")
                (work / name).chmod(0o755)
            (work / "kernel.bin").write_bytes(b"kernel")
            (work / "image").write_bytes(b"new")
            disk = work / "disk.img"

            def run(*extra, qemu="qemu"):
                return subprocess.run([sys.executable, "-B", str(ROOT / "scripts/qemu_desktop.py"), "--arch", "x86_64",
                                       "--qemu", str(work / qemu), "--kernel", str(work / "kernel.bin"), "--rootfs",
                                       str(work / "image"), "--disk", str(disk), *extra], capture_output=True, text=True)
            printed = run("--print")
            self.assertEqual((printed.returncode, disk.exists()), (0, False), printed.stderr)
            first = run()
            self.assertEqual(first.returncode, 0, first.stderr)
            self.assertIn("user,id=net0", first.stdout)
            self.assertEqual(disk.read_bytes(), b"new")
            disk.write_bytes(b"used")
            os.utime(disk, (1, 1))
            again = run(qemu="bare")
            self.assertEqual(disk.read_bytes(), b"used")
            self.assertIn("keeps its older programs", again.stdout)
            self.assertIn("without a network", again.stdout)
            self.assertIn("-nic none", again.stdout)
            self.assertEqual(run("--fresh").returncode, 0)
            self.assertEqual(disk.read_bytes(), b"new")
            self.assertEqual(sorted(p.name for p in work.iterdir()), ["bare", "disk.img", "image", "kernel.bin", "qemu"])


if __name__ == "__main__":
    unittest.main()
