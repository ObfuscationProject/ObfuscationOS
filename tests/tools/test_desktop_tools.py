"""WT3.3 desktop tooling: the build tool's configuration, pins and admission,
the font code point sets, the staged-name limit, and the marker parsing the
guest gate and the hosted session test share (scripts/desktop_session.py).
No guest, cross compiler or archive is needed; the hosted model test is
tests/desktop/run_host_tests.py and the guest gate scripts/test_desktop_apps.py."""

import hashlib
import io
import json
import os
import re
import runpy
from pathlib import Path
import sys
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "tests/tools"))
import build_desktop  # noqa: E402
import freetype_sources  # noqa: E402
import pinyin_dict  # noqa: E402
import desktop_session as ds  # noqa: E402
import ports  # noqa: E402
import stage_rootfs  # noqa: E402


class PinTests(unittest.TestCase):
    def test_descriptors(self):
        loaded = ports.load()
        expected = {
            "freetype": ("2.14.3", "36bc4f1cc413335368ee656c42afca65c5a3987e8768cc28cf11ba775e785a5f",
                         "FTL"),
            "harfbuzz": ("15.1.0", "0fc7c565443a5f4be7da65ac5ee5bd737d9b158dc908708b7689a0a5796b0c8d",
                         "MIT-Modern-Variant"),
            "noto-sans": ("2026.12.01", "478c558ea716033cd60c03438f628dfa75694dcf6b5f6d505a2f05fd2b4f3823", "OFL-1.1"),
            "noto-sans-mono-cjk": ("2.004", "ec04cc376b34887cedbdf84074e2e226ed2761eeabdcb9173fc1dd7bfd153ef7",
                                   "OFL-1.1"),
            "unihan": ("16.0.0", "b8f000df69de7828d21326a2ffea462b04bc7560022989f7cc704f10521ef3e0", "Unicode-3.0"),
            "jieba": ("0.42.1", "055ca12f62674fafed09427f176506079bc135638a14e23e25be909131928db2", "MIT"),
        }
        for name, (version, sha256, licence) in expected.items():
            port = loaded[name]
            self.assertEqual((port["version"], port["sha256"], port["license"]), (version, sha256, licence))
            self.assertEqual(port["build"], {"system": "sources", "builder": "tools/build_desktop.py"})
            self.assertEqual(port["state"], "builds")
        self.assertEqual(ports.validate(loaded), [])

    def test_font_licences_are_the_ofl(self):
        for name in build_desktop.FONT_PORTS:
            text = (ROOT / "ports" / name / "LICENSE").read_text()
            self.assertIn("SIL OPEN FONT LICENSE VERSION 1.1", text.upper())


class FontSetTests(unittest.TestCase):
    def test_guide_pages(self):
        pages = build_desktop.guide_pages()
        self.assertEqual(pages["guide-en.txt"].splitlines()[0], "Desktop quick guide")
        self.assertIn("Ctrl+Shift+S", pages["guide-en.txt"])
        self.assertIn("拼音", pages["guide-zh.txt"])
        self.assertIn("Clock", pages["guide-en.txt"])
        self.assertIn("时钟", pages["guide-zh.txt"])
        self.assertIn("Disks", pages["guide-en.txt"])
        self.assertIn("磁盘", pages["guide-zh.txt"])
        self.assertIn("Trash", pages["guide-en.txt"])
        self.assertIn("回收站", pages["guide-zh.txt"])
        english = " ".join(pages["guide-en.txt"].split())
        chinese = pages["guide-zh.txt"].replace("\n", "")
        for instruction in ("full address", "home folder", "keep typing"):
            self.assertIn(instruction, english)
        for instruction in ("完整地址", "主目录", "继续输入"):
            self.assertIn(instruction, chinese)
        self.assertIn("Delete again", english)
        self.assertIn("再按Delete", chinese.replace(" ", ""))
        # Allow every binding to be as long as Super+Ctrl+Alt+Shift+Print.
        for name, bindings in (("guide-en.txt", 1349), ("guide-zh.txt", 1386)):
            page = pages[name]
            self.assertLessEqual(len(page.encode()) + bindings, 8192)
            for shortcut in ("Ctrl+Alt+N", "Ctrl+G", "Ctrl+P", "Ctrl+T", "Ctrl+/", "Ctrl+E", "Ctrl+Tab",
                             "Ctrl+Shift+T", "Ctrl+Shift+Y", "Super+P", "Super+L", "Super+D", "Shift+F10",
                             "Ctrl+Z", "Shift+F8", "F9", "Alt+Home", "Ctrl+1", "Ctrl+2", "ZIP"):
                self.assertIn(shortcut, page.replace("\n", ""))
            self.assertEqual(re.findall(r"^(\d+) / ", page, re.M), [str(n) for n in range(1, 19)])
            self.assertIn("admin pkg -r http://HOST/PATH update", page)
            for key in ("Ctrl+F", "F3", "Esc", "Ctrl+Q"):
                self.assertIn(key, page.split("1 / ")[0])
        shortcuts = r"Ctrl\+(?:Shift\+)?[A-Za-z]+|Page (?:Up|Down)|Backspace|Space|\bF[257]\b"
        for row in build_desktop.GUIDE_ZH.read_text(encoding="utf-8").splitlines():
            english, chinese = row.split("\t")
            self.assertCountEqual(re.findall(shortcuts, english), re.findall(shortcuts, chinese), english)
            # "Enter your password" names no key.
            self.assertEqual(english.lower().count("press enter"), chinese.count("Enter"), english)
        self.assertIn("EXEC=/bin/wledit --guide", (build_desktop.ENTRIES / "help.desktop").read_text().splitlines())
        editor = (ROOT / "apps/gui/editor/main.c").read_text()
        self.assertIn("gui_text(EDITOR_GUIDE_EN, EDITOR_GUIDE_ZH)", editor)
        header = (ROOT / "apps/gui/editor/editor.h").read_text()
        for name in pages:
            locale = name[6:8].upper()
            self.assertIn(f'#define EDITOR_GUIDE_{locale} "/usr/share/desktop-apps/{name}"', header)
        for native in (True, False):
            sources = build_desktop.source_hashes(native)
            for path in (build_desktop.GUIDE, build_desktop.GUIDE_ZH):
                self.assertIn(str(path.relative_to(ROOT)), sources)
        glyphs = set(build_desktop.codepoint_sets()["noto-sans-mono-cjk"])
        for page in pages.values():
            self.assertFalse({ord(c) for c in page if c != "\n"} - glyphs)

    def test_incomplete_guide(self):
        block = "<!-- guide -->\nHelp\n<!-- /guide -->"
        row = "Help\t帮助\n"
        with patch.object(build_desktop, "GUIDE") as guide, patch.object(build_desktop, "GUIDE_ZH") as translations:
            for source, rows in ((block, ""), (block, "Help\t  \n"), (block, "Help\tHelp\n"),
                                 (block, row * 2), (block, row + "Old\t旧\n"), (block * 2, row)):
                with self.subTest(source=source, rows=rows), self.assertRaises(ValueError):
                    guide.read_text.return_value = source
                    translations.read_text.return_value = rows
                    build_desktop.guide_pages()

    def test_code_point_sets(self):
        sets = build_desktop.codepoint_sets()
        latin, cjk = sets["noto-sans"], sets["noto-sans-mono-cjk"]
        self.assertTrue(set(map(ord, "ΩЖёά\u0301")) <= set(latin))
        self.assertTrue(set(map(ord, "한ㄱかなカナ╬✓↔")) <= set(cjk))
        self.assertFalse(set(range(0xAC00, 0xD7A4)) & set(cjk))
        self.assertTrue({"ljmo", "vjmo", "tjmo"} <= set(build_desktop.FONT_FEATURES["noto-sans-mono-cjk"].split(",")))
        self.assertEqual(len(build_desktop.gb2312_hanzi()), 6763)
        self.assertEqual(len(set(cjk)), len(cjk))
        self.assertTrue({ord("A"), 0xE9, 0x2014} <= set(latin))
        self.assertTrue({0x4E2D, 0x6587, 0x3042, 0x30AB, 0xFF21, 0x2500, 0x3C0, 0x2260, 0x2264, 0x2265} <= set(cjk))
        sample = (ROOT / "apps/gui/samples/cjk-sample.txt").read_text()
        self.assertEqual({ord(c) for c in sample if c != "\n"} - set(cjk), set())

    def test_staged_names_fit_the_kernel_limit(self):
        for name in build_desktop.FONT_FILES.values():
            self.assertLessEqual(len(name), build_desktop.COMPONENT_LIMIT)
        with tempfile.TemporaryDirectory() as directory:
            stage = Path(directory)
            (stage / "share").mkdir()
            (stage / "share" / ("x" * 31)).write_text("")
            build_desktop.check_components(stage)
            (stage / "share" / ("y" * 32)).write_text("")
            with self.assertRaises(ValueError):
                build_desktop.check_components(stage)

    def test_gui_header_names_the_staged_fonts(self):
        header = (ROOT / "lib/gui/gui.h").read_text()
        for name in build_desktop.FONT_FILES.values():
            self.assertIn(f'"{name}"', header)


