"""Sound arguments and slot budgets. No emulator needed."""
from pathlib import Path
import re
from subprocess import CompletedProcess
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from qemu_desktop import desktop_command
from qemu_distro import command_for, require_sound_version

PROFILES = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc")


class SoundArguments(unittest.TestCase):
    def test_default_and_opt_in(self):
        for arch in PROFILES:
            for desktop in (True, False):
                with self.subTest(arch=arch, desktop=desktop):
                    args = [Path("/emulator"), arch, Path("kernel.bin"), Path("disk")]
                    build = desktop_command if desktop else command_for
                    if not desktop:
                        args.append("none")
                    default = build(*args)
                    self.assertNotIn("-audiodev", default)
                    self.assertFalse(any("virtio-sound" in x for x in default))
                    command = build(*args, sound="none")
                    bus = "device" if arch in ("aarch64", "arm32", "rv32", "rv64") else "pci"
                    self.assertEqual(command.count(f"virtio-sound-{bus},audiodev=a0"), 1)
                    self.assertEqual(command.count("virtio-mmio.force-legacy=false"), int(bus == "device"))
                    at = command.index("-audiodev")
                    self.assertEqual(command[at+1], "none,id=a0,out.frequency=48000,out.channels=2,out.format=s16")
                    self.assertEqual(command[:at] + command[at+4:], default)
                    wav = build(*args, sound_wav=Path("a,b c.wav"))
                    self.assertEqual(wav[at+1], "wav,id=a0,path=a,,b c.wav,out.frequency=48000,out.channels=2,out.format=s16")
                    if arch == "ppc" and desktop:
                        self.assertIn("e500v2_v22", wav)

    def test_riscv_requires_a_free_slot(self):
        for arch in PROFILES:
            args = [Path("q"), arch, Path("k"), Path("d")]
            if arch in ("rv32", "rv64"):
                for options in (dict(sound="sdl"), dict(sound_wav=Path("a.wav"))):
                    with self.assertRaisesRegex(ValueError, "--no-network"):
                        desktop_command(*args, network="user", **options)
                    command = desktop_command(*args, **options)
                    self.assertEqual(sum(bool(re.match(r"virtio-\w+-device", x)) for x in command), 8)
                    self.assertIn("virtio-keyboard-device", command)
                    self.assertIn("virtio-mouse-device", command)
            else:
                self.assertIn("user,id=net0", desktop_command(*args, network="user", sound="sdl"))

    def test_invalid_backends(self):
        for options in (dict(sound="none", sound_wav=Path("x")), dict(sound="wav"),
                        dict(sound=""), dict(sound="sdl,id=other")):
            with self.assertRaises(ValueError):
                desktop_command(Path("q"), "aarch64", Path("k"), Path("d"), **options)

    @patch("qemu_distro.subprocess.run")
    def test_version_floor(self, run):
        for version in ("8.1.5", "7.2", "", "8.2.0", "8.2.2 (Ubuntu)", "10.2.0"):
            run.return_value = CompletedProcess([], 0, "QEMU emulator version " + version)
            if version in ("8.1.5", "7.2", ""):
                with self.assertRaisesRegex(ValueError, "8.2"):
                    require_sound_version(Path("q"))
            else:
                require_sound_version(Path("q"))


if __name__ == "__main__":
    unittest.main()
