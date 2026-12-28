"""The window compositor's tooling: its build's admission, the guest gate's
reading of the trace and of screenshots, and (with an SDK) the
drawing model. No guest or cross compiler is needed here."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "scripts"), str(ROOT / "tests/tools")]
import build_compositor as wl  # noqa: E402
import build_window_compositor as build  # noqa: E402
import package_window_compositor_fixture as package  # noqa: E402
import test_kernel_sdk as fixtures  # noqa: E402
import test_window_compositor as gate  # noqa: E402
import test_window_compositor_model as model  # noqa: E402

LINE = ("OK_WINDOW_COMPOSITOR frame=7 desktop=2 cursor=4 pointer=300,200 damage=960 "
        "windows=1:64,64,40x30fkm;2:-5,-6,10x20;9:1,2,3x4fe; end\n")


class TraceTests(unittest.TestCase):
    def setUp(self):
        self.guest = gate.Guest(None, ROOT, 100)
        self.guest.serial.extend(LINE.encode())
        self.now = 0.0
        clock = patch.object(gate.time, "monotonic", side_effect=lambda: self.now)
        clock.start()
        self.addCleanup(clock.stop)

    def pump(self, seconds):
        self.now += seconds
        return False

    def test_click_damage(self):
        self.guest.pump = self.pump
        self.guest.click = lambda: None
        before = self.guest.frames()[0]
        prefix = (LINE + "OK_WINDOW_PROBE program=B button=272 state=1 at=100,80\n"
                  "OK_WINDOW_PROBE program=B button=272 state=0 at=100,80\n"
                  "OK_WINDOW_PROBE program=B presented=240x160 mark=1\n")
        self.guest.serial = bytearray(prefix.replace("state=0", "state=1").encode())
        with self.assertRaisesRegex(RuntimeError, "button states"):
            self.guest.click_redraw(before)
        for damages in ([960], [0, 960, 0], [0], [960, 100], [961], [480, 480]):
            with self.subTest(damages=damages):
                self.now = 0.0
                frames = "".join(LINE.replace("frame=7", f"frame={n}").replace("damage=960", f"damage={area}")
                                 for n, area in enumerate(damages, 8))
                self.guest.serial = bytearray((prefix + frames).encode())
                if damages.count(960) != 1 or sum(damages) != 960:
                    with self.assertRaises(RuntimeError):
                        self.guest.click_redraw(before)
                else:
                    self.assertEqual(self.guest.click_redraw(before)["frame"], 7 + len(damages))

    def test_settled_deadline(self):
        def noisy(seconds):
            self.assertLess(self.now, 61)
            self.now += min(0.1, seconds)
            return True

        self.guest.pump = noisy
        with self.assertRaisesRegex(RuntimeError, "timeout"):
            self.guest.settled(lambda _: True, "quiet")
        self.assertEqual(self.now, 60)
        self.guest.deadline = self.now + 0.25
        self.guest.pump = self.pump
        with self.assertRaisesRegex(RuntimeError, "timeout"):
            self.guest.settled(lambda _: True, "quiet")
        self.assertEqual(self.now, self.guest.deadline)

    def test_ci_uploads_guest_receipts(self):
        workflow = (ROOT / ".github/workflows/ci.yml").read_text()
        upload = workflow.split("- name: Upload build manifests and guest receipts")[1].split("\n      - ")[0]
        self.assertIn("build/desktop/gate-window-compositor", upload.split())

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
        width, height = gate.MODE
        self.assertEqual(self.check(), width * height - 32 * 32 - ((60 + 4 + 5) * (50 + 30 + 4 + 5) - 60 * 50))

    def test_frame_and_pointer_are_not_compared(self):
        self.put(99, 120, 0)
        self.put(600, 400, 0xFFFFFF)
        self.check()

    def test_every_other_pixel_is(self):
        last = (gate.MODE[0] - 1, gate.MODE[1] - 1)
        for x, y in ((0, 0), last, (100, 100), (159, 149), (0, 95), (29, 119), (170, 100)):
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
        self.root = Path(self.directory.name) / "build"
        files = {}
        for name in [f"stage/bin/{p}" for p in build.PROGRAMS] + [f"stage/share/fonts/okgui/{f}" for f in build.FONTS]:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"\x7fELF\x02\x01\x01\x03" + name.encode())
            files[name] = wl.digest(path)
        self.manifest = {"schema_version": build.SCHEMA, "name": "window-compositor", "architecture": "x86_64",
                         "kernel_sdk_abi": 103, "window_version": 3,
                         "mode": "debug", "status": "built-not-executed", "files": files, **build.build_inputs()}

    def admit(self, arch="x86_64", mode="debug", pin=None):
        (self.root / "manifest.json").write_text(json.dumps(self.manifest))
        return build.admit(self.root, pin, arch, mode)

    def test_window_contract(self):
        for key, value in (("kernel_sdk_abi", 102), ("window_version", 2), ("window_version", None)):
            saved = self.manifest[key]
            self.manifest[key] = value
            with self.subTest(key=key, value=value), self.assertRaisesRegex(ValueError, "window interface"):
                self.admit()
            self.manifest[key] = saved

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
        kept = self.manifest["sources"]
        self.manifest["sources"] = {**kept, "tools/ports.py": "0" * 64}
        with self.assertRaisesRegex(ValueError, "stale or missing sources"):
            self.admit()
        self.manifest["sources"] = kept
        extra = self.root / "stage/bin/other"
        extra.write_bytes(b"other")
        with self.assertRaisesRegex(ValueError, "unexpected entry"):
            self.admit()
        extra.unlink()
        program = self.root / "stage/bin/window-compositor"
        program.write_bytes(program.read_bytes() + b"x")
        with self.assertRaises(ValueError):
            self.admit()

    def test_stale_tools_and_extra_files(self):
        with patch.dict(self.manifest, driver_sha256="0" * 64), self.assertRaisesRegex(ValueError, "driver_sha256"):
            self.admit()
        for name in ("tools/ports.py", "tools/desktop/cxx/cstdint", "tools/build_window_compositor.py"):
            inputs = self.manifest["sources"]
            previous = inputs[name]
            inputs[name] = "0" * 64
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "stale"):
                self.admit()
            inputs[name] = previous
        (self.root / "stage/bin/spare").touch()
        with self.assertRaisesRegex(ValueError, "inventory"):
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

    def sdk_fixture(self):
        fixture = fixtures.KernelSdkTests()
        fixture.setUp()
        self.addCleanup(fixture.doCleanups)
        for name in build.INTERFACES:
            relative = f"include/ok/uapi/{name}"
            header = fixture.sdk / relative
            if not header.exists():
                header.write_text(name)
            fixture.manifest["files"][relative] = wl.digest(header)
        fixture.save()
        return fixture

    def test_build_validates_sdk_before_output(self):
        fixture = self.sdk_fixture()
        args = SimpleNamespace(arch="x86_64", mode="debug", musl_build=self.root, toolchain=self.root,
                               kernel_sdk=fixture.sdk, ppc_clang=None, softfp_build=None, softfp_manifest_sha256=None,
                               fonts=self.root, fonts_manifest_sha256=None)
        compiler = self.root / "gcc"
        toolchain = {"compiler": str(compiler), "tool_sha256": {"gcc": "same"}}
        musl = {"mode": args.mode, "tool_sha256": toolchain["tool_sha256"]}
        identity = [fixture.manifest["triple"], fixture.manifest["compiler"]["version"]]

        def check(diagnostic):
            with patch("ports.fallback_toolchain", return_value=toolchain), \
                    patch("build_musl_probe.admit_musl_build", return_value=musl), \
                    patch("subprocess.check_output", side_effect=identity) as query, \
                    patch("build_desktop.admit_fonts", side_effect=ValueError("reached fonts")), \
                    self.assertRaisesRegex(ValueError, diagnostic):
                build.build(args)
            return query

        query = check("reached fonts")
        self.assertEqual([c.args[0] for c in query.call_args_list],
                         [[str(compiler), "-dumpmachine"], [str(compiler), "-dumpfullversion"]])
        args.out = self.root / "out"
        with patch("ports.fallback_toolchain", return_value=toolchain), \
                patch("build_musl_probe.admit_musl_build", return_value=musl), \
                patch("subprocess.check_output", side_effect=identity), patch("build_desktop.admit_fonts"), \
                patch("ports.driver_profile", side_effect=ValueError("reached driver")) as profile, \
                self.assertRaisesRegex(ValueError, "reached driver"):
            build.build(args)
        self.assertEqual(profile.call_args.args[-2:], (args.out.resolve(), args.kernel_sdk.resolve()))
        for key, value in (("mode", "release"), ("abi_version", 0)):
            saved = fixture.manifest[key]
            fixture.manifest[key] = value
            fixture.save()
            check(f"SDK {key} mismatch")
            fixture.manifest[key] = saved
        fixture.save()
        identity[1] = "0.0"
        check("requires SDK compiler")
        identity[1] = fixture.manifest["compiler"]["version"]
        header = "include/ok/uapi/window.h"
        (fixture.sdk / header).write_text("stale")
        check("checksum mismatch")
        del fixture.manifest["files"][header]
        fixture.save()
        check("window.h")

    def test_first_picture_fixture(self):
        from test_desktop_tools import AdmissionTests as Desktop
        fixture = self.sdk_fixture()
        sdk = wl.digest(fixture.sdk / "manifest.json")
        self.manifest.update(kernel_sdk_manifest_sha256=sdk, musl_manifest_sha256="a" * 64)
        self.admit()
        root = self.root.parent
        native, _ = Desktop().build(root / "native", backend="native", programs=list(build.build_desktop.NATIVE_PROGRAMS),
                                    kernel_sdk_manifest_sha256=sdk, musl_manifest_sha256="a" * 64,
                                    window_header_sha256=fixture.manifest["files"]["include/ok/uapi/window.h"])
        path = native / "manifest.json"
        manifest = json.loads(path.read_text())
        names = ["stage/share/okgui/names.tsv", "stage/share/applications/editor.desktop",
                 "stage/share/licenses/harfbuzz/COPYING"]
        for name in names + [name for name in self.manifest["files"] if name.startswith("stage/share/fonts/")]:
            target = native / name
            target.parent.mkdir(exist_ok=True, parents=True)
            target.write_bytes((self.root / name).read_bytes() if name not in names else b"fixture")
            manifest["files"][name] = wl.digest(target)
        rescue = root / "rescue"
        rescue.mkdir()
        (rescue / "init").write_bytes(b"init")
        objcopy = root / "objcopy"
        objcopy.write_text('#!/bin/sh\ncat "$2" > "$3"\n')
        objcopy.chmod(0o755)
        out = root / "first"

        def package_native():
            path.write_text(json.dumps(manifest))
            args = ["package", "--arch", "x86_64", "--mode", "debug", "--kernel-sdk", str(fixture.sdk),
                    "--window-compositor-build", str(self.root), "--window-compositor-manifest-sha256",
                    wl.digest(self.root / "manifest.json"), "--native-desktop-build", str(native),
                    "--native-desktop-manifest-sha256", wl.digest(path), "--objcopy", str(objcopy),
                    "--rescue-root", str(rescue), "--out", str(out)]
            with patch.object(sys, "argv", args):
                return package.main()

        mask = os.umask(0o077)
        try:
            self.assertEqual(package_native(), 0)
        finally:
            os.umask(mask)
        for directory in ("bin", "usr", "usr/share", "usr/share/okgui", "usr/share/fonts/okgui"):
            self.assertEqual((out / "root" / directory).stat().st_mode & 0o777, 0o755)
        record = json.loads((out / "manifest.json").read_text())
        self.assertEqual(record["native_desktop_manifest_sha256"], wl.digest(path))
        for name in ("bin/native-session", "bin/pinyin", "bin/wledit", "bin/wldesktop",
                     "usr/share/okgui/names.tsv", "usr/share/okgui/pinyin.dat",
                     "usr/share/applications/editor.desktop", "usr/share/licenses/harfbuzz/COPYING"):
            self.assertEqual(record["staged"]["/" + name], wl.digest(out / "root" / name))
        self.assertFalse((out / "root/bin/wlterm").exists())
        for key in ("kernel_sdk_manifest_sha256", "window_header_sha256", "musl_manifest_sha256"):
            saved = manifest[key]
            manifest[key] = "b" * 64
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "native desktop"):
                package_native()
            manifest[key] = saved
        font = native / "stage/share/fonts/okgui" / build.FONTS[0]
        font.write_bytes(b"different")
        manifest["files"][str(font.relative_to(native))] = wl.digest(font)
        with self.assertRaisesRegex(ValueError, "font"):
            package_native()
        self.assertEqual(record["archive_sha256"], wl.digest(out / "boot.okar"))

    def test_fixture_requires_same_validated_sdk(self):
        fixture = self.sdk_fixture()
        rescue = self.root.parent / "rescue"
        rescue.mkdir()
        (rescue / "init").write_bytes(b"init")
        objcopy = self.root.parent / "objcopy"
        objcopy.write_text('#!/bin/sh\ncp "$2" "$3"\n')
        objcopy.chmod(0o755)
        out = self.root.parent / "package"

        def package_build(destination=out):
            self.admit()
            argv = ["package", "--arch", "x86_64", "--mode", "debug", "--kernel-sdk", str(fixture.sdk),
                    "--window-compositor-build", str(self.root), "--window-compositor-manifest-sha256",
                    wl.digest(self.root / "manifest.json"), "--objcopy", str(objcopy),
                    "--rescue-root", str(rescue), "--out", str(destination)]
            with patch.object(sys, "argv", argv):
                return package.main()

        with self.assertRaisesRegex(ValueError, "different kernel SDK"):
            package_build()
        pin = wl.digest(fixture.sdk / "manifest.json")
        self.manifest["kernel_sdk_manifest_sha256"] = pin
        self.assertEqual(package_build(), 0)
        record = json.loads((out / "manifest.json").read_text())
        self.assertEqual(record["kernel_sdk_manifest_sha256"], pin)
        self.assertEqual(record["archive_sha256"], wl.digest(out / "boot.okar"))
        self.assertIn(f'.incbin "{out.resolve() / "boot.okar"}"', (out / "boot.okar.inc").read_text())
        for overlap in (self.root / "out", rescue / "out", fixture.sdk / "out", self.root.parent):
            with self.subTest(overlap=overlap), self.assertRaisesRegex(ValueError, "overlap"):
                package_build(overlap)
        (rescue / "init").write_bytes(b"changed")
        with patch.object(package.subprocess, "run", side_effect=subprocess.CalledProcessError(1, "objcopy")), \
                self.assertRaises(subprocess.CalledProcessError):
            package_build()
        self.assertEqual(record, json.loads((out / "manifest.json").read_text()))
        rename = Path.rename

        def fail_publish(source, target):
            if source.name == "new" and target == out:
                raise OSError("publish failed")
            return rename(source, target)

        with patch.object(Path, "rename", fail_publish), self.assertRaisesRegex(OSError, "publish failed"):
            package_build()
        self.assertEqual(record["archive_sha256"], wl.digest(out / "boot.okar"))
        self.assertEqual((out / "root/init").read_bytes(), b"init")
        self.assertEqual(package_build(), 0)
        self.assertEqual((out / "root/init").read_bytes(), b"changed")
        record = json.loads((out / "manifest.json").read_text())
        fixture.manifest["kernel_version"] = "another-build"
        fixture.save()
        with self.assertRaisesRegex(ValueError, "different kernel SDK"):
            package_build()
        self.manifest["kernel_sdk_manifest_sha256"] = wl.digest(fixture.sdk / "manifest.json")
        (fixture.sdk / "include/ok/uapi/window.h").write_text("stale")
        with self.assertRaisesRegex(ValueError, "checksum mismatch"):
            package_build()
        self.assertEqual(record["archive_sha256"], wl.digest(out / "boot.okar"))

    def test_sources_exist(self):
        inputs = build.source_hashes()
        for name in ("apps/window-compositor/main.cpp", "tests/window_compositor/limits.h",
                     "lib/gui/native.h", "lib/gui/gui.h", "lib/gui/canvas.c"):
            self.assertEqual(inputs[name], wl.digest(ROOT / name))


@unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK") and shutil.which("gcc"), "needs SDK and host C compiler")
class ProbeTests(unittest.TestCase):
    def test_client_and_first_present_before_b(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "probe-tests"
            include = Path(os.environ["OK_TEST_KERNEL_SDK"]) / "include"
            subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(include),
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", str(ROOT / "lib/gui/canvas.c"),
                            str(ROOT / "tests/window_compositor/probe_tests.c"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=10)


@unittest.skipUnless(shutil.which("g++"), "needs a host C++ compiler")
class ModelTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs SDK")
    def test_drawing(self):
        self.assertIn("WINDOW_COMPOSITOR_MODEL_PASS", model.run(
            Path(os.environ["OK_TEST_KERNEL_SDK"]) / "include", sanitize=True))


if __name__ == "__main__":
    unittest.main()
