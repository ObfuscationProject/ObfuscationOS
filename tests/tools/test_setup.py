"""Exercise installation with small synthetic media and the production page code."""
from pathlib import Path
import os
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import setup_image
from partition_image import pack

CC = ["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror", "-I.", "-Ilib/gui", "-Iapps/gui/session"]


WRITER = ["apps/setupd/install.c", "apps/setupd/partition.c", "apps/setupd/volume.c", "lib/netproto/src/sha256.c"]


def build_disk_model(binary, blocks):
    subprocess.run([*CC, "-O2", f"-DSETUP_BLOCKS={blocks}", "-Ilib/netproto/include", "tests/setup/disks.c",
                    *WRITER, "apps/setupd/protocol.c",
                    "-Wl,--wrap=pread,--wrap=pwrite,--wrap=fstat,--wrap=fsync", "-o", binary],
                   cwd=ROOT, check=True)


class SetupTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("mke2fs") and shutil.which("e2fsck"), "needs e2fsprogs")
    def test_commit_checks_both_tables_after_volume_writes(self):
        from mkext4 import FORMATS
        with tempfile.TemporaryDirectory() as scratch:
            work = Path(scratch)
            seed, payload, target, binary = (work / n for n in ("seed", "payload", "target", "model"))
            subprocess.run(["mke2fs", "-qt", "ext4", "-b", "4096", "-I", "256", "-O", FORMATS["journalled"],
                            "-J", "size=4", "-m", "0", seed, "64M"], check=True)
            setup_image.pack(seed, payload)
            build_disk_model(binary, setup_image.BLOCKS)
            subprocess.run([binary, payload, target], check=True, timeout=25)
            offset = setup_image.installed_offset(target, 4096, None, 129 * 1024**2)
            # Preserve holes when extracting the production-size seed's expanded volume.
            volume = work / "volume"
            with target.open("rb") as disk, volume.open("xb") as out:
                disk.seek(offset)
                for _ in range(129):
                    block = disk.read(1024**2)
                    if block == bytes(1024**2):
                        out.seek(len(block), 1)
                    else:
                        out.write(block)
                out.truncate()
            subprocess.run(["e2fsck", "-fn", volume], check=True)

    def test_image_protocol_and_disk_faults(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            for name in ("bin", "boot", "etc", "usr/share/applications"):
                (root / name).mkdir(parents=True)
            for name in ("init", "bin/wlgreeter", "bin/wldesktop", "bin/wlinstall", "bin/netd", "bin/setupd"):
                (root / name).touch()
            services = root / "etc/services.conf"
            services.write_bytes((ROOT / "config/services-desktop.conf").read_bytes())
            setup_image.prepare(root)
            self.assertIn("service setupd simple /bin/setupd - 0 0", services.read_text())
            self.assertTrue((root / "etc/okgui/first").is_file() and (root / "etc/okgui/offline").is_file())
            launcher = root / "usr/share/applications/installer.desktop"
            self.assertFalse(launcher.exists())
            image = root / "desktop.img"
            # Minimal single-group seed for fault tests without e2fsprogs.
            content = bytearray(2048 * 4096)
            for offset, value in ((0, 128), (4, 2048), (24, 2), (32, 32768), (40, 128), (88, 256),
                                  (92, 0x24), (96, 0x42), (100, 0x403), (224, 8)):
                struct.pack_into("<I", content, 1024 + offset, value)
            struct.pack_into("<III", content, 4096, 2, 3, 4)
            content[2 * 4096 + 255] = 128
            inode = 4 * 4096 + 7 * 256
            struct.pack_into("<IIIIII", content, inode + 40, 0x1f30a, 4, 0, 0, 1024, 20)
            struct.pack_into("<H", content, inode + 128, 32)
            struct.pack_into(">II", content, 20 * 4096, 0xc03b3998, 4)
            content[1080:1082] = b"\x53\xef"
            content[-4096:] = bytes(range(256)) * 16
            image.write_bytes(content)
            original = setup_image.BLOCKS
            try:
                setup_image.BLOCKS = 2048
                setup_image.live(root, image)
            finally:
                setup_image.BLOCKS = original
            self.assertFalse((root / "etc/okgui/first").exists() or (root / "etc/okgui/offline").exists())
            self.assertIn("EXEC=/bin/wlinstall\n", launcher.read_text())
            payload = root / "boot/desktop"
            self.assertEqual(payload.stat().st_size, 7 * 4096)
            guard = root / "old"
            guard.write_bytes(b"Z" * 4096)
            gaps = [root / f"gap-{n}" for n in (512, 4096)]
            for path, sector in zip(gaps, (512, 4096)):
                pack(path, [guard], "gpt", sector, free_mib=513)
            binary = root / "model"
            build_disk_model(binary, 2048)
            subprocess.run([binary, payload, root / "etc/okgui", root / "new512", root / "new4096", *gaps],
                           check=True, timeout=30)
            for sector, path in zip((512, 4096), gaps):
                self.assertEqual(setup_image.installed_offset(path, sector, "gap", 513 * 1024**2), 2 * 1024**2)
                self.assertEqual(setup_image.installed_offset(root / f"new{sector}", sector, None, 513 * 1024**2),
                                 1024**2)
            setup_image.mark(image)
            self.assertEqual(image.read_bytes()[:10], b"OK-LIVE-1\0")
            with self.assertRaises(ValueError):
                setup_image.mark(image)

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("mke2fs", "e2fsck", "debugfs")), "needs e2fsprogs")
    def test_journalled_install(self):
        with tempfile.TemporaryDirectory() as scratch:
            work = Path(scratch)
            tree = work / "tree"
            for name in ("bin", "boot", "etc", "usr/share/applications"):
                (tree / name).mkdir(parents=True)
            for name in ("init", "bin/wlgreeter", "bin/wldesktop", "bin/wlinstall", "bin/setupd"):
                (tree / name).write_bytes(b"fixture")
                (tree / name).chmod(0o755)
            (tree / "etc/services.conf").write_bytes((ROOT / "config/services-desktop.conf").read_bytes())
            from stage_rootfs import ACCOUNT_DATABASE_SEED
            (tree / "etc/accounts.db").write_bytes(ACCOUNT_DATABASE_SEED)
            setup_image.prepare(tree)
            desktop, live = work / "desktop.img", work / "live.img"
            mkext4 = [sys.executable, "-B", ROOT / "tools/mkext4.py", "--root", tree,
                      "--format", "journalled", "--size", "16M", "--out"]
            subprocess.run([*mkext4, desktop], check=True)
            old = setup_image.BLOCKS
            try:
                setup_image.BLOCKS = 4096
                setup_image.live(tree, desktop)
            finally:
                setup_image.BLOCKS = old
            subprocess.run([*mkext4, live], check=True)
            setup_image.mark(live)
            subprocess.run(["e2fsck", "-fn", live], check=True)
            binary = work / "install"
            subprocess.run([*CC, "-O2", "-DSETUP_BLOCKS=4096", "-Ilib/netproto/include", "tests/setup/volume.c",
                            *WRITER, "-o", binary], cwd=ROOT, check=True)
            for mib, journal in ((128, 4), (129, 4), (513, 8), (2048, 16), (131073, 32)):
                with self.subTest(mib=mib):
                    target = work / f"target-{mib}"
                    subprocess.run([binary, tree / "boot/desktop", target, str(mib)], check=True, timeout=20)
                    self.assertLess(target.stat().st_blocks * 512, (journal + 5) * 1024**2)
                    subprocess.run(["e2fsck", "-fn", target], check=True, timeout=45)
                    if mib == 128:
                        setup_image.verify(desktop, target)
                    data = subprocess.check_output(["debugfs", "-R", "cat /bin/wlinstall", target])
                    self.assertEqual(data, b"fixture")
                    stat = subprocess.check_output(["debugfs", "-R", "stat <8>", target], text=True)
                    self.assertIn(f"Size: {journal * 1024**2}", stat)

    def test_boot_profiles(self):
        scripts = ROOT / "scripts"
        sys.path.insert(0, str(scripts))
        try:
            runner = runpy.run_path(str(scripts / "test_setup.py"))["SetupGuest"]
        finally:
            sys.path.remove(str(scripts))
        profiles = {"i386": "ide", "x86_64": "ide", "aarch64": "cortex-a57", "arm32": "cortex-a15",
                    "rv64": "-bios", "rv32": "-bios", "loongarch64": "virt", "mips": "malta",
                    "mips64": "MIPS64R2-generic", "ppc": "e500v2_v22"}
        for arch, start in profiles.items():
            args = SimpleNamespace(arch=arch, qemu=Path("q"), setup_kernel=Path("setup/kernel.bin"),
                                   kernel=Path("distro/kernel.bin"), storage="nvme", sector_size=4096)
            for stage, drive in (("live", "targetdisk"), ("installed", "fsdisk")):
                guest = SimpleNamespace(label=stage, out=Path("output"))
                cmd, _ = runner.machine(guest, args, Path("disk.img"), Path("qmp"))
                self.assertIn(f"nvme-ns,bus=controller,drive={drive},logical_block_size=4096,physical_block_size=4096", cmd)
                kernel = (args.setup_kernel if stage == "live" else args.kernel).resolve()
                if start == "ide":
                    self.assertIn(f"file={kernel},format=raw,if=ide,snapshot=on", cmd)
                else:
                    self.assertEqual(cmd[cmd.index("-kernel") + 1], str(kernel))
                    self.assertIn(start, cmd)

    def test_pages(self):
        with tempfile.TemporaryDirectory() as scratch:
            binary = Path(scratch) / "pages"
            build = os.environ.get("OK_TEST_DESKTOP_HOST")
            args = [binary]
            pictures = os.environ.get("OK_SETUP_PICTURES")
            flags = ["-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"]
            if build:
                flags.extend(["apps/gui/greeter/greeter.c", "apps/gui/session/client.c"])
                libraries = Path(build) / "lib"
                flags.extend(libraries / lib for lib in ("libokgui.a", "libharfbuzz.a", "libfreetype.a"))
                flags.extend(["-lm", "-pthread"])
                args.append(Path(build) / "stage/share/fonts/okgui")
                if pictures:
                    args.append(scratch)
            else:
                if pictures:
                    self.fail("set OK_TEST_DESKTOP_HOST to render setup pictures")
                flags.extend(["-DSETUP_NO_FONTS", "lib/gui/names.c", "lib/gui/fileio.c"])
            subprocess.run([*CC, "tests/setup/pages.c", "apps/gui/installer/flow.c", "apps/gui/installer/client.c",
                            "apps/gui/installer/view.c", "lib/gui/keymap.c", *flags, "-o", binary], cwd=ROOT, check=True)
            subprocess.run(args, env=dict(os.environ, HOME=scratch), check=True, timeout=45)
            if pictures:
                sys.path.insert(0, str(ROOT / "scripts"))
                try:
                    from desktop_shell import write_png
                finally:
                    sys.path.pop(0)
                Path(pictures).mkdir(parents=True, exist_ok=True)
                images = sorted(Path(scratch).glob("*.ppm"))
                self.assertEqual(len(images), 64)
                for ppm in images:
                    write_png(ppm, Path(pictures) / (ppm.stem + ".png"))


if __name__ == "__main__":
    unittest.main()
