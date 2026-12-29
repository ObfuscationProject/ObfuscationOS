"""Exercise installation with small synthetic media and the production page code."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import setup_image

CC = ["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror", "-I.", "-Ilib/gui", "-Iapps/gui/session"]


class SetupTests(unittest.TestCase):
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
            content = bytearray(16 * 4096)
            content[1080:1082] = b"\x53\xef"
            content[-4096:] = bytes(range(256)) * 16
            image.write_bytes(content)
            original = setup_image.BLOCKS
            try:
                setup_image.BLOCKS = 16
                setup_image.live(root, image)
            finally:
                setup_image.BLOCKS = original
            self.assertFalse((root / "etc/okgui/first").exists() or (root / "etc/okgui/offline").exists())
            self.assertIn("EXEC=/bin/wlinstall\n", launcher.read_text())
            payload = root / "boot/desktop"
            self.assertEqual(payload.stat().st_size, 3 * 4096)
            binary = root / "model"
            subprocess.run([*CC, "-DSETUP_BLOCKS=16", "-Ilib/netproto/include", "tests/setup/disks.c",
                            "apps/setupd/install.c", "apps/setupd/protocol.c", "lib/netproto/src/sha256.c",
                            "-Wl,--wrap=pread,--wrap=pwrite,--wrap=fstat,--wrap=fsync", "-o", binary],
                           cwd=ROOT, check=True)
            subprocess.run([binary, payload, image, root / "etc/okgui"], check=True, timeout=10)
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
            desktop, live, target = (work / name for name in ("desktop.img", "live.img", "target.img"))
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
            subprocess.run([*CC, "-DSETUP_BLOCKS=4096", "-Ilib/netproto/include", "tests/setup/volume.c",
                            "apps/setupd/install.c", "lib/netproto/src/sha256.c", "-o", binary], cwd=ROOT, check=True)
            subprocess.run([binary, tree / "boot/desktop", target], check=True, timeout=15)
            self.assertTrue(target.read_bytes()[512:] == desktop.read_bytes()[512:])
            subprocess.run(["e2fsck", "-fn", target], check=True)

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
                flags.append("-DSETUP_NO_FONTS")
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
                self.assertEqual(len(images), 52)
                for ppm in images:
                    write_png(ppm, Path(pictures) / (ppm.stem + ".png"))


if __name__ == "__main__":
    unittest.main()
