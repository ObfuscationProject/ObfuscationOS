"""WT3.2 compositor tooling: the build tool's configuration and admission, the
ports descriptors, and the guest harness's digest, frame and screendump checks.
No guest, cross compiler or archive is needed here; the hosted model test is
tests/compositor/run_host_tests.py and the guest gate scripts/test_compositor.py."""

import argparse
import hashlib
import io
import importlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "scripts"))
import build_compositor  # noqa: E402
import ports  # noqa: E402
import stage_rootfs  # noqa: E402

spec = importlib.util.spec_from_file_location("compositor_harness", ROOT / "scripts/test_compositor.py")
harness = importlib.util.module_from_spec(spec)
spec.loader.exec_module(harness)

ARCHES = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc")


class ObjectTests(unittest.TestCase):
    def test_parallel_compile_order_and_failure(self):
        with tempfile.TemporaryDirectory() as directory, patch.dict(os.environ, OK_GUI_JOBS="2"):
            work = Path(directory)
            # Simulate two compiler commands without invoking a compiler.
            driver = [sys.executable, "-c", "import sys; print(sys.argv[-3]); sys.exit(int('bad.c' in sys.argv))"]
            log = io.StringIO()
            builder = build_compositor.Builder(driver, "ar", work, log, False, False)
            paths = builder.objects("ok", [Path("z.c"), Path("a.c")], [])
            self.assertEqual([p.name for p in paths], ["z.o", "a.o"])
            self.assertEqual([c[-3] for c in builder.commands], ["z.c", "a.c"])
            with self.assertRaises(subprocess.CalledProcessError):
                builder.objects("failed", [Path("first.c"), Path("bad.c")], [])
            self.assertEqual(log.getvalue().splitlines().count("bad.c"), 1)
            with self.assertRaisesRegex(ValueError, "collision"):
                builder.objects("collision", [Path("same.c"), Path("same.c")], [])