class PinyinTests(unittest.TestCase):
    """tools/desktop/pinyin_dict.py on small sources; the whole dictionary is
    checked by tests/desktop/ime_tests.c."""

    READINGS = ("U+4F60\tkMandarin\tn\u01d0\nU+597D\tkHanyuPinlu\th\u01ceo(90) h\u00e0o(10)\n"
                "U+7EFF\tkMandarin\tl\u01dc\nU+7565\tkMandarin\tl\u00fc\u00e8\nU+570B\tkMandarin\tgu\u00f3\n")

    def compile(self, words: str, fixed: str = "", phrases: str = "") -> tuple[bytes, dict]:
        buffer = io.BytesIO()
        with zipfile.ZipFile(buffer, "w") as archive:
            archive.writestr("Unihan_Readings.txt", self.READINGS)
        return pinyin_dict.compile_dictionary(buffer.getvalue(), words, fixed, phrases)

    def test_small_dictionary(self):
        data, summary = self.compile("你好 900 l\n你 60 r\n好 40 a\n國 9000 n\n绿 3 a\n", "你好 ni hao\n")
        self.assertEqual((summary["syllables"], summary["characters"]), (4, 4))
        self.assertEqual(data[:8], b"OKPY0001")
        self.assertEqual(int.from_bytes(data[8:12], "little"), len(data))
        names = [data[88 + 6 * i:94 + 6 * i].rstrip(b"\0") for i in range(4)]
        self.assertEqual(names, [b"hao", b"lv", b"lve", b"ni"])
        # Traditional characters are outside the font's set and are left out.
        self.assertNotIn(ord("國").to_bytes(2, "little"), [data[112 + 2 * i:114 + 2 * i] for i in range(4)])
        self.assertEqual(summary["records"][:3], [4, 1, 0])
        self.assertEqual(self.compile("你好 900 l\n", "")[0], self.compile("你好 900 l\n", "")[0])

    def test_lists(self):
        with self.assertRaises(ValueError):
            self.compile("你 9 r\n", "你好 ni\n")
        with self.assertRaises(ValueError):
            self.compile("你 9 r\n", phrases="50 你國\n")
        # The project's lists stay inside the dictionary's characters.
        allowed = set(pinyin_dict.gb2312())
        for word in [*pinyin_dict.fixed_readings(pinyin_dict.READINGS.read_text(encoding="utf-8")),
                     *pinyin_dict.phrases(pinyin_dict.PHRASES.read_text(encoding="utf-8"))]:
            self.assertLessEqual(set(word), allowed, word)
            self.assertLessEqual(len(word), pinyin_dict.MAX_WORD, word)

    def test_everything_written_is_in_the_font(self):
        cjk = set(build_desktop.codepoint_sets()["noto-sans-mono-cjk"])
        self.assertEqual({ord(c) for c in pinyin_dict.gb2312()} - cjk, set())
        source = (ROOT / "apps/gui/ime/engine.c").read_text()
        marks = source[source.index("punctuation(ime_engine"):source.index("static int type_letter")]
        written = "".join(bytes.fromhex(text.replace("\\x", "")).decode()
                          for text in re.findall(r'"((?:\\x[0-9a-f]{2})+)"', marks))
        self.assertGreaterEqual(len(written), 23)
        self.assertEqual({ord(c) for c in written} - cjk, set())
        self.assertLessEqual({ord("中"), ord("英")}, cjk)

    def test_licences(self):
        self.assertIn("UNICODE LICENSE V3", (ROOT / "ports/unihan/LICENSE").read_text().upper())
        self.assertIn("The MIT License", (ROOT / "ports/jieba/LICENSE").read_text())


class ConfigTests(unittest.TestCase):
    def test_freetype_options(self):
        with tempfile.TemporaryDirectory() as directory:
            tree, generated = Path(directory) / "ft", Path(directory) / "gen"
            (tree / "include/freetype/config").mkdir(parents=True)
            (tree / "include/freetype/config/ftoption.h").write_text("\n".join(freetype_sources.OFF) + "\n")
            freetype_sources.config(tree, generated)
            options = (generated / "freetype/config/ftoption.h").read_text()
            for line in freetype_sources.OFF:
                self.assertIn("/* " + line + " */", options)
            modules = (generated / "freetype/config/ftmodule.h").read_text()
            self.assertIn("FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )", modules)
            self.assertNotIn("autofit", modules)
            (tree / "include/freetype/config/ftoption.h").write_text("/* nothing */\n")
            with self.assertRaises(ValueError):
                freetype_sources.config(tree, Path(directory) / "gen2")

    def test_cxx_shim_headers(self):
        names = sorted(p.name for p in build_desktop.CXX_SHIM.iterdir())
        self.assertEqual(names, ["README.md", "cassert", "cerrno", "cmath", "cstdint", "cstdio", "cstdlib", "cstring"])
        self.assertIn("-fno-exceptions", build_desktop.HB_CXXFLAGS)
        self.assertIn("-fno-rtti", build_desktop.HB_CXXFLAGS)
        self.assertEqual(list(build_desktop.RUNTIME), ["mips64"])


