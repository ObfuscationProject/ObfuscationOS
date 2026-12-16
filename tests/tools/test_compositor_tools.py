"""WT3.2 compositor tooling: the build tool's configuration and admission, the
ports descriptors, and the guest harness's digest, frame and screendump checks.
No guest, cross compiler or archive is needed here; the hosted model test is
tests/compositor/run_host_tests.py and the guest gate scripts/test_compositor.py."""

import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "scripts"))
import build_compositor  # noqa: E402
import ports  # noqa: E402

spec = importlib.util.spec_from_file_location("compositor_harness", ROOT / "scripts/test_compositor.py")
harness = importlib.util.module_from_spec(spec)
spec.loader.exec_module(harness)

ARCHES = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc")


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
    return (f"OK_COMPOSITOR toplevel=mapped surface=1 title=wlprobe app_id=x x=160 y=120 width=320 height=240\n"
            f"OK_COMPOSITOR frame=2 sequence=24 rect={rect} rect_digest=0x{composed} frame_digest=0x0000abcd\n"
            + client)


WINDOW = {"x": 160, "y": 120, "width": 320, "height": 240}


class FrameCheckTests(unittest.TestCase):
    def test_a_consistent_chain_passes(self):
        record = harness.frame_checks(transcript(), "A", WINDOW)
        self.assertEqual(record["client_digest"], "0x141c2fa5")
        self.assertEqual(record["vblank_sequence"], 24)

    def test_a_composed_frame_that_differs_fails(self):
        with self.assertRaisesRegex(RuntimeError, "no presented frame"):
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
        text = transcript().replace("digest=0x141c2fa5\n", "digest=0x00000001\n")
        with self.assertRaisesRegex(RuntimeError, "differs from the pattern"):
            harness.frame_checks(text, "A", WINDOW)


class ScreendumpTests(unittest.TestCase):
    def dump(self, pattern, background=(0x20, 0x30, 0x40), size=(640, 480)):
        width, height = size
        pixels = bytearray()
        for y in range(height):
            for x in range(width):
                if WINDOW["x"] <= x < WINDOW["x"] + WINDOW["width"] and WINDOW["y"] <= y < WINDOW["y"] + WINDOW["height"]:
                    value = harness.pattern_pixel(pattern, x - WINDOW["x"], y - WINDOW["y"], 320, 240)
                    pixels += bytes(((value >> 16) & 255, (value >> 8) & 255, value & 255))
                else:
                    pixels += bytes(background)
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        path = Path(directory.name) / "dump.ppm"
        path.write_bytes(f"P6\n{width} {height}\n255\n".encode() + bytes(pixels))
        return path

    def test_the_drawn_pattern_passes(self):
        result = harness.check_screendump(self.dump("B"), "B", WINDOW, (640, 480))
        self.assertEqual(result["background"], (0x20, 0x30, 0x40))

    def test_another_pattern_background_or_size_fails(self):
        with self.assertRaisesRegex(RuntimeError, "expected pattern A"):
            harness.check_screendump(self.dump("C"), "A", WINDOW, (640, 480))
        with self.assertRaisesRegex(RuntimeError, "background"):
            harness.check_screendump(self.dump("A", background=(0, 0, 0)), "A", WINDOW, (640, 480))
        with self.assertRaisesRegex(RuntimeError, "expected 800x600"):
            harness.check_screendump(self.dump("A"), "A", WINDOW, (800, 600))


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


class PortTests(unittest.TestCase):
    def test_wayland_stack_descriptors_validate_and_pin(self):
        descriptors = ports.load()
        self.assertEqual(ports.validate(descriptors), [])
        expected = {"wayland": ("1.26.0", "64176eaa46e4969903e286f8e5ef8331affc17fdf03ac9b58381d2b23162b7a3"),
                    "wayland-protocols": ("1.50", "4460c20cfcf68b994a5ee206ed15fc19ad312f16c96075186e83b0e3f4aa48a5"),
                    "pixman": ("0.46.4", "d09c44ebc3bd5bee7021c79f922fe8fb2fb57f7320f55e97ff9914d2346a591c")}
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
        manifest = {"schema_version": 1, "name": "compositor", "architecture": "x86_64", "mode": "debug",
                    "status": "built-not-executed", "personality": {"elf_osabi": 3},
                    "programs": list(build_compositor.PROGRAMS), "files": files}
        (root / "manifest.json").write_text(json.dumps(manifest))
        return root

    def test_a_complete_build_is_admitted(self):
        root = self.build_tree()
        pin = hashlib.sha256((root / "manifest.json").read_bytes()).hexdigest()
        self.assertEqual(build_compositor.admit(root, pin, "x86_64", "debug")["name"], "compositor")

    def test_refusals(self):
        root = self.build_tree()
        with self.assertRaisesRegex(ValueError, "pinned"):
            build_compositor.admit(root, "0" * 64, "x86_64")
        with self.assertRaisesRegex(ValueError, "profile"):
            build_compositor.admit(root, None, "rv64")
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