@unittest.skipUnless(shutil.which("cc"), "needs a host C compiler")
class PointerFrameTests(unittest.TestCase):
    """Absolute axis scaling and the per-frame button queue (scope=model)."""

    def test_input_batch(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "burst"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT),
                            str(ROOT / "tests/compositor/input_batch_tests.c"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_scaling_and_buttons(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "pointer-frame"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I" + str(ROOT), str(ROOT / "tests/compositor/pointer_frame_tests.c"), "-o", str(binary)],
                           check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("checks passed", run.stdout)


class DigestTests(unittest.TestCase):
    def test_pattern_digests_match_the_c_implementation(self):
        # Values the C digest (apps/seatbridge/protocol.h) printed for wlprobe's
        # 320x240 patterns in the hosted and guest runs.
        self.assertEqual(harness.pattern_digest("A", 320, 240), 0x141C2FA5)
        self.assertEqual(harness.pattern_digest("B", 320, 240), 0x444CFBE5)
        self.assertEqual(harness.pattern_digest("C", 320, 240), 0x736E4BC5)
        # wlgrow's patterns, as its C digest printed them in the hosted run.
        self.assertEqual(harness.pattern_digest("D", 320, 240), 0xC77130A5)
        self.assertEqual(harness.pattern_digest("E", 320, 240), 0x429F40C5)
        self.assertEqual(harness.pattern_digest("F", 320, 240), 0x32818BC5)

    def test_pattern_layout(self):
        self.assertEqual(harness.pattern_pixel("A", 0, 0, 32, 24), harness.BORDER)
        self.assertEqual(harness.pattern_pixel("A", 5, 5, 32, 24), 0x00FF0000)
        self.assertEqual(harness.pattern_pixel("A", 20, 5, 32, 24), 0x0000FF00)
        self.assertEqual(harness.pattern_pixel("C", 20, 18, 32, 24), 0x00808000)
        self.assertEqual(harness.pattern_pixel("B", 31, 12, 32, 24), harness.BORDER)


def transcript(pattern="A", composed=None, rect="160,120,320x240", grow=False):
    digest = f"{harness.pattern_digest(pattern, 320, 240):08x}"
    composed = composed or digest
    client = (f"OK_WL_GROW frame=1 pattern={pattern} size=320x240 offset=307200 digest=0x{digest}\n" if grow else
              f"OK_WL_CLIENT frame=1 pattern={pattern} size=320x240 digest=0x{digest}\n")
    return (f"OK_COMPOSITOR toplevel=mapped surface=1 title=wlprobe app_id=x x=160 y=120 width=320 height=240 "
            f"decoration=server\n"
            f"OK_COMPOSITOR content surface=1 frame=2 rect={rect} digest=0x{composed}\n"
            f"OK_COMPOSITOR frame=2 sequence=24 damage=156,92,328x272 rects=1 damage_digest=0x0000abce "
            f"frame_digest=0x0000abcd pointer=320,240\n" + client)


WINDOW = {"surface": 1, "x": 160, "y": 120, "width": 320, "height": 240}


class FrameCheckTests(unittest.TestCase):
    def test_a_consistent_chain_passes(self):
        record = harness.frame_checks(transcript(), "A", WINDOW)
        self.assertEqual(record["client_digest"], "0x141c2fa5")
        self.assertEqual(record["vblank_sequence"], 24)
        self.assertEqual(record["pointer"], [320, 240])

    def test_the_mapped_marker_names_the_decoration(self):
        match = harness.MAPPED.search(transcript())
        self.assertEqual((match.group(1), match.group(2), match.group(7)), ("1", "wlprobe", "server"))

    def test_a_composed_frame_that_differs_fails(self):
        with self.assertRaisesRegex(RuntimeError, "no content line"):
            harness.frame_checks(transcript(composed="deadbeef"), "A", WINDOW)

    def test_a_grown_pool_frame_records_its_offset(self):
        record = harness.frame_checks(transcript("E", grow=True), "E", WINDOW)
        self.assertEqual(record["pool_offset"], 307200)

    def test_a_missing_pattern_or_moved_window_fails(self):
        with self.assertRaisesRegex(RuntimeError, "no client frame with pattern B"):
            harness.frame_checks(transcript(), "B", WINDOW)
        with self.assertRaisesRegex(RuntimeError, "rectangle"):
            harness.frame_checks(transcript(rect="0,0,320x240"), "A", WINDOW)

    def test_a_client_digest_that_is_not_the_pattern_fails(self):
        text = transcript().replace("size=320x240 digest=0x141c2fa5", "size=320x240 digest=0x00000001")
        with self.assertRaisesRegex(RuntimeError, "differs from the pattern"):
            harness.frame_checks(text, "A", WINDOW)

    def test_the_damage_patch_digest(self):
        # apps/wlprobe KEY_D: 40x24 pixels of 0x123456, as the C digest printed it in the hosted run.
        features = importlib.import_module("compositor_features")
        self.assertEqual(features.digest_pixels([features.DAMAGE_COLOUR] * (40 * 24)), 0xACFE6BC5)
        self.assertEqual(features.pattern_digest("D", 16, 16), 0x9C8C5065)  # the cursor surface
        self.assertEqual(features.pattern_digest("E", 96, 48), 0xA59950C5)  # the popup
        self.assertEqual(features.pattern_digest("F", 48, 32), 0xA5E483C5)  # the subsurface


class ScreendumpTests(unittest.TestCase):
    def dump(self, pattern, background=(0x20, 0x30, 0x40), size=(640, 480), decorated=True):
        width, height = size
        pixels = bytearray()
        x0, y0, w, h = WINDOW["x"], WINDOW["y"], WINDOW["width"], WINDOW["height"]
        features = importlib.import_module("compositor_features")
        title, bar, border = features.TITLE_FOCUSED, features.TITLE_HEIGHT, features.FRAME_BORDER
        for y in range(height):
            for x in range(width):
                if x0 <= x < x0 + w and y0 <= y < y0 + h:
                    value = harness.pattern_pixel(pattern, x - x0, y - y0, w, h)
                elif decorated and x0 <= x < x0 + w and y0 - bar <= y < y0:
                    value = title
                elif decorated and x0 - border <= x < x0 + w + border and y0 <= y < y0 + h + border:
                    value = 0x00161a24
                else:
                    value = (background[0] << 16) | (background[1] << 8) | background[2]
                pixels += bytes(((value >> 16) & 255, (value >> 8) & 255, value & 255))
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        path = Path(directory.name) / "dump.ppm"
        path.write_bytes(f"P6\n{width} {height}\n255\n".encode() + bytes(pixels))
        return path

    def test_the_drawn_pattern_passes(self):
        result = harness.check_screendump(self.dump("B"), "B", WINDOW, (640, 480), True)
        self.assertEqual(result["samples"]["background"], (0x20, 0x30, 0x40))
        self.assertEqual(result["samples"]["title"], (0xe6, 0xdc, 0xc6))
        harness.check_screendump(self.dump("B", decorated=False), "B", WINDOW, (640, 480), False)

    def test_another_pattern_background_title_or_size_fails(self):
        with self.assertRaisesRegex(RuntimeError, "pattern A"):
            harness.check_screendump(self.dump("C"), "A", WINDOW, (640, 480), True)
        with self.assertRaisesRegex(RuntimeError, "background"):
            harness.check_screendump(self.dump("A", background=(0, 0, 0)), "A", WINDOW, (640, 480), True)
        with self.assertRaisesRegex(RuntimeError, "title"):
            harness.check_screendump(self.dump("A", decorated=False), "A", WINDOW, (640, 480), True)
        with self.assertRaisesRegex(RuntimeError, "expected 800x600"):
            harness.check_screendump(self.dump("A"), "A", WINDOW, (800, 600), True)

    def test_points_under_the_cursor_are_skipped(self):
        path = self.dump("A")
        data = bytearray(path.read_bytes())
        header = len(b"P6\n640 480\n255\n")
        point = (WINDOW["y"] + 60) * 640 + WINDOW["x"] + 80  # the top-left quadrant's sample
        data[header + point * 3:header + point * 3 + 3] = b"\x00\x00\x00"
        path.write_bytes(bytes(data))
        with self.assertRaises(RuntimeError):
            harness.check_screendump(path, "A", WINDOW, (640, 480), True)
        cursor = (WINDOW["x"] + 75, WINDOW["y"] + 55, WINDOW["x"] + 95, WINDOW["y"] + 75)
        harness.check_screendump(path, "A", WINDOW, (640, 480), True, cursor)


class CommandTests(unittest.TestCase):
    def test_seat_mouse_is_bound_to_the_gpu_console_on_every_profile(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                command = harness.guest_command(Path("/q"), arch, Path("/k.bin" if arch in ("i386", "x86_64") else "/k"),
                                                Path("/d.img"), Path("/s.sock"), arch == "ppc")
                bus = "device" if arch in harness.MMIO else "pci"
                self.assertIn(f"virtio-mouse-{bus},id=seatmouse,display=gpu0", command)
                self.assertIn(f"virtio-keyboard-{bus},id=seatkbd,display=gpu0", command)
                mouse = command.index(f"virtio-mouse-{bus},id=seatmouse,display=gpu0")
                if arch in harness.MMIO:
                    # Before the board's own (rescue) keyboard and mouse: a higher transport address.
                    self.assertLess(mouse, command.index("virtio-mouse-device"))
                self.assertEqual(command[-2:], ["-qmp", "unix:/s.sock,server=on,wait=off"])


class ThemeTests(unittest.TestCase):
    """The gates' constants and colours against lib/gui/theme.h."""

    def tokens(self):
        text = (ROOT / "lib/gui/theme.h").read_text()
        return {name: int(value, 0) for name, value in
                re.findall(r"#define OK_THEME_(\w+) (0x[0-9a-f]+|\d+)u?\b", text)}

    def test_frame_constants_follow_the_theme(self):
        tokens, features = self.tokens(), importlib.import_module("compositor_features")
        self.assertEqual(features.TITLE_HEIGHT, tokens["TITLE_HEIGHT"])
        self.assertEqual(features.FRAME_BORDER, tokens["BORDER_WINDOW"])
        self.assertEqual(features.TITLE_FOCUSED, tokens["AGED"])

    def test_session_scenario_colours_are_told_apart_from_the_theme(self):
        tokens, session = self.tokens(), importlib.import_module("compositor_session")
        self.assertEqual((session.TITLE, session.BORDER), (tokens["TITLE_HEIGHT"], tokens["BORDER_WINDOW"]))
        self.assertEqual(session.Peer.background, tokens["INK"])
        colours = [session.LOCK, session.WALL, session.PANEL, session.ONE, session.TWO, session.MENU, session.OTHER]
        self.assertEqual(len(set(colours)), len(colours))
        self.assertFalse(set(colours) & set(tokens.values()))


class SessionGateTests(unittest.TestCase):
    def test_the_supervised_compositor_is_an_unprivileged_notify_service(self):
        gate = importlib.import_module("test_compositor_session")
        self.assertEqual(len(importlib.import_module("service_manifest_config").parse(gate.SERVICES)), 4)
        lines = [line.split() for line in gate.SERVICES.decode().splitlines()]
        self.assertEqual(lines[0], ["OK_SERVICE_MANIFEST", "2"])
        services = {line[1]: line[2:] for line in lines[1:]}
        kind, path, dependencies, uid, gid = services["compositor"]
        self.assertEqual((kind, path, uid, gid), ("notify", "/bin/compositor", "71", "71"))
        self.assertEqual(set(dependencies.split(",")), {"seatd", "rundir"})
        uids = {gate.Guest.greeter_uid, gate.Guest.user_uid, gate.Guest.other_session_uid, gate.Guest.other_uid, 0, 71}
        self.assertEqual(len(uids), 6)

    def test_failure_patterns_see_the_records_and_not_the_refusals_it_asks_for(self):
        gate = importlib.import_module("test_compositor_session")
        for line, bad in (("OK_COMPOSITOR fail=present errno=5", True), ("OK_WLSHELL name=a fail=buffer errno=12", True),
                          ("OK_DRIVER fail=connect errno=111", True), ("OK_WLSHELL name=a error interface=x code=0", False),
                          ("OK_COMPOSITOR control=refused code=invalid", False)):
            with self.subTest(line=line):
                self.assertEqual(any(re.search(pattern, line + "\n") for pattern in gate.FAILURES), bad)


class ConfigurationTests(unittest.TestCase):
    def test_pixman_configuration_per_profile(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                text = build_compositor.pixman_config(arch)
                self.assertEqual("#define WORDS_BIGENDIAN 1" in text, arch in ("mips", "mips64", "ppc"))
                long_size = 8 if arch in ("x86_64", "aarch64", "rv64", "loongarch64", "mips64") else 4
                self.assertIn(f"#define SIZEOF_LONG {long_size}", text)
                # musl never runs .ctors, which the *-elf GCCs emit for constructors.
                self.assertNotIn("TOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR", text)
                self.assertIn("#define TLS __thread", text)

    def test_wayland_configuration_uses_the_kernels_mremap(self):
        text = build_compositor.wayland_config("1.26.0")
        self.assertIn('#define PACKAGE_VERSION "1.26.0"', text)
        self.assertIn("#define HAVE_MREMAP 1", text)
        self.assertIn("#define HAVE_MEMFD_CREATE 1", text)

    def test_ctors_size_reads_readelf_output(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        fake = Path(directory.name) / "readelf"
        fake.write_text("#!/bin/sh\necho '  [ 6] .ctors            PROGBITS        0000000040087680 087680 000008 00  WA  0   0  8'\n")
        fake.chmod(0o755)
        self.assertEqual(build_compositor.ctors_size(str(fake), Path("/x")), 8)
        fake.write_text("#!/bin/sh\necho '  [ 6] .init_array PROGBITS 0 0 8 00 WA 0 0 8'\n")
        self.assertEqual(build_compositor.ctors_size(str(fake), Path("/x")), 0)


class XkbTests(unittest.TestCase):
    def test_only_the_keymaps_symbol_sections_are_staged(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in build_compositor.STAGED_XKB:
                path = root / name
                path.parent.mkdir(exist_ok=True)
                data = "// Copyright example\n\n"
                for section in ("unused", *build_compositor.SYMBOLS.get(path.name, ()), "dvp"):
                    data += f'partial keypad_keys\nxkb_symbols "{section}" {{\n}};\n'
                path.write_text(data)
            staged = root / "staged"
            hashes = build_compositor.stage_xkb(root, staged)
            for name, expected in {"pc": ["pc105"], "us": ["basic"], "inet": ["evdev"],
                                   "srvr_ctrl": ["fkey2vt"], "keypad": ["x11", "operators"]}.items():
                path = staged / "symbols" / name
                self.assertEqual(re.findall(r'xkb_symbols "(.*?)"', path.read_text()), expected)
                self.assertEqual(hashes["stage/share/X11/xkb/symbols/" + name], build_compositor.digest(path))
            self.assertIn("Copyright example", (staged / "symbols/inet").read_text())
            (root / "symbols/us").write_text("")
            with self.assertRaisesRegex(ValueError, "us"):
                build_compositor.stage_xkb(root, staged)

    @unittest.skipUnless(os.environ.get("RELEASE_ARCHIVES"), "needs pinned keyboard data")
    def test_pinned_keyboard_sections_and_notices(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            pin = build_compositor.port_descriptors()["xkeyboard-config"]
            archive = build_compositor.admit_archive(Path(os.environ["RELEASE_ARCHIVES"]), pin)
            tree = build_compositor.extract(archive, pin, root)
            build_compositor.stage_xkb(tree, root / "stage")
            symbols = root / "stage/symbols"
            self.assertIn("Stanislav Brabec", (symbols / "inet").read_text())
            self.assertIn("English (US)", (symbols / "us").read_text())
            for path in symbols.iterdir():
                self.assertNotIn("License: BSD", path.read_text())
                for section in build_compositor.SYMBOLS[path.name]:
                    self.assertIn(f'xkb_symbols "{section}"', path.read_text())

    def test_xkbcommon_configuration(self):
        text = build_compositor.xkbcommon_config("1.7.0")
        self.assertIn('#define LIBXKBCOMMON_VERSION "1.7.0"', text)
        self.assertIn('#define DFLT_XKB_CONFIG_ROOT "/usr/share/X11/xkb"', text)
        self.assertIn("#define HAVE_SECURE_GETENV 1", text)
        self.assertNotIn("HAVE_MMAP", text)  # read, not mapped: no fstat of boot-archive files

    def test_the_staged_subset_fits_the_boot_archive(self):
        # tools/mkarchive.py's MAX_ENTRIES, shared with the rescue root and the programs.
        directories = {str(Path(p).parent) for p in build_compositor.STAGED_XKB}
        self.assertEqual(len(build_compositor.STAGED_XKB), 27)
        self.assertLessEqual(len(build_compositor.STAGED_XKB) + len(directories) + 4, 40)
        self.assertEqual(sorted(directories), ["compat", "keycodes", "symbols", "types"])


class PortTests(unittest.TestCase):
    def test_wayland_stack_descriptors_validate_and_pin(self):
        descriptors = ports.load()
        self.assertEqual(ports.validate(descriptors), [])
        expected = {"wayland": ("1.26.0", "64176eaa46e4969903e286f8e5ef8331affc17fdf03ac9b58381d2b23162b7a3"),
                    "wayland-protocols": ("1.50", "4460c20cfcf68b994a5ee206ed15fc19ad312f16c96075186e83b0e3f4aa48a5"),
                    "pixman": ("0.46.4", "d09c44ebc3bd5bee7021c79f922fe8fb2fb57f7320f55e97ff9914d2346a591c"),
                    "libxkbcommon": ("1.7.0", "65782f0a10a4b455af9c6baab7040e2f537520caa2ec2092805cdfd36863b247"),
                    "xkeyboard-config": ("2.43", "460cd2fd1e880a6f223951a6cbafb67a99569f7556360151e49b43e4e60601e9")}
        for name, (version, sha256) in expected.items():
            with self.subTest(port=name):
                self.assertEqual((descriptors[name]["version"], descriptors[name]["sha256"]), (version, sha256))
                self.assertEqual(descriptors[name]["build"]["system"], "sources")
                self.assertEqual(descriptors[name]["build"]["builder"], "tools/build_compositor.py")
                self.assertTrue(descriptors[name]["url"].startswith("https://"))
        patches = descriptors["wayland"]["build"]["patches"]
        self.assertEqual(sorted(p.name for p in (ROOT / "ports/wayland/patches").glob("*.patch")),
                         sorted(Path(p).name for p in patches))

    def test_a_sources_builder_must_live_under_tools(self):
        descriptors = json.loads(json.dumps(ports.load()))
        descriptors["pixman"]["build"]["builder"] = "../outside.py"
        self.assertTrue(any("builder" in error for error in ports.validate(descriptors)))
        descriptors["pixman"]["build"]["builder"] = "tools/missing.py"
        self.assertTrue(any("builder" in error for error in ports.validate(descriptors)))


class AdmissionTests(unittest.TestCase):
    def build_tree(self, osabi=3):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        files = {}
        for program in build_compositor.PROGRAMS:
            path = root / "stage/bin" / program
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"\x7fELF\x02\x01\x01" + bytes((osabi,)) + b"\x00" * 56)
            files[f"stage/bin/{program}"] = hashlib.sha256(path.read_bytes()).hexdigest()
        for relative in build_compositor.STAGED_XKB:
            path = root / "stage/share/X11/xkb" / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"// {relative}\n")
            files[f"stage/share/X11/xkb/{relative}"] = hashlib.sha256(path.read_bytes()).hexdigest()
        manifest = {**build_compositor.build_inputs(), "schema_version": 1, "name": "compositor", "architecture": "x86_64", "mode": "debug",
                    "status": "built-not-executed", "personality": {"elf_osabi": 3},
                    "programs": list(build_compositor.PROGRAMS), "files": files}
        (root / "manifest.json").write_text(json.dumps(manifest))
        return root

    def test_stale_control_implementation(self):
        root = self.build_tree()
        path = root / "manifest.json"
        manifest = json.loads(path.read_text())
        manifest.setdefault("sources", {})["apps/compositor/control.c"] = "0" * 64
        path.write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "stale or missing sources"):
            build_compositor.admit(root, hashlib.sha256(path.read_bytes()).hexdigest(), "x86_64")

    def test_scanner_rejects_a_changed_wayland_patch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "bin").mkdir()
            scanner = root / "bin/wayland-scanner"
            scanner.touch()
            sources = build_compositor.scanner_inputs()
            patch = next(name for name in sources if name.startswith("ports/wayland/patches/"))
            del sources[patch]
            (root / "manifest.json").write_text(json.dumps({
                "name": "wayland-scanner", "archive_sha256": ports.load()["wayland"]["sha256"],
                "files": {"bin/wayland-scanner": ports.digest(scanner)}, "sources": sources}))
            with self.assertRaisesRegex(ValueError, "stale"):
                build_compositor.admit_scanner(root)

    def test_a_complete_build_is_admitted(self):
        root = self.build_tree()
        pin = hashlib.sha256((root / "manifest.json").read_bytes()).hexdigest()
        self.assertEqual(build_compositor.admit(root, pin, "x86_64", "debug")["name"], "compositor")

    def test_only_the_explicit_ram_fixture_enables_reports(self):
        build = self.build_tree()
        root, fixture = build / "rescue", build / "fixture"
        (root / "bin").mkdir(parents=True)
        (root / "etc").mkdir()
        (root / "init").touch()
        objcopy = build / "objcopy"
        objcopy.write_text('#!/bin/sh\ncp "$2" "$3"\n')
        objcopy.chmod(0o755)
        subprocess.run([sys.executable, ROOT / "tools/package_compositor_fixture.py", "--arch", "x86_64",
                        "--mode", "debug", "--compositor-build", build, "--compositor-manifest-sha256",
                        build_compositor.digest(build / "manifest.json"), "--objcopy", objcopy,
                        "--rescue-root", root, "--out", fixture], check=True)
        self.assertFalse((root / "etc/gui-reports").exists())
        marker = fixture / "root/etc/gui-reports"
        self.assertEqual(marker.read_bytes(), b"")
        self.assertEqual(marker.stat().st_mode & 0o777, 0o600)
        self.assertIn(b"/etc/gui-reports", (fixture / "boot.okar").read_bytes())

    def test_unrecorded_file_or_redirected_directory_is_refused(self):
        root = self.build_tree()
        with self.assertRaisesRegex(ValueError, "profile"):
            build_compositor.admit(root, None, "x86_64", "release")
        extra = root / "stage/share/backup"
        extra.touch()
        with self.assertRaisesRegex(ValueError, "unexpected"):
            build_compositor.admit(root, None, "x86_64")
        extra.unlink()
        share = root / "stage/share"
        share.rename(root / "aside")
        share.symlink_to(root / "aside")
        with self.assertRaisesRegex(ValueError, "symlink"):
            build_compositor.admit(root, None, "x86_64")

    def test_strip_only_sees_a_verified_private_copy(self):
        build = self.build_tree()
        original = build / "stage/bin/compositor"
        manifest = build_compositor.admit(build, None, "x86_64")
        out = build / "out"
        (out / "bin").mkdir(parents=True)
        objcopy = out / "objcopy"
        objcopy.write_text(f'#!/bin/sh\necho replacement >"{original}"\ncp "$2" "$3"\n')
        objcopy.chmod(0o755)
        args = argparse.Namespace(compositor_build=build, desktop_build=None, desktop_backend="wayland", objcopy=objcopy)
        builds = {"compositor": manifest, "desktop": None}
        stage_rootfs.stage_desktop(out, args, builds)
        self.assertEqual(build_compositor.digest(out / "bin/compositor"), manifest["files"]["stage/bin/compositor"])
        with self.assertRaisesRegex(SystemExit, "changed during staging"):
            stage_rootfs.stage_desktop(out, args, builds)

    def test_strip_must_preserve_linux_and_abi_version(self):
        build = self.build_tree()
        manifest = build_compositor.admit(build, None, "x86_64")
        out = build / "out"
        (out / "bin").mkdir(parents=True)
        args = argparse.Namespace(compositor_build=build, desktop_build=None, desktop_backend="wayland", objcopy="objcopy")
        for offset in (7, 8):
            def corrupt(command, check):
                data = bytearray(Path(command[-2]).read_bytes())
                data[offset] ^= 1
                Path(command[-1]).write_bytes(data)

            with self.subTest(offset=offset), patch.object(subprocess, "run", side_effect=corrupt), \
                    self.assertRaisesRegex(SystemExit, "personality"):
                stage_rootfs.stage_desktop(out, args, {"compositor": manifest, "desktop": None})

    def test_changed_wayland_patch_is_refused(self):
        build = self.build_tree()
        path = build / "manifest.json"
        manifest = json.loads(path.read_bytes())
        patch = next(key for key in manifest["sources"] if key.startswith("ports/wayland/patches/"))
        manifest["sources"][patch] = "0" * 64
        path.write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "stale"):
            build_compositor.admit(build, None, "x86_64")

    def test_the_full_root_carries_the_keymap_sources(self):
        # The compositor refuses to start without /usr/share/X11/xkb.
        build = self.build_tree()
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            (out / "bin").mkdir()
            objcopy = out / "objcopy"
            objcopy.write_text('#!/bin/sh\ncp "$2" "$3"\n')
            objcopy.chmod(0o755)
            args = argparse.Namespace(compositor_build=build, desktop_build=None, desktop_backend="wayland", objcopy=objcopy)
            stage_rootfs.stage_desktop(out, args, {"compositor": build_compositor.admit(build, None, "x86_64"), "desktop": None})
            for relative in build_compositor.STAGED_XKB:
                staged = out / "usr/share/X11/xkb" / relative
                self.assertEqual(staged.read_text(), f"// {relative}\n")
                self.assertEqual(staged.stat().st_mode & 0o7777, 0o644)
            self.assertEqual((out / "usr/share/X11").stat().st_mode & 0o7777, 0o755)

    def test_refusals(self):
        root = self.build_tree()
        with self.assertRaisesRegex(ValueError, "pinned"):
            build_compositor.admit(root, "0" * 64, "x86_64")
        with self.assertRaisesRegex(ValueError, "profile"):
            build_compositor.admit(root, None, "rv64")
        (root / "stage/share/X11/xkb/symbols/us").write_text("tampered")
        with self.assertRaisesRegex(ValueError, "mismatch: stage/share/X11/xkb/symbols/us"):
            build_compositor.admit(root, None, "x86_64")
        (root / "stage/bin/wlprobe").write_bytes(b"tampered")
        with self.assertRaisesRegex(ValueError, "mismatch"):
            build_compositor.admit(root, None, "x86_64")
        native = self.build_tree(osabi=0)
        manifest = json.loads((native / "manifest.json").read_text())
        for program in build_compositor.PROGRAMS:
            manifest["files"][f"stage/bin/{program}"] = hashlib.sha256(
                (native / "stage/bin" / program).read_bytes()).hexdigest()
        (native / "manifest.json").write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "not marked Linux"):
            build_compositor.admit(native, None, "x86_64")


if __name__ == "__main__":
    unittest.main()