class BackendTests(unittest.TestCase):
    def test_files_shared_sources(self):
        for sdk in (None, Path("sdk")):
            builder = Mock()
            builder.objects.side_effect = lambda group, sources, flags: sources
            builder.archive.side_effect = lambda name, objects: name
            trees = {name: Path(name) for name in build_desktop.LIB_PORTS}
            build_desktop.build_all(builder, trees, Path("generated"), [], True, sdk=sdk)
            links = {call.args[0]: call.args[1] for call in builder.link.call_args_list}
            for name in ("wlfiles", "reference", "files_client_tests"):
                for path in ("apps/gui/files/operations.c", "apps/gui/files/view.c", "lib/archive/archive.c",
                             "lib/image/inflate.c", "lib/image/image.c", "lib/media/probe.c"):
                    self.assertEqual(links[name].count(ROOT / path), 1)
            self.assertIn(ROOT / "lib/archive/archive.c", links["archive_tests"])
            self.assertIn(ROOT / "apps/gui/files/operations.c", links["files_operations_tests"])

    def test_password_clients_share_the_protocol_on_both_backends(self):
        for sdk in (None, Path("sdk")):
            builder = Mock()
            builder.objects.side_effect = lambda group, sources, flags: sources
            builder.archive.side_effect = lambda name, objects: name
            trees = {name: Path(name) for name in build_desktop.LIB_PORTS}
            build_desktop.build_all(builder, trees, Path("generated"), [], False, sdk=sdk)
            links = {call.args[0]: call.args[1] for call in builder.link.call_args_list}
            self.assertIn("passwd", build_desktop.NATIVE_PROGRAMS if sdk else build_desktop.PROGRAMS)
            self.assertIn(ROOT / "apps/passwd/main.c", links["passwd"])
            for name in ("wlsettings", "wltasks", "passwd"):
                self.assertIn(ROOT / "apps/passwd/client.c", links[name])
                self.assertIn(ROOT / "apps/admind/protocol.c", links[name])

    def test_terminal_and_editor_share_sources(self):
        for sdk in (None, Path("sdk")):
            builder = Mock()
            builder.objects.side_effect = lambda group, sources, flags: sources
            builder.archive.side_effect = lambda name, objects: name
            trees = {name: Path(name) for name in build_desktop.LIB_PORTS}
            build_desktop.build_all(builder, trees, Path("generated"), [], False, sdk=sdk)
            links = {call.args[0]: call.args[1] for call in builder.link.call_args_list}
            for name, folder, sources in (("wlterm", "terminal", ("main", "vt", "select", "view", "search")),
                                          ("wledit", "editor", ("main", "editor", "syntax"))):
                for source in sources:
                    self.assertIn(ROOT / "apps/gui" / folder / f"{source}.c", links[name])
            hashes = build_desktop.source_hashes(bool(sdk))
            for path in ("apps/gui/editor/syntax.h", "apps/gui/terminal/widths.h", "ports/utf8proc/LICENSE.md"):
                self.assertIn(path, hashes)

    def test_native_has_no_wayland_inputs(self):
        builder = Mock()
        builder.objects.side_effect = lambda group, sources, flags: sources
        builder.archive.side_effect = lambda name, objects: name
        trees = {name: Path(name) for name in ("freetype", "harfbuzz")}
        result = build_desktop.build_all(builder, trees, Path("generated"), [], False, arch="mips64", sdk=Path("sdk"))
        self.assertEqual(set(result["programs"]), (set(build_desktop.PROGRAMS) - {"wlime"}) | {"pinyin", "audiod", "audioctl", "wavplay"})
        self.assertEqual(set(result["libraries"]),
                         {"libfreetype.a", "libharfbuzz.a", "libokgui.a", "libokgui-runtime.a", "libokaudio.a"})
        objects = {call.args[0]: call.args[1:] for call in builder.objects.call_args_list}
        sources, flags = objects["okgui-window"]
        self.assertEqual(sources, build_desktop.GUI_NATIVE)
        self.assertIn("-Isdk/include", flags)
        self.assertIn("-DOK_GUI_SERVER_FRAME", objects["terminal"][1])
        self.assertNotIn("ime", objects)
        self.assertIn("-DOK_GUI_NATIVE", flags)
        self.assertIn("-DOK_GUI_NATIVE", objects["okgui"][1])
        self.assertNotIn("-DOK_GUI_SERVER_FRAME", objects["okgui"][1])
        native = build_desktop.native_ime
        self.assertEqual(objects["native-ime"][0], native.ENGINE)
        self.assertLessEqual(set(native.CLIENT + native.COMMON), set(sources))
        self.assertFalse(set(sources).intersection(build_desktop.GUI_WAYLAND))
        hashes = build_desktop.source_hashes(True)
        for path in native.CLIENT + native.COMMON + native.HEADERS + native.ENGINE + build_desktop.PINYIN:
            self.assertEqual(hashes[str(path.relative_to(ROOT))], build_desktop.wl.digest(path))
        for header in ("lib/gui/shortcuts.h", "lib/gui/access.h", "lib/gui/recent.h",
                       "lib/gui/native/desktop_keys.h", "apps/gui/desktop/workspace.h", "apps/gui/desktop/actions.h"):
            self.assertEqual(hashes[header], build_desktop.wl.digest(ROOT / header))
        self.assertNotIn("lib/gui/textinput.c", hashes)
        self.assertNotIn("apps/gui/ime/main.c", hashes)
        self.assertIn("desktop", objects)
        self.assertIn("greeter", objects)
        self.assertIn("tasks", objects)
        for call in builder.link.call_args_list:
            if call.args[0] in ("admin", "diskctl", "disk-worker", "audiod", "audioctl", "wavplay"):  # has no window
                self.assertEqual(call.args[2], [] if call.args[0] in ("admin", "diskctl", "disk-worker", "audiod") else ["libokaudio.a"])
                continue
            self.assertNotIn("libwayland-client.a", call.args[2])
            self.assertIn("libokgui-runtime.a", call.args[2])

    def test_disks_inputs(self):
        for native, programs in ((False, build_desktop.PROGRAMS), (True, build_desktop.NATIVE_PROGRAMS)):
            self.assertTrue({"wldisks", "diskctl", "disk-worker"} <= set(programs))
            sources = build_desktop.source_hashes(native)
            for path in (*build_desktop.DISKS_FILES, build_desktop.ENTRIES / "disks.desktop"):
                self.assertEqual(sources[path.relative_to(ROOT).as_posix()], build_desktop.wl.digest(path))

    def test_package_manager_inputs(self):
        for native, programs in ((False, build_desktop.PROGRAMS), (True, build_desktop.NATIVE_PROGRAMS)):
            self.assertIn("wlpkg", programs)
            sources = build_desktop.source_hashes(native)
            for source in (*build_desktop.PKG_CORE, build_desktop.PKG_MAIN, build_desktop.PKG_CLIENT,
                           build_desktop.PKG_MAIN.with_name("packages.h"), build_desktop.ENTRIES / "pkg.desktop"):
                self.assertEqual(sources[source.relative_to(ROOT).as_posix()], build_desktop.wl.digest(source))

    def test_shared_desktop_sources(self):
        for native in (False, True):
            sources = build_desktop.source_hashes(native)
            for path in ("apps/gui/files/view.h", "apps/gui/files/operations.h", "lib/archive/archive.h",
                         "apps/gui/files/jobs.c", "lib/archive/archive.c", "lib/gui/appkit.h", "lib/gui/controls.h", "lib/gui/kit_internal.h",
                         "apps/gui/settings/pages.h", "apps/gui/settings/system.h",
                         "lib/gui/seat_options.h", "lib/gui/notify.h", "apps/time/zone.h", "apps/time/zone_read.h", "apps/gui/local_clock.h",
                         "apps/gui/desktop/inbox.h", "apps/gui/desktop/notification_service.h",
                         "apps/gui/taskmgr/history.h", "apps/gui/taskmgr/services.h",
                         "apps/gui/installer/flow.c", "apps/gui/about/main.c", "lib/gui/appkit.c"):
                self.assertEqual(sources[path], build_desktop.wl.digest(ROOT / path))

    def test_clock_inputs(self):
        for native, programs in ((False, build_desktop.PROGRAMS), (True, build_desktop.NATIVE_PROGRAMS)):
            self.assertIn("wlclock", programs)
            sources = build_desktop.source_hashes(native)
            for name in ("clock/main.c", "clock/clock.c", "clock/clock.h", "clock/schedule.h",
                         "calendar.h", "entries/clock.desktop"):
                path = "apps/gui/" + name
                self.assertEqual(sources[path], build_desktop.wl.digest(ROOT / path))

    def test_calculator_inputs(self):
        for native, programs in ((False, build_desktop.PROGRAMS), (True, build_desktop.NATIVE_PROGRAMS)):
            self.assertIn("wlcalc", programs)
            sources = build_desktop.source_hashes(native)
            for source in (*build_desktop.CALC_CORE, build_desktop.CALC_MAIN, build_desktop.ENTRIES / "calc.desktop"):
                self.assertEqual(sources[source.relative_to(ROOT).as_posix()], build_desktop.wl.digest(source))

    def test_repaint_early_close(self):
        run_one = runpy.run_path(str(ROOT / "tests/desktop/repaint_programs.py"))["run_one"]

        def closed(*args, stdout, **kwargs):
            stdout.write(b"repaint: 1 steps, 1 frames, 0 stale\n")
            return SimpleNamespace(returncode=0)

        with tempfile.TemporaryDirectory() as directory, patch("subprocess.run", side_effect=closed):
            root = Path(directory)
            self.assertEqual(run_one(root, root, root, "wlshot", 1, 800, False), "1")
            with self.assertRaisesRegex(AssertionError, "wlterm"):
                run_one(root, root, root, "wlterm", 1, 800, False)

    def test_repaint_programs(self):
        driver = runpy.run_path(str(ROOT / "tests/desktop/repaint_programs.py"))
        programs = set(driver["APPLICATIONS"] + driver["SHELL"])
        for sdk in (None, Path("sdk")):
            builder = Mock()
            builder.objects.side_effect = lambda group, sources, flags: sources
            builder.archive.side_effect = lambda name, objects: name
            trees = {name: Path(name) for name in build_desktop.LIB_PORTS}
            linked = build_desktop.build_all(builder, trees, Path("generated"), [], True, sdk=sdk)["programs"]
            self.assertEqual(programs, {name for name in linked if name.startswith("wl") and name != "wlime"})
            self.assertEqual({"repaint_" + name for name in programs},
                             {name for name in linked if name.startswith("repaint_")})

    def test_wayland_default(self):
        builder = Mock()
        builder.objects.side_effect = lambda group, sources, flags: sources
        builder.archive.side_effect = lambda name, objects: name
        trees = {name: Path(name) for name in build_desktop.LIB_PORTS}
        result = build_desktop.build_all(builder, trees, Path("generated"), [], False)
        self.assertEqual(set(result["programs"]), set(build_desktop.PROGRAMS))
        self.assertIn("wlime", result["programs"])
        self.assertNotIn("pinyin", result["programs"])
        self.assertIn("libwayland-client.a", result["libraries"])
        for call in builder.objects.call_args_list:
            self.assertFalse(set(call.args[1]).intersection(build_desktop.GUI_NATIVE))
            self.assertNotIn("-DOK_GUI_NATIVE", call.args[2])

    def test_explicit_inputs(self):
        args = SimpleNamespace(backend="wayland", scanner=None, kernel_sdk=None)
        with self.assertRaisesRegex(ValueError, "--scanner"):
            build_desktop.backend_inputs(args)
        args.backend = "native"
        with self.assertRaisesRegex(ValueError, "--kernel-sdk"):
            build_desktop.backend_inputs(args)

    def test_native_sdk(self):
        import test_kernel_sdk
        fixture = test_kernel_sdk.KernelSdkTests()
        fixture.setUp()
        self.addCleanup(fixture.doCleanups)
        args = SimpleNamespace(backend="native", kernel_sdk=fixture.sdk, arch="x86_64", mode="debug")
        name = build_desktop.WINDOW_HEADER
        header = fixture.sdk / name
        digest = fixture.manifest["files"].pop(name)
        fixture.save()
        with self.assertRaisesRegex(ValueError, "window.h"):
            build_desktop.backend_inputs(args)
        fixture.manifest["files"][name] = digest
        input_name = "include/ok/uapi/input.h"
        if input_name not in fixture.manifest["files"]:
            fixture.save()
            with self.assertRaisesRegex(ValueError, "hashed input"):
                build_desktop.backend_inputs(args)
            (fixture.sdk / input_name).write_text("input")
            fixture.manifest["files"][input_name] = build_desktop.wl.digest(fixture.sdk / input_name)
        fixture.save()
        compiler = Path("gcc")
        identity = [fixture.manifest["triple"], fixture.manifest["compiler"]["version"]]
        with patch("subprocess.check_output", side_effect=identity):
            scanner, sdk, inputs = build_desktop.backend_inputs(args, compiler)
        self.assertIsNone(scanner)
        self.assertEqual(sdk, fixture.sdk.resolve())
        self.assertEqual((inputs["kernel_sdk_abi"], inputs["window_version"]), (110, 3))
        self.assertEqual(inputs["kernel_sdk_manifest_sha256"], build_desktop.wl.digest(sdk / "manifest.json"))
        with patch("subprocess.check_output", side_effect=[identity[0], "0.0"]), self.assertRaisesRegex(ValueError, "compiler"):
            build_desktop.backend_inputs(args, compiler)
        with patch.object(args, "arch", "arm32"), self.assertRaisesRegex(ValueError, "arch mismatch"):
            build_desktop.backend_inputs(args, compiler)
        with patch.object(args, "mode", "release"), self.assertRaisesRegex(ValueError, "mode mismatch"):
            build_desktop.backend_inputs(args, compiler)
        header.write_text("changed")
        with self.assertRaisesRegex(ValueError, "checksum mismatch"):
            build_desktop.backend_inputs(args)


