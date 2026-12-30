"""Storage launch and installer decisions. No guest is started."""
import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "tools"))
import partition_image
import qemu_distro
import qemu_desktop
from test_durable_ext4 import storage_pattern
from test_fat_media import validate_boot
from test_installer import raw_target


class StorageRunnerTests(unittest.TestCase):
    def test_devices(self):
        with tempfile.TemporaryDirectory() as directory:
            other = Path(directory) / "one,two"
            other.touch()
            common = Path("qemu"), "x86_64", Path("boot.bin"), Path("root.img")
            for kind in ("nvme", "ahci"):
                extras = (f"ahci={other}", f"nvme={other}")
                for cmd in (qemu_distro.command_for(*common, "none", storage=kind, extra_disks=extras),
                            qemu_desktop.desktop_command(*common, storage=kind, extra_disks=extras)):
                    self.assertFalse(any("virtio-blk" in arg for arg in cmd))
                    self.assertEqual(sum(arg.startswith("file=root.img,") for arg in cmd), 1)
                    self.assertTrue(any("file=boot.bin,format=raw,if=ide" in arg for arg in cmd))
                    if kind == "nvme":
                        self.assertIn("nvme,serial=OSNVME0,drive=fsdisk", cmd)
                    else:
                        self.assertIn("ahci,id=sata0", cmd)
                        self.assertIn("ide-hd,bus=sata0.0,drive=fsdisk", cmd)
                    self.assertIn("ide-hd,bus=sata1.0,drive=extra1", cmd)
                    self.assertIn("nvme,serial=OSNVME2,drive=extra2", cmd)
                    self.assertEqual(sum("one,,two" in arg and arg.endswith(",snapshot=on") for arg in cmd), 2)
            with self.assertRaises(ValueError):
                qemu_distro.command_for(*common, "none", storage="ide")

    def test_select_target(self):
        for kind, name in (("nvme", "nvme24n7"), ("ahci", "sata32p2"), ("virtio", "vda")):
            line = f"OK_RECOVERY target=raw device=/disk/{name} sectors=65536\r\n".encode()
            self.assertEqual(raw_target(line, kind), "/disk/" + name)
            for invalid in (line + line, line.replace(b" sectors", b" ;halt sectors"), b""):
                with self.assertRaises(RuntimeError):
                    raw_target(invalid, kind)
        with self.assertRaises(RuntimeError):
            raw_target(line, "nvme")

    def test_controller_evidence(self):
        for kind in ("nvme", "ahci"):
            line = (f"OK_STORAGE scope=hardware source={kind} filesystem=ext4 mode=rw journal=ordered "
                    "writer=durable csum=1 htree=1 replayed=4 orphans=0\nOK_DISTRIBUTION boot=complete\n")
            self.assertEqual(storage_pattern(kind).search(line.encode())[3], b"4")
            self.assertIsNone(storage_pattern("virtio").search(line.encode()))
            validate_boot((f"OK_STORAGE scope=hardware source={kind} filesystem=fat32 mode=rw mount=/media\n"
                           "OK_DISTRIBUTION boot=complete\noksh> ").encode(), "fat32", kind)
            with contextlib.redirect_stdout(io.StringIO()):
                for expected in (kind, "virtio"):
                    code = qemu_distro.run_until_marker([sys.executable, "-c", f"print({line!r})"], 3,
                                                        require_storage=True, release=True, storage=expected)
                    self.assertEqual(code == 0, expected == kind)

    def test_refuse_alias_and_short_volume(self):
        with tempfile.TemporaryDirectory() as directory:
            disk = Path(directory) / "disk"
            disk.write_bytes(bytes(512))
            with self.assertRaises(FileExistsError):
                partition_image.pack(disk, [disk], "gpt", 512)
            with self.assertRaises(ValueError):
                partition_image.pack(disk.with_suffix(".new"), [disk], "mbr", 4096)
            self.assertEqual(disk.read_bytes(), bytes(512))


if __name__ == "__main__":
    unittest.main()
