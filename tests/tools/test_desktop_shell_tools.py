"""The desktop shell's data and marker parsing: the launcher's entries, the
generated icons, the glyphs its Chinese text needs, and what the hosted
session test and the guest gate share (scripts/desktop_shell.py). No guest,
compiler or font is needed; the hosted model test is
tests/desktop/run_shell_tests.py and the guest gate
scripts/test_desktop_shell.py."""

from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "scripts"))
import build_desktop  # noqa: E402
import desktop_shell as shell  # noqa: E402

ENTRIES = ROOT / "apps/gui/entries"
SHELL_SOURCES = [path for name in ("greeter", "desktop", "settings", "packages")
                 for path in sorted((ROOT / "apps/gui" / name).glob("*.c"))]


class EntryTests(unittest.TestCase):
    """docs/plans/DESKTOP_CONTRACT.md, "Desktop entries"."""

    def entries(self):
        for path in sorted(ENTRIES.iterdir()):
            fields = dict(line.split("=", 1) for line in path.read_text().splitlines() if line and line[0] != "#")
            yield path, fields

    def test_first_account_hints(self):
        greeter = (ROOT / "apps/gui/greeter/greeter.c").read_text()
        for hint in ("US keyboard", "Passwords use 1–128 ASCII characters", "1–31 characters", "Start with a-z or _",
                     "then a-z, 0-9, _ or -", "Password too long", "Ctrl+U"):
            self.assertIn(hint, greeter)

    def test_format(self):
        registry = {line.split("\t")[0] for line in
                    (ROOT / "apps/gui/names/names.tsv").read_text().splitlines() if line and line[0] != "#"}
        orders = []
        for path, fields in self.entries():
            with self.subTest(path.name):
                self.assertEqual(path.name, fields["ID"] + ".desktop")
                self.assertRegex(fields["ID"], r"^[a-z0-9-]+$")
                self.assertLessEqual(set(fields), {"ID", "EXEC", "NAME_KEY", "ORDER", "ICON", "APP_ID"})
                self.assertRegex(fields["EXEC"], r"^/[!-~]+( [!-~]+)*$")
                self.assertIn(fields["NAME_KEY"], registry)
                self.assertIn(f'"{fields.get("ICON", fields["NAME_KEY"])}"', (ROOT / "lib/gui/icons.c").read_text())
                orders.append(int(fields["ORDER"]))
        self.assertEqual(len(orders), len(set(orders)))

    def test_every_program_has_an_entry(self):
        # The greeter, the desktop and the command-line tools are not launched from the menu.
        launched = {fields["EXEC"].split()[0] for _, fields in self.entries()}
        hidden = {"wlgreeter", "wldesktop", "desktop-settings", "admin", "passwd", "diskctl", "disk-worker", "wlime"}
        built = {f"/bin/{name}" for name in build_desktop.PROGRAMS if name not in hidden}
        installer = (ROOT / "apps/gui/installer/installer.desktop").read_text().splitlines()
        self.assertIn("EXEC=/bin/wlinstall", installer)
        self.assertNotIn("/bin/wlinstall", launched)
        self.assertEqual(built, launched | {"/bin/wlinstall"})
        self.assertIn("/bin/wldisks", launched)
        self.assertEqual(len(build_desktop.launcher_files()), 15)


class SourceTests(unittest.TestCase):
    def test_native_ci_runs_standalone_gate(self):
        workflow = (ROOT / ".github/workflows/ci.yml").read_text()
        native = workflow.split("\n  desktop-native:")[1].split("\n  desktop-guest:")[0]
        self.assertIn("python3 -B scripts/test_desktop_shell.py", native)
        self.assertIn("--out build/desktop/gate-shell", native)
        self.assertIn("build/desktop/gate-shell", native.split("actions/upload-artifact")[-1])

    def test_icons_are_generated(self):
        done = subprocess.run([sys.executable, "-B", str(ROOT / "tools/desktop/icons.py"), "--check"],
                              capture_output=True, text=True)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_chinese_text_has_glyphs(self):
        fonts = build_desktop.codepoint_sets()
        have = {point for points in fonts.values() for point in points}
        sources = sorted((ROOT / "apps/gui").glob("*/*.c")) + sorted((ROOT / "lib/gui").glob("*.c"))
        sources += [ROOT / "apps/time/zone.h", ROOT / "lib/gui/shortcuts.h", *sorted((ROOT / "apps/gui").glob("*/*.h"))]
        for path in sources + sorted((ROOT / "apps/passwd").glob("*.c")):
            code = re.sub(r"/\*.*?\*/", "", path.read_text(), flags=re.S)
            missing = {char for char in code if ord(char) > 0x7E and ord(char) not in have}
            if path == ROOT / "apps/gui/terminal/vt.c":
                # The cell renderer draws these DEC graphics itself.
                missing -= set("␉␌␍␊␤␋⎺⎻⎼⎽")
            self.assertEqual(missing, set(), path)

    def test_the_seal_is_in_the_bold_face(self):
        # The greeter and the panel draw it with the CJK face's bold subset.
        self.assertTrue(set(map(ord, "哄蒙")) <= {p for points in build_desktop.codepoint_sets().values() for p in points})

    def test_no_password_reaches_a_marker(self):
        # gui_report never prints a secret's bytes, or its length.
        for path in SHELL_SOURCES + [ROOT / "lib/gui/secret.c", ROOT / "apps/gui/session/client.c"]:
            for call in re.findall(r"(?:gui_report|gui_message|printf|perror)\((.*?)\);", path.read_text(), re.S):
                self.assertNotRegex(call, r"secret(?:->|\.)|password\.|again\.", path)