class AdmissionTests(unittest.TestCase):
    def build(self, directory: Path, *, launchers=False, **changes) -> tuple[Path, str]:
        stage = directory / "stage/bin"
        stage.mkdir(parents=True)
        files = {}
        for program in changes.get("programs", build_desktop.PROGRAMS):
            data = b"\x7fELF\x01\x01\x01\x03" + b"\0" * 8
            (stage / program).write_bytes(data)
            files[f"stage/bin/{program}"] = hashlib.sha256(data).hexdigest()
        if launchers:
            entries = stage.parent / "share/applications"
            entries.mkdir(parents=True)
            for launcher in build_desktop.launcher_files():
                target = entries / launcher.name
                target.write_bytes(launcher.read_bytes())
                files[target.relative_to(directory).as_posix()] = build_desktop.wl.digest(target)
            guides = stage.parent / "share/desktop-apps"
            guides.mkdir()
            for name, page in build_desktop.guide_pages().items():
                target = guides / name
                target.write_text(page, encoding="utf-8")
                files[target.relative_to(directory).as_posix()] = build_desktop.wl.digest(target)
        if changes.get("backend") == "native":
            dictionary = stage.parent / "share/okgui/pinyin.dat"
            dictionary.parent.mkdir(parents=True)
            dictionary.write_bytes(b"dictionary")
            files["stage/share/okgui/pinyin.dat"] = build_desktop.wl.digest(dictionary)
            changes.setdefault("kernel_sdk_manifest_sha256", "f" * 64)
            changes.setdefault("window_header_sha256", "e" * 64)
            changes.setdefault("kernel_sdk_abi", 110)
            changes.setdefault("window_version", 3)
        manifest = {**build_desktop.build_inputs(changes.get("backend") == "native"), "schema_version": 1, "name": "desktop-apps", "architecture": "x86_64", "mode": "debug",
                    "status": "built-not-executed", "personality": {"elf_osabi": 3},
                    "programs": list(build_desktop.PROGRAMS), "files": files, **changes}
        (directory / "manifest.json").write_text(json.dumps(manifest))
        return directory, hashlib.sha256((directory / "manifest.json").read_bytes()).hexdigest()

    def test_screenshot_and_package_staging(self):
        for backend, programs in (("native", build_desktop.NATIVE_PROGRAMS), ("wayland", build_desktop.PROGRAMS)):
            self.assertIn("wlshot", programs)
            self.assertIn("wlpkg", programs)
            with self.subTest(backend=backend), tempfile.TemporaryDirectory() as tmp:
                build = Path(tmp)
                args = SimpleNamespace(desktop_build=build, compositor_build=build, desktop_backend=backend, objcopy="strip-test")
                out = build / "out"
                (out / "bin").mkdir(parents=True)
                files = {}
                names = ["wlshot", "wlpkg", "wlmusic", "wlclock", *(build_desktop.AUDIO_PROGRAMS if backend == "native" else [])]
                entry = build_desktop.ENTRIES / "screenshot.desktop"
                sources = {f"apps/gui/entries/{name}.desktop": build_desktop.wl.digest(build_desktop.ENTRIES / f"{name}.desktop")
                           for name in ("pkg", "screenshot", "music", "clock")}
                builds = {"compositor": None, "desktop": {"programs": names, "files": files, "sources": sources}}
                with self.assertRaisesRegex(SystemExit, "launcher: .*pkg.desktop"):
                    stage_rootfs.stage_desktop(out, args, builds)
                for name, data in (("stage/bin/wlshot", b"\x7fELF\x01\x01\x01\x03\x00"),
                                   ("stage/bin/wlpkg", b"\x7fELF\x01\x01\x01\x03\x00"),
                                   ("stage/share/applications/music.desktop", (build_desktop.ENTRIES / "music.desktop").read_bytes()),
                                   ("stage/share/applications/clock.desktop", (build_desktop.ENTRIES / "clock.desktop").read_bytes()),
                                   ("stage/share/applications/pkg.desktop", (build_desktop.ENTRIES / "pkg.desktop").read_bytes()),
                                   ("stage/share/applications/screenshot.desktop",
                                    entry.read_bytes())):
                    target = build / name
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(data)
                    files[name] = hashlib.sha256(data).hexdigest()
                for name in names[2:]:
                    relative = "stage/bin/" + name
                    (build / relative).write_bytes((build / "stage/bin/wlshot").read_bytes())
                    files[relative] = files["stage/bin/wlshot"]
                compositor = "stage/bin/" + stage_rootfs.COMPOSITORS[backend]
                (build / compositor).write_bytes((build / "stage/bin/wlshot").read_bytes())
                builds["compositor"] = {"files": {compositor: files["stage/bin/wlshot"]}}
                with patch.object(stage_rootfs.subprocess, "run",
                                  side_effect=lambda cmd, check: shutil.copyfile(cmd[-2], cmd[-1])):
                    stage_rootfs.stage_desktop(out, args, builds)
                self.assertIn("EXEC=/bin/wlpkg", (out / "usr/share/applications/pkg.desktop").read_text())
                self.assertEqual((out / "bin/wlpkg").stat().st_mode & 0o777, 0o755)
                self.assertIn("EXEC=/bin/wlmusic", (out / "usr/share/applications/music.desktop").read_text())
                self.assertIn("EXEC=/bin/wlclock", (out / "usr/share/applications/clock.desktop").read_text())
                self.assertIn("EXEC=/bin/wlshot", (out / "usr/share/applications/screenshot.desktop").read_text())
                for name in names:
                    self.assertEqual((out / "bin" / name).stat().st_mode & 0o777, 0o755)

    def test_input_inventory_is_exact(self):
        for edit in ("missing", "extra", "stale"):
            sources = build_desktop.build_inputs()["sources"]
            name = next(k for k in sources if k.startswith("ports/wayland/patches/"))
            if edit == "missing":
                del sources[name]
            else:
                sources[name if edit == "stale" else "apps/gui/samples/backup"] = "0" * 64
            with self.subTest(edit=edit), tempfile.TemporaryDirectory() as directory:
                build, digest = self.build(Path(directory), sources=sources)
                with self.assertRaisesRegex(ValueError, "stale"):
                    build_desktop.admit(build, digest, "x86_64")

    def test_untracked_samples_and_launchers_are_not_copied(self):
        for directory in ("SAMPLES", "ENTRIES"):
            with tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                (root / ".git").touch()
                samples, entries = root / "samples", root / "entries"
                samples.mkdir()
                entries.mkdir()
                (samples / "tracked").touch()
                (entries / "tracked").touch()
                extra = samples if directory == "SAMPLES" else entries
                (extra / "backup").touch()
                (root / "share/licenses").mkdir(parents=True)
                (root / "docs").mkdir()
                for name in ("LICENSE.TXT", "docs/FTL.TXT", "COPYING"):
                    (root / name).touch()
                with patch.object(ports, "ROOT", root), patch.object(build_desktop, "SAMPLES", samples), \
                        patch.object(build_desktop, "ENTRIES", entries), \
                        patch.object(ports.subprocess, "check_output", side_effect=lambda cmd: (cmd[-1] + "/tracked\0").encode()), \
                        self.assertRaisesRegex(ValueError, "untracked"):
                    build_desktop.stage_share(root, root, {"freetype": root, "harfbuzz": root}, root)
                self.assertFalse(list((root / "stage").rglob("backup")))

    def test_reject_old_font_recipe(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            inputs = build_desktop.font_inputs()
            inputs["tools/desktop/fontsubset.c"] = "0" * 64
            (root / "manifest.json").write_text(json.dumps({
                "name": "desktop-fonts", "schema_version": 1, "sources": inputs}))
            with self.assertRaisesRegex(ValueError, "stale"):
                build_desktop.admit_fonts(root, None)

    def test_admit(self):
        with tempfile.TemporaryDirectory() as directory:
            build, digest = self.build(Path(directory))
            self.assertEqual(build_desktop.admit(build, digest, "x86_64", "debug")["name"], "desktop-apps")
            with self.assertRaises(ValueError):
                build_desktop.admit(build, "0" * 64, "x86_64")
            with self.assertRaises(ValueError):
                build_desktop.admit(build, digest, "arm32")
            (build / "stage/bin/wlterm").write_bytes(b"changed")
            with self.assertRaises(ValueError):
                build_desktop.admit(build, digest, "x86_64")

    def test_guide_image(self):
        with tempfile.TemporaryDirectory() as directory:
            build, digest = self.build(Path(directory), launchers=True)
            manifest = build_desktop.admit(build, digest, "x86_64")
            for name in build_desktop.guide_pages():
                relative = f"stage/share/desktop-apps/{name}"
                for missing in (True, False):
                    files = manifest["files"].copy()
                    if missing:
                        del files[relative]
                    else:
                        files[relative] = hashlib.sha256(b"stale").hexdigest()
                    with self.subTest(name=name, missing=missing), self.assertRaisesRegex(SystemExit, name):
                        stage_rootfs.stage_desktop(build / "out", SimpleNamespace(),
                                                   {"compositor": None, "desktop": dict(manifest, files=files)})

    def test_calculator_image(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build, digest = self.build(root / "desktop", launchers=True)
            manifest = build_desktop.admit(build, digest, "x86_64")
            self.assertIn("wlcalc", manifest["programs"])
            self.assertIn("wlpkg", manifest["programs"])
            out = root / "image"
            (out / "bin").mkdir(parents=True)
            args = SimpleNamespace(desktop_build=build, desktop_backend="wayland", objcopy="objcopy")

            def strip(command, check):
                self.assertEqual(command[:2], ["objcopy", "--strip-all"])
                Path(command[3]).write_bytes(Path(command[2]).read_bytes())

            with patch.object(stage_rootfs.subprocess, "run", side_effect=strip):
                stage_rootfs.stage_desktop(out, args, {"compositor": None, "desktop": manifest})
            self.assertEqual((out / "bin/wlpkg").stat().st_mode & 0o777, 0o755)
            self.assertIn("EXEC=/bin/wlpkg", (out / "usr/share/applications/pkg.desktop").read_text())
            for name, page in build_desktop.guide_pages().items():
                self.assertEqual((out / "usr/share/desktop-apps" / name).read_text(encoding="utf-8"), page)
            del manifest["files"]["stage/share/applications/calc.desktop"]
            with self.assertRaisesRegex(SystemExit, "calc.desktop"):
                stage_rootfs.stage_desktop(out, args, {"compositor": None, "desktop": manifest})
            for name in ("wldisks", "diskctl", "disk-worker"):
                self.assertEqual((out / "bin" / name).stat().st_mode & 0o777, 0o755)
            self.assertIn("EXEC=/bin/wldisks", (out / "usr/share/applications/disks.desktop").read_text())
            self.assertEqual((out / "bin/wlabout").stat().st_mode & 0o777, 0o755)
            self.assertIn("EXEC=/bin/wlabout", (out / "usr/share/applications/about.desktop").read_text())
            self.assertEqual((out / "bin/wlcalc").stat().st_mode & 0o777, 0o755)
            self.assertIn("EXEC=/bin/wlcalc", (out / "usr/share/applications/calc.desktop").read_text())

    def test_stale_session_programs(self):
        for name in ("apps/gui/desktop/main.c", "apps/gui/greeter/greeter.c", "apps/session/appearance.h"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                sources = build_desktop.source_hashes()
                self.assertIn(name, sources)
                sources[name] = "0" * 64
                build, digest = self.build(Path(directory), sources=sources)
                with self.assertRaisesRegex(ValueError, "stale or missing sources"):
                    build_desktop.admit(build, digest, "x86_64")

    def test_release_mode_and_exact_stage_are_required(self):
        with tempfile.TemporaryDirectory() as directory:
            build, digest = self.build(Path(directory))
            with self.assertRaisesRegex(ValueError, "profile"):
                build_desktop.admit(build, digest, "x86_64", "release")
            (build / "stage/share").mkdir()
            (build / "stage/share/backup").write_text("private")
            with self.assertRaisesRegex(ValueError, "unexpected"):
                build_desktop.admit(build, digest, "x86_64")
            (build / "stage/share").rename(build / "aside")
            (build / "stage/share").symlink_to(build / "aside")
            with self.assertRaisesRegex(ValueError, "symlink"):
                build_desktop.admit(build, digest, "x86_64")

    def test_native_is_separate_from_the_wayland_image(self):
        with tempfile.TemporaryDirectory() as directory:
            programs = list(build_desktop.NATIVE_PROGRAMS)
            build, digest = self.build(Path(directory), backend="native", programs=programs)
            with self.assertRaisesRegex(ValueError, "backend mismatch"):
                build_desktop.admit(build, digest, "x86_64")
            self.assertEqual(build_desktop.admit(build, digest, "x86_64", "debug", "native")["programs"], programs)
            (build / "stage/bin/wlsettings").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "artifact mismatch"):
                build_desktop.admit(build, digest, "x86_64", "debug", "native")

    def test_native_contract(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _ = self.build(Path(directory), backend="native", programs=list(build_desktop.NATIVE_PROGRAMS))
            path = root / "manifest.json"
            manifest = json.loads(path.read_text())
            for key, value in (("kernel_sdk_abi", 102), ("window_version", 2), ("window_version", 3.0)):
                with self.subTest(key=key, value=value), self.assertRaisesRegex(ValueError, "window interface"):
                    path.write_text(json.dumps({**manifest, key: value}))
                    build_desktop.admit(root, build_desktop.wl.digest(path), "x86_64", "debug", "native")

    def test_native_requires_sdk_and_dictionary(self):
        with tempfile.TemporaryDirectory() as directory:
            build, digest = self.build(Path(directory), backend="native", programs=list(build_desktop.NATIVE_PROGRAMS),
                                       kernel_sdk_manifest_sha256=None)
            with self.assertRaisesRegex(ValueError, "SDK identity"):
                build_desktop.admit(build, digest, "x86_64", "debug", "native")
            path = build / "manifest.json"
            manifest = json.loads(path.read_text())
            del manifest["files"]["stage/share/okgui/pinyin.dat"]
            (build / "stage/share/okgui/pinyin.dat").unlink()
            path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "dictionary"):
                build_desktop.admit(build, build_desktop.wl.digest(path), "x86_64", "debug", "native")

    def test_admit_refuses_a_failed_build(self):
        with tempfile.TemporaryDirectory() as directory:
            build, digest = self.build(Path(directory), status="build-failed")
            with self.assertRaises(ValueError):
                build_desktop.admit(build, digest, "x86_64")


TERMINAL = (
    "OK_TERM ready cols=80 rows=18 font=14 cell=7x22 window=572x437 pid=7 program=/bin/sh pty=/dev/pts/0 "
    "title=506f736572\n"
    "OK_TERM pty offset=0 hex=2320\n"
    "OK_COMPOSITOR content surface=1 frame=3 rect=34,21,572x437 digest=0x0000abcd\n"
    "OK_TERM frame=1 consumed=2 view=0 cursor=2,0 focus=1 select=- digest=0x0000abcd\n"
    "OK_TERM row=0 text=2320 wide=-\n"
    "OK_TERM pty offset=2 hex=e4b8ad41\n"
    "OK_TERM frame=2 consumed=6 view=0 cursor=5,0 focus=0 select=0,2-0,4 digest=0x12345678\n"
    "OK_TERM row=0 text=2320e4b8ad41 wide=2\n"
)


@unittest.skipUnless(shutil.which("cc"), "needs a host C compiler")
class ReadTests(unittest.TestCase):
    def run_model(self, *sources):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "read-tests"
            subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O2", "-Wall", "-Wextra",
                            "-Werror", "-Wno-unused-parameter", "-ffunction-sections", "-fdata-sections",
                            "-Wl,--gc-sections", "-Ilib/gui", *sources, "-o", str(binary)], check=True, cwd=ROOT)
            subprocess.run([str(binary)], check=True, timeout=60, cwd=directory)

    def test_chrome_fonts(self):
        self.run_model("tests/desktop/chrome_fonts.c", "lib/gui/chrome.c")

    def test_greeter_memory(self):
        self.run_model("tests/desktop/greeter_memory_tests.c", "-Iapps/gui/greeter", "-Iapps/gui/session",
                       "apps/gui/greeter/greeter.c", "apps/gui/session/client.c", "lib/gui/widget.c", "lib/gui/keymap.c",
                       "lib/gui/secret.c", "lib/gui/names.c", "lib/gui/fileio.c", "lib/gui/icons.c",
                       "lib/gui/utf8.c", "lib/gui/preedit.c", "-Wl,--wrap=realloc")

    def test_stalled_child(self):
        self.run_model("tests/desktop/reap_tests.c", "apps/gui/desktop/programs.c",
                       "-Wl,--wrap=kill", "-Wl,--wrap=waitpid")

    def test_overlapping_writers(self):
        self.run_model("tests/desktop/writer_tests.c", "lib/gui/fileio.c", "-Wl,--wrap=fsync", "-Wl,--wrap=write",
                       "-Wl,--wrap=fstatat", "-Wl,--wrap=fstat", "-Wl,--wrap=fchown",
                       "-Wl,--wrap=syscall")

    def test_file_watch(self):
        self.run_model("tests/desktop/filewatch_tests.c")

    def test_whole_file(self):
        self.run_model("tests/desktop/fileio_tests.c", "lib/gui/fileio.c", "-Wl,--wrap=realloc")

    def test_proc_reads(self):
        self.run_model("tests/desktop/proc_read_tests.c", "apps/gui/taskmgr/tasks.c", "lib/gui/edit.c", "lib/gui/utf8.c")

    def test_viewer_scan(self):
        self.run_model("tests/desktop/viewer_scan.c", "apps/gui/viewer/viewer.c", "lib/image/probe.c",
                       "-Wl,--wrap=opendir,--wrap=readdir,--wrap=dirfd,--wrap=closedir,"
                       "--wrap=fstatat,--wrap=open,--wrap=read,--wrap=close")

    @unittest.skipUnless(shutil.which("tic") and shutil.which("tput"), "needs ncurses tools")
    def test_terminal_entry(self):
        # Check the bytes programs obtain after tic expansion, including zero-based arguments.
        capabilities = {
            ("cup", 1, 2): b"\033[2;3H", ("csr", 1, 2): b"\033[2;3r", ("cbt",): b"\033[Z",
            ("smacs",): b"\033(0", ("sgr0",): b"\033(B\033[m", ("setaf", 255): b"\033[38;5;255m",
            ("setrgbb", 1, 2, 3): b"\033[48;2;1;2;3m", ("Smulx", 3): b"\033[4:3m",
            ("smcup",): b"\033[?1049h", ("rmcup",): b"\033[?1049l", ("smkx",): b"\033[?1h",
            ("kcuu1",): b"\033OA", ("u7",): b"\033[6n", ("Ss", 5): b"\033[5 q",
            ("XM", 1): b"\033[?1006;1000h", ("XM", 0): b"\033[?1006;1000l",
            ("focus", 1): b"\033[?1004h", ("Sync", 0): b"\033[?2026l", ("BE",): b"\033[?2004h",
            ("PS",): b"\033[200~", ("PE",): b"\033[201~", ("tsl",): b"\033]2;", ("fsl",): b"\007",
        }
        with tempfile.TemporaryDirectory() as info:
            subprocess.run(["tic", "-x", "-o", info, ROOT / "apps/gui/terminal/wlterm.terminfo"], check=True)
            for args, expected in capabilities.items():
                with self.subTest(args=args):
                    result = subprocess.check_output(["tput", "-T", "wlterm-256color", *map(str, args)],
                                                     env=dict(os.environ, TERMINFO=info))
                    self.assertEqual(result, expected)

    def test_terminal_spec(self):
        self.run_model("tests/desktop/terminal_spec.c", "apps/gui/terminal/vt.c", "apps/gui/terminal/select.c",
                       "lib/gui/utf8.c", "lib/gui/edit.c")

    def test_terminal_stream(self):
        self.run_model("tests/desktop/terminal_stream.c", "apps/gui/terminal/vt.c", "lib/gui/utf8.c")

    def test_terminal_read(self):
        self.run_model("tests/desktop/pty_read_tests.c", "apps/gui/terminal/vt.c", "apps/gui/terminal/select.c",
                       "apps/gui/terminal/view.c", "apps/gui/terminal/search.c", "lib/gui/find.c", "lib/gui/widget.c", "lib/gui/keymap.c",
                       "lib/gui/names.c", "lib/gui/icons.c", "lib/gui/fileio.c", "lib/gui/preedit.c", "lib/gui/edit.c", "lib/gui/utf8.c", "lib/gui/canvas.c", "lib/gui/report.c")


