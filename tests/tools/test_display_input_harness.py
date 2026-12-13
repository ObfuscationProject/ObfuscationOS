"""The seat0 guest harness's QEMU command and screendump checks (no guest runs here)."""

import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

scripts = Path(__file__).resolve().parents[2] / "scripts"
sys.path.insert(0, str(scripts))
spec = importlib.util.spec_from_file_location("display_input_harness", scripts / "test_display_input.py")
harness = importlib.util.module_from_spec(spec)
spec.loader.exec_module(harness)

ARCHES = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc")


class CommandTests(unittest.TestCase):
    def command(self, arch):
        return harness.guest_command(Path("/q"), arch, Path("/k.bin" if arch in ("i386", "x86_64") else "/k"),
                                     Path("/d.img"), Path("/s.sock"), arch == "ppc")

    def test_every_profile_gets_a_gpu_a_seat_keyboard_and_qmp(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                command = self.command(arch)
                bus = "device" if arch in harness.MMIO else "pci"
                self.assertIn(f"virtio-gpu-{bus},id=gpu0", command)
                self.assertIn(f"virtio-keyboard-{bus},id=seatkbd,display=gpu0", command)
                self.assertEqual(command[-2:], ["-qmp", "unix:/s.sock,server=on,wait=off"])
                self.assertEqual("ramfb,id=ramfb0" in command, arch in harness.RAMFB)
                self.assertEqual("qemu-xhci,id=xhci" in command, arch in harness.USB)
                self.assertEqual("usb-kbd,bus=xhci.0,id=usbkbd,display=gpu1" in command, arch in harness.USB)
                self.assertNotIn("ramfb", command)

    def test_seat_keyboard_avoids_the_rescue_keyboard(self):
        # virtio-mmio: first -device gets the highest address, the kernel takes
        # the lowest keyboard. PCI: the kernel (LoongArch) takes the lowest slot.
        for arch in ARCHES:
            with self.subTest(arch=arch):
                command = self.command(arch)
                seat = command.index("virtio-keyboard-device,id=seatkbd,display=gpu0" if arch in harness.MMIO
                                     else "virtio-keyboard-pci,id=seatkbd,display=gpu0")
                rescue = [i for i, item in enumerate(command) if item.startswith("virtio-keyboard-") and i != seat]
                for index in rescue:
                    self.assertEqual(seat < index, arch in harness.MMIO)


class ScreendumpTests(unittest.TestCase):
    def write(self, width, height, pixel):
        handle = tempfile.NamedTemporaryFile(suffix=".ppm", delete=False)
        with handle:
            handle.write(f"P6\n{width} {height}\n255\n".encode())
            for y in range(height):
                for x in range(width):
                    handle.write(bytes(pixel(x, y)))
        self.addCleanup(Path(handle.name).unlink)
        return Path(handle.name)

    def test_pattern_quadrants(self):
        def pattern(x, y):
            if y < 4:
                return (255, 0, 0) if x < 8 else (0, 255, 0)
            return (0, 0, 255) if x < 8 else (255, 255, 0)
        self.assertEqual(harness.quadrant_colours(self.write(16, 8, pattern)), harness.QUADRANTS)

    def test_other_image_differs_and_bad_header_refused(self):
        self.assertNotEqual(harness.quadrant_colours(self.write(16, 8, lambda x, y: (6, 16, 24))), harness.QUADRANTS)
        bad = self.write(2, 2, lambda x, y: (0, 0, 0))
        bad.write_bytes(b"P5\n2 2\n255\n" + bytes(4))
        with self.assertRaises(ValueError):
            harness.read_ppm(bad)


if __name__ == "__main__":
    unittest.main()