PANEL = ("OK_DESKTOP frame=3 surface=panel size=1024x34 digest=0x0000000a locale=1 style=0 time=11-22-2-2-7 net=2 "
         "im=- open=0 first=0 tasks=2 1:1:6f72672e78:e7bb88 2:0:-:-")
GREETER = ("OK_GREETER frame={} secret={} digest={} mode={} message=none confirm=0 busy=0 running=0 elapsed=0 caps=0 "
           "user=0 users=1 focus=0")


class MarkerTests(unittest.TestCase):
    def test_stable_screen_difference_is_final(self):
        import test_desktop_shell as gate
        guest = Mock(out=ROOT)
        frame = Mock(line="stable")
        with patch.object(shell, "frames", return_value=[frame]), patch.object(shell, "run_reference"), \
                patch.object(shell, "compare_screen", side_effect=AssertionError("mismatch")) as compare:
            with self.assertRaisesRegex(AssertionError, "mismatch"):
                gate.Guest.screen(guest, "sample", {"panel": (0, 0)}, [])
            compare.assert_called_once()

    def test_frames(self):
        text = "\n".join(["OK_DESKTOP ready", PANEL, GREETER.format(1, "empty", "0x0000000b", "login"), PANEL[:40]])
        frames = shell.frames(text, None, (1024, 768))
        self.assertEqual([(f.surface, f.size, f.digest) for f in frames],
                         [("panel", (1024, 34), "0x0000000a"), ("greeter", (1024, 768), "0x0000000b")])
        self.assertTrue(frames[0].line.startswith("panel 1024x34 0x0000000a locale=1 "))
        self.assertTrue(frames[1].line.startswith("greeter 1024x768 0x0000000b mode=login "))
        self.assertEqual(shell.tasks(frames[0].line), [("org.x", 1), ("", 0)])

    def test_a_password_frame_carries_no_digest(self):
        # A digest of a frame with dots would tell the password's length.
        self.assertEqual(shell.frames(GREETER.format(1, "filled", "-", "login"), "greeter")[0].digest, "-")
        for secret, digest in (("filled", "0x0000000b"), ("empty", "-")):
            with self.assertRaises(ValueError):
                shell.frames(GREETER.format(1, secret, digest, "login"), "greeter")

    def test_compare_screen(self):
        def ppm(path, width, height, pixels):
            path.write_bytes(b"P6\n%d %d\n255\n" % (width, height) + bytes(pixels))
            return path

        with tempfile.TemporaryDirectory() as scratch:
            work = Path(scratch)
            screen = ppm(work / "s.ppm", 60, 2, [9] * 360)
            same = ppm(work / "a.ppm", 2, 1, [9] * 6)
            shell.compare_screen(screen, [(same, (3, 1))], None)
            other = ppm(work / "b.ppm", 2, 1, [9, 9, 9, 7, 7, 7])
            with self.assertRaises(AssertionError):
                shell.compare_screen(screen, [(other, (3, 1))], None)
            shell.compare_screen(screen, [(other, (3, 1))], (4, 1))  # under the pointer
            with self.assertRaises(AssertionError):
                shell.compare_screen(screen, [(other, (3, 1))], (50, 1))
            shell.compare_screen(screen, [(other, (3, 1)), (same, (4, 1))], None)  # under a later surface
            clear = ppm(work / "c.ppm", 2, 1, [9, 9, 9, 0, 0, 0])
            shell.compare_screen(screen, [(clear, (3, 1))], None)
            shell.write_png(screen, work / "s.png")
            self.assertEqual((work / "s.png").read_bytes()[:8], b"\x89PNG\r\n\x1a\n")


if __name__ == "__main__":
    unittest.main()