class MarkerTests(unittest.TestCase):
    def test_unchanged_event_waits_for_its_picture(self):
        text = "OK_EDIT unchanged=8 drawn=7\n"
        self.assertFalse(ds.caught_up(text, "OK_EDIT", 6, 8))
        self.assertTrue(ds.caught_up(text, "OK_EDIT", 7, 8))
        self.assertFalse(ds.caught_up(text, "OK_EDIT", 7, 9))
        self.assertFalse(ds.caught_up(text, "OK_TERM", 7, 8))

    def test_terminal_script(self):
        script, summary = ds.terminal_script(TERMINAL)
        self.assertEqual(summary["title"], "Poser")  # a fixture; any title decodes
        self.assertEqual(script, ["terminal 80 18 14 506f736572", "pty 2320", "frame 1 2 0 0000abcd 1 -", "pty e4b8ad41",
                                  "frame 2 6 0 12345678 0 0,2-0,4"])
        self.assertEqual(summary["pty_bytes"], 6)
        row = summary["screen"][0]
        self.assertEqual(row, {"text": "# 中A", "wide": [2]})
        self.assertEqual(ds.column_of(row, "A"), 4)
        self.assertEqual(ds.compositor_matches(TERMINAL, {"0000abcd"}), {"logged": 1, "matched": 1, "unmatched": []})

    def test_terminal_find_frame(self):
        bar = "1 1 -1 0 3 0 0 0 1 0 0 - e4b8ad"
        text = TERMINAL.replace("OK_TERM frame=1", f"OK_TERM find={bar}\nOK_TERM frame=1")
        script, _ = ds.terminal_script(text)
        self.assertEqual(script[2:4], [f"find {bar}", "frame 1 2 0 0000abcd 1 -"])

    def test_terminal_blink(self):
        script, _ = ds.terminal_script(TERMINAL.replace("0000abcd\n", "0000abcd warning=0 blink=off\n"))
        self.assertIn("frame 1 2 0 0000abcd 1 blink=off -", script)

    def test_terminal_warning(self):
        script, _ = ds.terminal_script(TERMINAL.replace("0000abcd\n", "0000abcd warning=2\n"))
        self.assertIn("frame 1 2 0 0000abcd 1 warning=2 -", script)
        serial = TERMINAL.replace("0000abcd\n", "0000abcd warning=2\n").replace("\n", "\r\n")
        self.assertEqual(ds.terminal_script(serial)[0], script)

    def test_terminal_gap_is_refused(self):
        with self.assertRaises(RuntimeError):
            ds.terminal_script(TERMINAL.replace("offset=2 ", "offset=3 "))

    def test_saved_position_replay(self):
        text = ("OK_EDIT ready window=560x400 font=15 path=2f61 title=41\n"
                "OK_EDIT recent=42 path=2f61\nOK_EDIT async\n")
        self.assertEqual(ds.editor_script(text)[0][-1], "recent 42 2f61")

    def test_recent_serial_lines(self):
        text = ("OK_EDIT ready window=560x400 font=15 path=2f61 title=41\r\n"
                "OK_EDIT recent=0 path=2f62\r\nOK_EDIT recent=73 path=2f61\r\n")
        self.assertEqual(ds.editor_script(text)[0][-2:], ["recent 0 2f62", "recent 73 2f61"])

    def test_editor_script(self):
        text = ("OK_EDIT ready window=560x400 font=15 path=2f612e747874 title=466f72676574706164\n"
                "OK_EDIT io=load path=2f612e747874 result=2 bytes=0 fnv=0x811c9dc5 data=-\n"
                "OK_EDIT frame=1 events=0 bytes=0 fnv=0x811c9dc5 dirty=0 focus=1 digest=0x00000011\n"
                "OK_EDIT ev=1 key=30 mods=0 pressed=1\n"
                "OK_EDIT ev=2 key=30 mods=0 pressed=0\n"
                "OK_EDIT ev=3 button=272 pressed=1 x=10 y=20\n"
                "OK_EDIT frame=2 events=1 bytes=1 fnv=0xe40c292c dirty=1 focus=1 digest=0x00000022\n"
                "OK_EDIT ev=4 wheel=1 x=10 y=20\n"
                "OK_EDIT io=save path=2f612e747874 result=0 bytes=1 fnv=0xe40c292c\n")
        script, summary = ds.editor_script(text)
        self.assertEqual(script, ["editor 560 400 15 466f72676574706164", "open 2f612e747874", "load 2 -", "frame 1 0 00000011 1",
                                  "key 30 0 1", "key 30 0 0", "button 272 1 10 20", "frame 2 1 00000022 1",
                                  "wheel 1 10 20", "save 0"])
        self.assertEqual(summary["path"], "/a.txt")
        self.assertEqual(summary["io"], [{"op": "load", "result": 2, "bytes": 0},
                                         {"op": "save", "result": 0, "bytes": 1}])
        with self.assertRaises(RuntimeError):
            ds.editor_script(text.replace("ev=2 ", "ev=5 "))

    def test_file_completion(self):
        text = ("OK_EDIT ready window=560x400 font=15 path=2f61 title=41\nOK_EDIT async\n"
                "OK_EDIT frame=1 events=0 bytes=0 fnv=0x811c9dc5 dirty=0 focus=1 digest=0x00000011\n"
                "OK_EDIT io=load path=2f61 result=2 bytes=0 fnv=0x811c9dc5 data=-\nOK_EDIT ev=1 complete\n"
                "OK_EDIT ev=2 refresh\n")
        script, counts = ds.editor_script(text)
        self.assertEqual(script[2:], ["async", "frame 1 0 00000011 1", "load 2 -", "complete", "refresh"])
        self.assertEqual(counts["events"], 2)

    def test_paste_and_motion(self):
        ready = "OK_EDIT ready window=560x400 font=15 path=2f61 title=41\nOK_EDIT io=load path=2f61 result=2 bytes=0 " \
                "fnv=0x811c9dc5 data=-\n"
        script, _ = ds.editor_script(ready + "OK_EDIT ev=1 motion x=-4 y=20\n"
                                     "OK_EDIT ev=2 paste=e4b8ad bytes=3 fnv=0x00000001\n"
                                     "OK_EDIT ev=3 paste=- bytes=0 fnv=0x811c9dc5\nOK_EDIT ev=4 paste-error=110\n")
        self.assertEqual(script[3:], ["motion -4 20", "paste e4b8ad", "paste -", "pastefail 110"])
        with self.assertRaises(RuntimeError):  # reported by size only
            ds.editor_script(ready + "OK_EDIT ev=1 paste=- bytes=9000 fnv=0x00000001\n")

    def test_language_follows_the_open_lines(self):
        # The replay opens the files before anything else.
        text = "OK_EDIT ready window=560x400 font=15 path=2f61 language=1 title=41\n"
        self.assertEqual(ds.editor_script(text)[0], ["editor 560 400 15 41", "open 2f61", "language 1"])
        text = "OK_FILES ready window=560x452 font=15 path=2f61 language=0 title=41\n"
        self.assertEqual(ds.app_script(text, "OK_FILES")[0], ["files 560 452 15 41", "open 2f61", "language 0"])
        text = "OK_LOGS ready window=600x452 font=14 files=2f61,2f62 language=1 title=41\n"
        self.assertEqual(ds.app_script(text, "OK_LOGS")[0], ["logs 600 452 14 41", "open 2f61", "open 2f62", "language 1"])
        text = "OK_LOGS ready window=600x452 font=14 files=- language=1 title=41\n"
        self.assertEqual(ds.app_script(text, "OK_LOGS")[0], ["logs 600 452 14 41", "language 1"])

    def test_sample_parts(self):
        ready = "OK_TASKS ready window=600x452 font=14 interval=2000 title=41\n"
        a = "OK_TASKS part=1 index=1 bytes=2 data=5420\n"
        b = "OK_TASKS part=1 index=2 bytes=2 data=310a\n"
        done = "OK_TASKS ev=1 sample-parts=2\n"
        script, summary = ds.app_script(ready + a + b + done, "OK_TASKS")
        self.assertEqual(script[-1], "sample 5420310a")
        self.assertEqual(summary["events"], 1)
        self.assertEqual(list(ds.task_records(a, live=True)), [])
        for broken in (a, b + done, done, a + a + done, a + done, a.replace("5420", "54") + b + done,
                       a + b.replace("part=1", "part=2") + done, "OK_TASKS fail=sample event=1\n"):
            with self.assertRaises(RuntimeError):
                ds.app_script(ready + broken, "OK_TASKS")

    def test_package_script(self):
        text = ("OK_PACKAGES ready window=620x408 font=14 catalog=1 language=0 title=6162\n"
                "OK_PACKAGES ev=1 sample=616263\nOK_PACKAGES ev=2 select=0\n"
                "OK_PACKAGES frame=1 events=2 browse=1 focus=1 digest=0x00000011\n")
        script, _ = ds.app_script(text, "OK_PACKAGES")
        self.assertEqual(script, ["packages 620 408 14 6162", "language 0", "sample 616263", "select 0",
                                  "frame 1 2 00000011 1"])
        self.assertEqual(ds.client_digests(text), {"00000011"})

    def test_calc_script(self):
        text = ("OK_CALC ready window=580x390 font=14 mode=math language=1 title=6162\n"
                "OK_CALC ev=1 key=28 mods=0 pressed=1\n"
                "OK_CALC frame=1 events=1 result=0.3 error=0 base=0 history=1 focus=1 digest=0x00000011\n")
        script, summary = ds.app_script(text, "OK_CALC")
        self.assertEqual(script, ["calc 580 390 14 6162", "language 1", "key 28 0 1", "frame 1 1 00000011 1"])
        self.assertEqual(summary["frames"][0]["state"], "result=0.3 error=0 base=0 history=1")
        self.assertEqual(ds.client_digests(text), {"00000011"})

    def test_tasks_script(self):
        text = ("OK_TASKS ready window=600x452 font=14 interval=2000 language=1 title=5461736b73\n"
                "OK_TASKS ev=1 sample=54203120\n"
                "OK_TASKS frame=1 events=1 tasks=2 shown=1 selected=7 step=0 focus=1 digest=0x00000011\n"
                "OK_TASKS ev=2 key=28 mods=0 pressed=1\n"
                "OK_TASKS io=kill pid=7 signal=15 result=1\n")
        script, summary = ds.app_script(text, "OK_TASKS")
        self.assertEqual(script, ["tasks 600 452 14 5461736b73", "language 1", "sample 54203120", "frame 1 1 00000011 1", "key 28 0 1",
                                  "op 1"])
        self.assertEqual(summary["io"], [{"op": "kill", "pid": 7, "signal": 15, "result": 1}])
        self.assertEqual(ds.client_digests(text), {"00000011"})

    def test_window_of(self):
        text = ("OK_COMPOSITOR toplevel=mapped surface=4 title=A B app_id=org.obfuscationos.editor x=10 y=20 width=30 "
                "height=40 decoration=client\nOK_COMPOSITOR toplevel=moved surface=5 x=1 y=1\n"
                "OK_COMPOSITOR toplevel=moved surface=4 x=-3 y=60\n")
        self.assertEqual(ds.window_of(text, "editor"), (-3, 60, 30, 40))
        with self.assertRaises(RuntimeError):
            ds.window_of(text, "terminal")

    def test_keys(self):
        self.assertEqual([ds.EVDEV[key] for key in ("alt", "super", "f4", "f8", "print")], [56, 125, 62, 66, 99])
        self.assertEqual(ds.key_strokes("a$Z\n"), [("a", False), ("4", True), ("z", True), ("ret", False)])
        with self.assertRaises(ValueError):
            ds.key_strokes("中")
        for name in ("a", "ret", "shift", "ctrl", "backspace", "slash", "minus"):
            self.assertIn(name, ds.EVDEV)

    def test_compare_window(self):
        screen = (4, 3, bytes(range(36)))
        window = (2, 2, bytes(screen[2][(1 * 4 + 1) * 3:(1 * 4 + 3) * 3] + screen[2][(2 * 4 + 1) * 3:(2 * 4 + 3) * 3]))
        self.assertEqual(ds.compare_window(screen, window, 1, 1), 0)
        self.assertEqual(ds.compare_window(screen, window, 0, 0), 4)
        self.assertEqual(ds.compare_window(screen, window, 3, 2), 4)
        self.assertEqual(ds.fnv1a(b"a"), 0xE40C292C)


