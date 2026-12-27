"""Interleave actual okgui saves around the atomic replacement."""
import fcntl
import os
from pathlib import Path
import select
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
IO_TIMEOUT = 30  # A host file or directory sync can stall on a busy disk.


class SettingsWriters(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(build.cleanup)
        cls.writer = Path(build.name) / "writer"
        subprocess.run(["cc", "-std=gnu11", "-O1", "-ffunction-sections", "-fdata-sections",
                        "-Wl,--gc-sections,--wrap=fsync,--wrap=renameat,--wrap=write,--wrap=flock", "-Ilib/gui",
                        "tests/desktop/settings_writers.c", "lib/gui/names.c", "lib/gui/fileio.c",
                        "lib/gui/report.c", "lib/gui/wallpaper.c", "-o", cls.writer], cwd=ROOT, check=True)

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.path = Path(work.name) / "settings"
        self.path.write_text("# keep\nnames = plain\nlocale = zh\n")
        self.env = dict(os.environ, OKGUI_SETTINGS=str(self.path))

    def pause(self, phase, *args):
        proc = subprocess.Popen([self.writer, *args], env=dict(self.env, PAUSE_AT=phase),
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.addCleanup(self.stop, proc)
        self.assertTrue(select.select([proc.stdout], [], [], IO_TIMEOUT)[0])
        self.assertEqual(proc.stdout.readline().strip(), phase)
        return proc

    def stop(self, proc):
        if proc.poll() is None:
            proc.kill()
        proc.communicate(timeout=IO_TIMEOUT)

    def resume(self, proc):
        proc.communicate("go\n", timeout=IO_TIMEOUT)
        self.assertEqual(proc.returncode, 0)

    def test_long_paths(self):
        directory = self.path.parent
        long_parent = directory / ("p" * 236)
        long_parent.mkdir()
        for name in ("x" * 242, long_parent.name + "/short"):
            with self.subTest(name=name):
                path = directory / name
                path.write_text("old")
                subprocess.run([self.writer, "file", "new"], cwd=directory,
                               env=dict(self.env, OKGUI_SETTINGS=name), check=True, timeout=IO_TIMEOUT)
                self.assertEqual(path.read_text(), "new")

    def test_temporary_collision(self):
        subprocess.run([self.writer, "collision"], cwd=self.path.parent, env=self.env, check=True, timeout=IO_TIMEOUT)
        self.assertEqual((self.path.parent / "other").read_text(), "new")

    def test_exclusive_temporaries(self):
        first = self.pause("closed", "file", "first")
        other = self.pause("opened", "file", "second")
        self.resume(first)
        self.assertEqual(self.path.read_text(), "first")
        self.stop(other)
        self.assertEqual(self.path.read_text(), "first")

    def test_invalid_retained_setting(self):
        for bad, key, value, repair in (("locale", "names", "fun", "en"),
                                         ("names", "locale", "zh", "plain")):
            with self.subTest(bad=bad):
                old = f"# keep\n{bad} = invalid\n"
                self.path.write_text(old)
                rejected = subprocess.run([self.writer, key, value], env=self.env, capture_output=True, timeout=IO_TIMEOUT)
                self.assertEqual(rejected.returncode, 1)
                self.assertEqual(self.path.read_text(), old)
                subprocess.run([self.writer, bad, repair], env=self.env, check=True, timeout=IO_TIMEOUT)
                self.assertEqual(self.path.read_text(), f"# keep\n{bad} = {repair}\n")

    def test_window_and_cli(self):
        window = self.pause("closed", "window")
        with Path(str(self.path) + ".lock").open("r") as lock:
            with self.assertRaises(BlockingIOError):
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        cli = self.pause("locking", "names", "fun")
        self.resume(window)
        self.resume(cli)
        self.assertEqual(set(self.path.read_text().splitlines()),
                         {"# keep", "names = fun", "locale = zh", "wallpaper = paper"})

    def test_window_save_errors(self):
        subprocess.run([self.writer, "recover"], env=self.env, check=True, timeout=IO_TIMEOUT)
        self.assertEqual(set(self.path.read_text().splitlines()),
                         {"# keep", "names = fun", "locale = zh", "wallpaper = paper"})

    def test_interrupted_holder(self):
        for phase in ("opened", "closed", "renamed"):
            with self.subTest(phase=phase):
                self.stop(self.pause(phase, "window"))
                subprocess.run([self.writer, "locale", "auto"], env=self.env, check=True, timeout=IO_TIMEOUT)
                saved = self.path.read_text()
                self.assertNotIn("locale", saved)
                self.assertIn("names = plain", saved)
                self.assertEqual("wallpaper = paper" in saved, phase == "renamed")


if __name__ == "__main__":
    unittest.main()
