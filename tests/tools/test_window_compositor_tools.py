"""The window compositor's tooling: its build's admission, the guest gate's
reading of the trace and of screenshots, and (with a kernel checkout) the
drawing model. No guest or cross compiler is needed here."""
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "scripts"), str(ROOT / "tests/tools")]
import build_compositor as wl  # noqa: E402
import build_window_compositor as build  # noqa: E402
import kernel_checkout  # noqa: E402
import test_window_compositor as gate  # noqa: E402
import test_window_compositor_model as model  # noqa: E402

LINE = ("OK_WINDOW_COMPOSITOR frame=7 desktop=2 cursor=4 pointer=300,200 damage=960 "
        "windows=1:64,64,40x30fkm;2:-5,-6,10x20;9:1,2,3x4fe; end\n")


class TraceTests(unittest.TestCase):
    def test_frame_line(self):
        frame = gate.parse_frame(gate.FRAME.search(LINE))
        self.assertEqual((frame["frame"], frame["desktop"], frame["cursor"], frame["pointer"], frame["damage"]),
                         (7, 2, 4, (300, 200), 960))
        self.assertEqual([w["window"] for w in frame["windows"]], [1, 2, 9])
        self.assertEqual(frame["windows"][0], {"window": 1, "x": 64, "y": 64, "width": 40, "height": 30,
                                               "framed": True, "focused": True, "maximized": True, "empty": False})
        self.assertTrue(frame["windows"][2]["empty"])
        self.assertEqual((frame["windows"][1]["x"], frame["windows"][1]["framed"]), (-5, False))


class ScreenTests(unittest.TestCase):
    """check_screen() accepts a screen drawn here and no other pixel."""

    def setUp(self):
        self.frame = {"pointer": (600, 400), "windows": [
            {"window": 1, "x": 100, "y": 100, "width": 60, "height": 50, "framed": True, "maximized": False},
            {"window": 2, "x": -10, "y": 90, "width": 40, "height": 30, "framed": False, "maximized": False}]}
        self.programs = {1: {"base": 0xA04040, "width": 60, "height": 50, "mark": 3},
                         2: {"base": 0x4040A0, "width": 40, "height": 30, "mark": 0}}
        width, height = gate.MODE
        self.pixels = bytearray(gate.THEME["INK"].to_bytes(3, "big") * (width * height))
        for item in self.frame["windows"]:
            for y in range(item["height"]):
                row = gate.pattern_row(self.programs[item["window"]], y, item["width"], item["height"])
                for x, colour in enumerate(row):
                    if item["x"] + x >= 0:
                        self.put(item["x"] + x, item["y"] + y, colour)

    def put(self, x, y, colour):
        at = (y * gate.MODE[0] + x) * 3
        self.pixels[at:at + 3] = colour.to_bytes(3, "big")

    def check(self):
        return gate.check_screen(bytes(self.pixels), self.frame, self.programs)

    def test_exact_screen(self):
        # All but the pointer's square and the frame with its shadow.
        self.assertEqual(self.check(), 640 * 480 - 32 * 32 - ((60 + 4 + 5) * (50 + 30 + 4 + 5) - 60 * 50))

    def test_frame_and_pointer_are_not_compared(self):
        self.put(99, 120, 0)
        self.put(600, 400, 0xFFFFFF)
        self.check()

    def test_every_other_pixel_is(self):
        for x, y in ((0, 0), (639, 479), (100, 100), (159, 149), (0, 95), (29, 119), (170, 100)):
            with self.subTest(x=x, y=y):
                self.setUp()
                self.put(x, y, 0x123456)
                with self.assertRaises(RuntimeError):
                    self.check()

    def test_size_differs(self):
        self.programs[1]["width"] = 61
        with self.assertRaises(RuntimeError):
            self.check()


class AdmissionTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        files = {}
        for name in [f"stage/bin/{p}" for p in build.PROGRAMS] + [f"stage/share/fonts/okgui/{f}" for f in build.FONTS]:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"\x7fELF\x02\x01\x01\x03" + name.encode())
            files[name] = wl.digest(path)
        self.manifest = {"schema_version": build.SCHEMA, "name": "window-compositor", "architecture": "x86_64",
                         "mode": "debug", "status": "built-not-executed", "files": files}

    def admit(self, arch="x86_64", mode="debug", pin=None):
        (self.root / "manifest.json").write_text(json.dumps(self.manifest))
        return build.admit(self.root, pin, arch, mode)

    def test_complete_build(self):
        self.assertEqual(self.admit()["files"], self.manifest["files"])
        self.assertTrue(self.admit(pin=wl.digest(self.root / "manifest.json")))

    def test_refusals(self):
        with self.assertRaises(ValueError):
            self.admit(arch="aarch64")
        with self.assertRaises(ValueError):
            self.admit(mode="release")
        with self.assertRaises(ValueError):
            self.admit(pin="0" * 64)
        for field, value in (("status", "build-failed"), ("name", "compositor"), ("schema_version", 0)):
            with self.subTest(field=field):
                kept = self.manifest[field]
                self.manifest[field] = value
                with self.assertRaises(ValueError):
                    self.admit()
                self.manifest[field] = kept
        program = self.root / "stage/bin/window-compositor"
        program.write_bytes(program.read_bytes() + b"x")
        with self.assertRaises(ValueError):
            self.admit()

    def test_missing_file_and_personality(self):
        name = "stage/bin/window-probe"
        (self.root / name).write_bytes(b"\x7fELF\x02\x01\x01\x00")
        self.manifest["files"][name] = wl.digest(self.root / name)
        with self.assertRaises(ValueError):
            self.admit()
        del self.manifest["files"][name]
        with self.assertRaises(ValueError):
            self.admit()

    def test_sources_exist(self):
        self.assertIn("apps/window-compositor/main.cpp", build.source_hashes())


@unittest.skipUnless(shutil.which("g++"), "needs a host C++ compiler")
class ModelTests(unittest.TestCase):
    @kernel_checkout.requires_checkout
    def test_drawing(self):
        self.assertIn("WINDOW_COMPOSITOR_MODEL_PASS", model.run(kernel_checkout.INCLUDE, sanitize=True))


if __name__ == "__main__":
    unittest.main()