# The desktop's former proper name (decision 0010), spelled so that this file does not contain it.
REMOVED_NAMES = ("\u753b\u76ae", "Shell" + " Game")


class RegistryTests(unittest.TestCase):
    def test_registry_entries(self):
        lines = [line for line in build_desktop.NAMES.read_text(encoding="utf-8").splitlines()
                 if line and not line.startswith("#")]
        entries = [line.split("\t") for line in lines]
        # id, kind, name zh, name en, plain zh, plain en (decision 0009).
        self.assertTrue(all(len(entry) == 6 and all(entry) for entry in entries))
        ids = [entry[0] for entry in entries]
        self.assertEqual(len(ids), len(set(ids)))
        self.assertTrue({"desktop", "installer", "recovery", "pkg", "repo", "lockscreen", "shutdown", "terminal",
                         "screenshot",
                         "editor", "files", "settings", "tasks", "logs", "statusbar", "greeter", "native", "linux",
                         "viewer",
                         "session-switch", "maliang", "kernel", "okgui", "toolchain"} <= set(ids))
        self.assertEqual(next(e for e in entries if e[0] == "pkg")[4:], ["软件包管理器", "Package Manager"])
        self.assertEqual(next(e for e in entries if e[0] == "clock")[4:], ["时钟", "Clock"])
        self.assertEqual(next(e for e in entries if e[0] == "calc")[4:], ["计算器", "Calculator"])
        kinds = {entry[0]: entry[1] for entry in entries}
        self.assertTrue(set(kinds.values()) <= {"app", "platform", "reserved"})
        # Only promoted platform technology with a HarmonyOS counterpart gets a proper name (decision 0010);
        # apps are plain by default.
        self.assertEqual({i for i, k in kinds.items() if k == "platform"},
                         {"kernel", "okgui", "toolchain", "native", "linux"})
        self.assertEqual({i for i, k in kinds.items() if k == "reserved"}, {"maliang"})
        # An app either has a fun name in both languages or is plain only (the name fields repeat the plain
        # ones); the desktop, Disks, Clock and Music are plain-only.
        apps = [entry for entry in entries if entry[1] == "app"]
        for entry in apps:
            self.assertEqual(entry[2] == entry[4], entry[3] == entry[5], entry[0])
        self.assertEqual({entry[0] for entry in apps if entry[2:4] == entry[4:6]}, {"desktop", "disks", "clock", "music"})
        self.assertEqual(kinds.get("desktop"), "app")
        self.assertEqual(next(e for e in entries if e[0] == "desktop")[2:], ["桌面", "Desktop", "桌面", "Desktop"])
        cjk = set(build_desktop.codepoint_sets()["noto-sans-mono-cjk"])
        for entry in entries:
            # Every entry has zh and en: the zh fields carry hanzi, the en fields are ASCII.
            for field in (entry[2], entry[4]):
                self.assertTrue(any(ord(c) >= 0x2E80 for c in field), f"{entry[0]}: no zh in {field!r}")
            for field in (entry[3], entry[5]):
                self.assertTrue(field.isascii() and any(c.isalpha() for c in field), f"{entry[0]}: en {field!r}")
            for field in entry[2:]:
                self.assertEqual({ord(c) for c in field if ord(c) >= 0x2E80} - cjk, set(), field)
        naming = (ROOT / "docs/NAMING.md").read_text(encoding="utf-8")
        for entry in entries:
            if entry[0] in ("desktop", "disks", "clock", "music"):
                self.assertIn(f"| {entry[0]} | app | {entry[4]} / {entry[5]} | none (plain only) |", naming)
                continue
            if entry[1] == "app":
                row = f"| {entry[0]} | app | {entry[4]} / {entry[5]} | {entry[2]} / {entry[3]} |"
            else:
                row = f"| {entry[0]} | {entry[1]} | {entry[2]} / {entry[3]} | {entry[4]} / {entry[5]} |"
            self.assertIn(row, naming)

    def test_registry_root_names(self):
        """Decision 0010: the desktop has no proper name any more; the Ark-family root is 葫芦 / LArk
        (capital L and A); the kernel carries the 哄蒙 prefix."""
        text = build_desktop.NAMES.read_text(encoding="utf-8")
        for removed in (*REMOVED_NAMES, "shell\t"):
            self.assertNotIn(removed, text)
        entries = {line.split("\t")[0]: line.split("\t") for line in text.splitlines()
                   if line and not line.startswith("#")}
        self.assertEqual(entries["okgui"][1:], ["platform", "葫芦UI", "LArkUI", "界面工具包", "UI toolkit"])
        self.assertEqual(entries["toolchain"][1:], ["platform", "葫芦编译器", "LArk Compiler", "工具链", "Toolchain"])
        self.assertEqual(entries["kernel"][1:], ["platform", "哄蒙内核", "Obfuscation Kernel", "内核", "Kernel"])
        # The English root is spelled LArk exactly, never Lark, LARK or lArk.
        for word in re.findall(r"[A-Za-z]+", text):
            if word.lower().startswith("lark"):
                self.assertTrue(word.startswith("LArk"), word)
        # Every 葫芦 name pairs with LArk, and the reverse.
        for entry in entries.values():
            self.assertEqual(entry[2].startswith("葫芦"), entry[3].startswith("LArk"), entry[0])

    def test_removed_desktop_name_only_in_decision_records(self):
        """Decision 0010 removed the desktop's proper name; only the decision records keep its history."""
        found = []
        for top in ("apps", "lib", "tests", "tools", "scripts", "docs", "ports"):
            for path in sorted((ROOT / top).rglob("*")):
                if not path.is_file() or path.suffix not in {".c", ".h", ".py", ".md", ".tsv", ".txt", ".json",
                                                               ".lua", ".sh", ".in", ".conf"}:
                    continue
                if path.parent == ROOT / "docs/decisions":
                    continue
                text = path.read_text(encoding="utf-8", errors="replace")
                found += [f"{path.relative_to(ROOT)}: {word}" for word in REMOVED_NAMES if word in text]
        self.assertEqual(found, [])

    def test_screenshot_script(self):
        text = ("OK_SHOT ready window=472x244 font=15 chooser=1 language=1 title=e688aae59bbe\n"
                "OK_SHOT ev=1 key=106 mods=0 pressed=1\n"
                "OK_SHOT frame=1 events=1 mode=1 delay=0 focus=1 digest=0x12345678\n"
                "OK_SHOT saved=picture.png width=1920 height=1080 copied=0\n")
        script, summary = ds.app_script(text, "OK_SHOT")
        self.assertEqual(script, ["screenshot 472 244 15 e688aae59bbe", "language 1",
                                  "key 106 0 1", "frame 1 1 12345678 1"])
        self.assertEqual(summary["frames"][0]["state"], "mode=1 delay=0")

    def test_files_readers(self):
        text = "OK_FILES ready window=560x420 font=15 path=2f language=1 title=46\n"
        for reader, error, result in (("logs", 0, -5), ("play", 0, -6), ("view", 0, -1), ("open", 0, 0), ("logs", 12, 12)):
            script, summary = ds.app_script(text + f"OK_FILES io={reader} path=2f61 to=- result={error}\n", "OK_FILES")
            self.assertEqual(script[-1], f"op {result}")
            self.assertEqual(summary["io"][0]["result"], error)

    def test_files_places_and_progress(self):
        text = ("OK_FILES ready window=560x420 font=15 path=2f title=46\nOK_FILES async\n"
                "OK_FILES cwd=2f62\nOK_FILES place=0 path=2f61\nOK_FILES io=list path=2f result=0 count=0 data=-\n"
                "OK_FILES ev=1 complete\nOK_FILES ev=2 progress=47\n")
        script, summary = ds.app_script(text, "OK_FILES")
        self.assertEqual(script[-5:], ["cwd 2f62", "place 0 2f61", "list 0 -", "complete", "progress 47"])
        self.assertEqual(summary["events"], 2)

    def test_app_script(self):
        text = ("OK_FILES ready window=560x420 font=15 path=2f726f6f74 title=46696273\n"
                "OK_FILES io=list path=2f726f6f74 result=0 count=1 data=6620332061\n"
                "OK_FILES frame=1 events=0 entries=1 selected=0 focus=1 digest=0x00000001\n"
                "OK_FILES ev=1 key=63 mods=0 pressed=1\n"
                "OK_FILES io=copy path=2f61 to=2f62 result=0\n"
                "OK_FILES ev=2 refresh\n"
                "OK_LOGS ev=9 tick\n")
        script, summary = ds.app_script(text, "OK_FILES")
        self.assertEqual(script, ["files 560 420 15 46696273", "open 2f726f6f74", "list 0 6620332061", "frame 1 0 00000001 1",
                                  "key 63 0 1", "op 0", "refresh"])
        self.assertEqual(summary["io"][1], {"op": "copy", "path": "/a", "to": "/b", "result": 0})
        logs = ("OK_LOGS ready window=600x420 font=14 files=2f61 title=4c6f6773\nOK_LOGS ev=1 select=3\n"
                "OK_LOGS io=size path=2f61 result=0 size=5\nOK_LOGS io=read path=2f61 result=0 bytes=1 data=61\n"
                "OK_LOGS ev=2 tick\nOK_LOGS frame=1 events=2 source=3 lines=1 focus=0 digest=0x00000002\n")
        script, _ = ds.app_script(logs, "OK_LOGS")
        self.assertEqual(script, ["logs 600 420 14 4c6f6773", "open 2f61", "select 3", "size 0 5", "read 0 61", "tick",
                                  "frame 1 2 00000002 0"])
        stamped, _ = ds.app_script(logs.replace("size=5", "size=5 stamp=1,2,3,-4,5"), "OK_LOGS")
        self.assertEqual(stamped[3], "size 0 5 1,2,3,-4,5")
        self.assertEqual(ds.client_digests(text + logs), {"00000001", "00000002"})
        # A live view can end inside a line: it does not count yet.
        partial = text + "OK_FILES io=open path=2f72"
        self.assertEqual(ds.app_script(partial, "OK_FILES"), ds.app_script(text, "OK_FILES"))
        prefs = ("OK_PREFS ready window=440x320 font=15 style=1 title=5570\nOK_PREFS ev=1 key=106 mods=0 pressed=1\n"
                 "OK_PREFS io=save path=2f61 to=- result=0\n"
                 "OK_PREFS frame=1 events=1 names=fun locale=0 focus=1 digest=0x00000003\n")
        script, summary = ds.app_script(prefs, "OK_PREFS")
        self.assertEqual(script, ["settings 440 320 15 5570", "style 1", "key 106 0 1", "op 0", "frame 1 1 00000003 1"])
        self.assertEqual(summary["frames"][0]["focus"], 1)
        uncertain = prefs.replace("result=0", "result=-5")
        self.assertIn("op -5", ds.app_script(uncertain, "OK_PREFS")[0])
        # With the title of each style, and a retitle report the replay does not need.
        prefs = ("OK_PREFS ready window=440x320 font=15 style=1 title=53 titles=55,53\n"
                 "OK_PREFS ev=1 key=105 mods=0 pressed=1\nOK_PREFS retitle=55\n"
                 "OK_PREFS io=save path=2f61 to=- result=0\n"
                 "OK_PREFS frame=1 events=1 names=fun locale=0 focus=1 digest=0x00000004\n")
        script, _ = ds.app_script(prefs, "OK_PREFS")
        self.assertEqual(script, ["settings 440 320 15 53", "style 1 55 53", "key 105 0 1", "op 0",
                                  "frame 1 1 00000004 1"])

    def test_theme_header(self):
        # One shared header holds every colour token; the apps carry none.
        theme = (ROOT / "lib/gui/theme.h").read_text()
        for token, value in (("INK", "161a24"), ("DAI", "222a3c"), ("PAPER", "f4eee1"), ("PAPER_HI", "fffcf5"),
                             ("AGED", "e6dcc6"), ("AGED_LINE", "cfc3a8"), ("CINNABAR", "c8402a"),
                             ("GAMBOGE", "e3a93b"), ("TEXT", "2a2620"), ("MUTED", "6b6358"), ("SMOKE", "8a8f9c"),
                             ("LINE_DARK", "3a4358"), ("SHADOW", "0b0d13")):
            self.assertRegex(theme, rf"#define OK_THEME_{token} 0x{value}u\b")
        self.assertNotIn("#include", theme.split("#define OK_THEME_H", 1)[1])
        import re
        for source in sorted((ROOT / "apps/gui").rglob("*.[ch]")):
            self.assertIsNone(re.search(r"\b0x[0-9a-fA-F]{6}u?\b", source.read_text()),
                              f"{source} has a colour literal; use theme.h")

    def test_no_size_format(self):
        # size_t is unsigned int for the i386 compiler and unsigned long in the C library's
        # headers: %zu fails the build there. Cast to unsigned long and print %lu.
        for top in ("apps/gui", "lib/gui", "apps/compositor"):
            for source in sorted((ROOT / top).rglob("*.[ch]")):
                self.assertNotRegex(source.read_text(), r"%[-0-9*.]*z[ux]", f"{source} prints a size with %z")


if __name__ == "__main__":
    unittest.main()
