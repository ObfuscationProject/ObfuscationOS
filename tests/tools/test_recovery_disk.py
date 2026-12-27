"""Exercise the raw recovery geometry at both filesystem widths."""
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]


class RecoveryDisk(unittest.TestCase):
    def test_package_mount_policy(self):
        rules = (ROOT / "xmake/arch.lua").read_text().split("function add_ok_root_timestamps(", 1)[1].split("\nend", 1)[0]
        self.assertIn('get_config("packages_build")', rules)
        self.assertIn('add_defines("OK_MAINTAINED_ROOT=1")', rules)
        self.assertIn("add_ok_root_timestamps(desktop_session)", (ROOT / "xmake/targets.lua").read_text())
        self.assertIn("add_ok_root_timestamps(true)", (ROOT / "xmake/packages.lua").read_text())
        storage = (ROOT / "modules/boot/storage.cpp").read_text()
        self.assertLess(storage.index("if (!maintained)"), storage.index("OK_RECOVERY target=/target"))

    def test_geometry_and_rounding(self):
        subprocess.run(["c++", "-std=c++23", "-ffreestanding", "-fsyntax-only", "-Wall", "-Wextra", "-Werror",
                        "-I", ROOT, ROOT / "tests/packages/recovery_geometry.cpp"], check=True)
