"""Exercise the raw recovery geometry at both filesystem widths."""
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]


class RecoveryDisk(unittest.TestCase):
    def test_geometry_and_rounding(self):
        subprocess.run(["c++", "-std=c++23", "-ffreestanding", "-fsyntax-only", "-Wall", "-Wextra", "-Werror",
                        "-I", ROOT, ROOT / "tests/packages/recovery_geometry.cpp"], check=True)
