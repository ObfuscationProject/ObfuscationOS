"""Hosted desktop models, with the two frame geometries."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCES = ["tests/desktop/monitor_tests.c", "apps/gui/taskmgr/tasks.c",
           "apps/gui/settings/prefs.c", "apps/gui/desktop/popups.c",
           "apps/passwd/client.c", "apps/admind/protocol.c"]
SOURCES += [f"lib/gui/{unit}.c" for unit in
            ("names", "fileio", "secret", "widget", "keymap", "edit", "preedit", "utf8", "wallpaper", "canvas")]
FLAGS = ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O1", "-Wall", "-Wextra", "-Werror",
         "-Wno-unused-parameter", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
         "-Ilib/gui", "-Iapps/gui/desktop", "-Iapps/gui/taskmgr", "-Iapps/gui/settings", "-Iapps/gui/session"]


class MonitorModels(unittest.TestCase):
    def test_local_io(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "local"
            subprocess.run(["cc", *FLAGS, "tests/desktop/monitor_io_tests.c", "apps/gui/desktop/popups.c",
                            "lib/gui/utf8.c", "-o", binary], cwd=ROOT, check=True)
            subprocess.run([binary], cwd=directory, check=True, timeout=10)

    def test_settings_controls(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "settings"
            subprocess.run(["cc", *FLAGS, "tests/desktop/settings_control_tests.c", "lib/gui/names.c", "lib/gui/fileio.c",
                            "lib/gui/report.c", "lib/gui/canvas.c", "-o", binary], cwd=ROOT, check=True)
            subprocess.run([binary], cwd=directory, check=True, timeout=10)

    def test_monitor(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "monitor"
            for mode in ([], ["-DOK_GUI_NATIVE", "-DOK_GUI_SERVER_FRAME"]):
                subprocess.run(["cc", *FLAGS, *mode, *SOURCES, "-o", binary], cwd=ROOT, check=True)
                subprocess.run([binary], cwd=directory, check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
