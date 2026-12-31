"""Hosted startup accounting and first-use allocation checks."""
import contextlib
import io
import os
import struct
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "scripts")]
import boot_times
import startup
import startup_flags
import startup_size


class StartupTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)

    def compile(self, *args, source=None):
        binary = self.work / "binary"
        subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
                        "-Werror", "-Wno-unused-parameter", "-I.", "-Ilib/gui", *args,
                        *(["-x", "c", "-"] if source else []), "-o", binary],
                       cwd=ROOT, text=True, input=source, check=True)
        return binary

    def test_marks(self):
        source = '''
#include "apps/lib/startup.h"
#include <errno.h>
int main(void) {
    int evaluated = 0;
    errno = EDOM;
    STARTUP("pid1", "start");
    STARTUP_WAIT("pid1", (++evaluated, "pkg"));
    for (int i = 0; i < 2; ++i) { STARTUP_ONCE("pid1", "ready"); }
    return evaluated != OK_STARTUP_TRACE || errno != EDOM;
}
'''
        with patch.dict(os.environ, OK_STARTUP_TRACE="0"):
            binary = self.compile(*startup_flags.compile_flags(False), source=source)
            self.assertNotIn(b"OK_STARTUP", binary.read_bytes())
            self.assertEqual(subprocess.check_output([binary]), b"")
        with patch.dict(os.environ, OK_STARTUP_TRACE="1"):
            binary = self.compile(*startup_flags.compile_flags(True), *startup_flags.link_flags(True), source=source)
            rows, bad = startup.parse(subprocess.check_output([binary], text=True).splitlines())
            self.assertFalse(bad)
            self.assertEqual([r.step for r in rows], ["start", "wait", "ready"])
            self.assertEqual(rows[1].detail, "pkg")

    def test_release_removes_unused_storage(self):
        source = "char unused[65536]; int main(void) { return 0; }"
        release = self.compile(*startup_flags.compile_flags(True), *startup_flags.link_flags(True), source=source)
        self.assertLess(startup_size.elf(release.read_bytes())[1], 16)

    def test_build_variant(self):
        import build_desktop
        import build_net_services
        import build_packages
        import ports

        files = {"netd": [ROOT / "apps/net/netd.c"]}
        with patch.dict(os.environ, OK_STARTUP_TRACE="0"):
            ordinary = build_net_services.build_inputs(files)
        with patch.dict(os.environ, OK_STARTUP_TRACE="1"):
            traced = build_net_services.build_inputs(files)
        self.assertIn("apps/lib/startup.h", ordinary["sources"])
        with self.assertRaisesRegex(ValueError, "startup_trace"):
            ports.check_inputs({"name": "net-services", **ordinary}, traced)

        for build, shared in ((build_packages.build_inputs, "tests/store/peer.c"),
                              (build_desktop.build_inputs, "apps/gui/about/main.c"),
                              (lambda: build_desktop.build_inputs(True), "apps/gui/installer/flow.c")):
            with patch.dict(os.environ, OK_STARTUP_TRACE="0"):
                ordinary = build()
            with patch.dict(os.environ, OK_STARTUP_TRACE="1"):
                traced = build()
            for source in ("apps/lib/startup.h", shared):
                self.assertIn(source, ordinary["sources"])
            with self.assertRaisesRegex(ValueError, "startup_trace"):
                ports.check_inputs({"name": "model", **ordinary}, traced)

    def test_boot_times(self):
        def service(event, stamp, gen=1):
            return (f"NATIVE_PID1 scope=hardware profile=dependency-graph-v1 event={event} service=devd "
                    f"pid=3 generation={gen} time_ms={stamp} next_ms=0 errno=0 status=0")

        lines = [
            "host_us=100000 OK_BOOT_MEMORY version=1",
            "OK_STARTUP us=1000 pid=1 task=pid1 step=start peer=-",
            service("launch", 2), service("notify-ready", 3, gen=2),
            "OK_STARTUP us=5250 pid=3 task=devd step=ready peer=-",
            "host_us=120000 OK_STARTUP us=7000 pid=5 task=greeter step=ready peer=login",
            "OK_GREETER frame=2 secret=empty mode=login",
            service("notify-ready", 8),
            "OK_STARTUP us=9000 pid=5 task=greeter step=login-submit peer=-",
            "OK_SESSIOND event=authenticate result=denied",
            "host_us=145000 OK_STARTUP us=15000 pid=5 task=greeter step=login-submit peer=-",
            "OK_GREETER request=3 result=sent",
            "host_us=170000 OK_STARTUP us=23500 pid=6 task=shell step=ready peer=-",
            "OK_DESKTOP frame=1 surface=panel size=1024x34",
            "OK_SESSIOND event=greeter pid=8 mode=lock",
            "OK_STARTUP us=24000 pid=8 task=greeter step=ready peer=lock",
            "OK_SESSIOND event=greeter pid=9 mode=login",
            "OK_GREETER frame=1 secret=empty mode=enroll",
            "OK_GREETER request=2 result=sent",
            "OK_GREETER frame=2 secret=empty busy=1 running=2 elapsed=4",
            "OK_DESKTOP frame=1 surface=panel size=1024x34",
        ]
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            boot_times.report(lines)
        text = " ".join(output.getvalue().split())
        self.assertIn("devd notify-ready 3-8 2.000 8.000 6.000 - 5.250", text)
        self.assertIn("kernel to first form 1-6 - 7.000 - 20.000", text)
        self.assertIn("PID 1 to first form 2-6 1.000 7.000 6.000 -", text)
        self.assertEqual(text.count("form login"), 1)
        self.assertNotIn("form lock", text)
        self.assertEqual(text.count("submit to panel"), 2)
        self.assertIn("submit to panel 11-13 15.000 23.500 8.500 25.000", text)
        self.assertIn("submit to panel (>=4s) 19-21 - - - -", text)
        with self.assertRaises(ValueError):
            boot_times.report(lines + lines)

    def test_timeline(self):
        lines = []

        def mark(t, name, step, peer="-", pid=1):
            lines.append(f"[serial] OK_STARTUP us={1000*t} pid={pid} task={name} step={step} peer={peer}\r\n")

        def supervisor(t, name, pid, event, generation=1):
            lines.append(f"NATIVE_PID1 scope=hardware profile=dependency-graph-v1 event={event} service={name} "
                         f"pid={pid} generation={generation} time_ms={t} next_ms=0 errno=0 status=0")

        mark(1, "pid1", "start")
        mark(2, "pid1", "wait", "pkg")
        mark(4, "pid1", "recovered")
        for name in ("devd", "seatd"):
            mark(5, "sessiond", "needs", name)
        supervisor(6, "devd", 3, "launch")
        supervisor(7, "seatd", 4, "launch")
        supervisor(9, "seatd", 4, "notify-ready")
        supervisor(12, "devd", 3, "notify-ready")
        supervisor(13, "sessiond", 5, "launch")
        supervisor(17, "sessiond", 5, "notify-ready")
        mark(16, "sessiond", "greeter-launched", pid=5)
        mark(21, "greeter", "ready", pid=6)
        mark(50, "sessiond", "auth-start", pid=5)
        mark(60, "sessiond", "auth-cancel", pid=5)
        mark(121, "sessiond", "auth-start", pid=5)
        mark(123, "sessiond", "auth-done", pid=5)
        mark(124, "sessiond", "shell-launched", pid=5)
        mark(125, "shell", "wait", "compositor", 7)
        mark(129, "shell", "ready", pid=7)
        mark(150, "shell", "menu-start", pid=7)
        mark(152, "shell", "menu-entries", pid=7)
        mark(156, "shell", "menu-ready", pid=7)
        supervisor(130, "devd", 3, "reap")
        supervisor(135, "devd", 8, "launch", 2)
        supervisor(138, "devd", 8, "exec-failed", 2)
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            startup.report(reversed(lines + ["OK_STARTUP us=bogus"]))
        text = output.getvalue()
        self.assertIn("10.000  devd/3 (6.000) -> sessiond/5 (4.000)", text)
        self.assertIn("Desktop waits through first frames (ms) 18.000", text)
        self.assertIn("Last auth start to shell frame ms 8.000", text)
        self.assertIn("First menu request to frame ms 6.000", text)
        self.assertIn("accounts (auth) cancelled", text)
        self.assertIn("exec-failed", text)
        self.assertIn("Incomplete records skipped = 1", text)
        with self.assertRaises(ValueError):
            startup.report(lines + lines)
        with self.assertRaises(ValueError):
            startup.report([])

    def test_big_endian_loads(self):
        image = bytearray(52 + 2 * 32)
        image[:6] = b"\x7fELF\x01\x02"
        struct.pack_into(">III6H", image, 28, 52, 0, 0, 52, 32, 2, 0, 0, 0)
        # Both loads cover page two. Only the first page has file contents.
        struct.pack_into(">8I", image, 52, 1, 0, 4096, 0, 5, 4097, 6, 4096)
        struct.pack_into(">8I", image, 84, 1, 0, 8208, 0, 0, 4096, 6, 4096)
        self.assertEqual(startup_size.elf(image)[:2], (1, 2))

    def test_inventory(self):
        binary = self.compile("-g", source="char pages[8193]; int main(void) { return pages[1]; }")
        data = binary.read_bytes()
        fields = startup_size.elf(data)
        self.assertGreaterEqual(fields[1], 2)
        self.assertGreater(fields[5], 0)
        package = startup_size.oap.pack("example", "1", "x86_64", "system", self.work, [])
        (self.work / "example.pkg").write_bytes(package)
        output = io.StringIO()
        self.assertEqual(startup_size.part(Path("bin/setupd")), "startup")
        with patch.object(startup_size.oap, "EXTENSION", ".pkg"), contextlib.redirect_stdout(output):
            self.assertEqual(startup_size.part(Path("example.pkg")), "archives")
            startup_size.inventory(self.work)
        self.assertIn(f"root total={len(data)+len(package)} ", output.getvalue())
        self.assertIn(f"Identical bytes {len(data)} binary example.pkg!binary", output.getvalue())

    def test_messages(self):
        binary = self.compile("lib/gui/report.c", "-pthread", "-ffunction-sections", "-Wl,--gc-sections",
                              source='''
#include "gui.h"
int main(void) {
    gui_message("short\\n");
    gui_message("%040000d", 0);
    gui_best_effort_messages();
    gui_message("%01000d\\n", 1);
}
''')
        self.assertLess(startup_size.elf(binary.read_bytes())[1], 2)
        self.assertEqual(subprocess.check_output([binary], timeout=5),
                         b"short\n" + b"0" * 32767 + b"\n" + b"0" * 999 + b"1\n")

    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "requires an exported SDK")
    def test_sessiond_close_ranges(self):
        binary = self.compile("-D_GNU_SOURCE", "-DOK_SDK_MAX_PROCESS_FDS=1024", "-idirafter", "lib/okcrt/include",
                              "-I" + os.environ["OK_TEST_KERNEL_SDK"] + "/include", "-ffunction-sections",
                              "-Wl,--gc-sections", "tests/sessiond_close_tests.c")
        subprocess.run([binary], cwd=self.work, check=True, timeout=5)

    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "requires an exported SDK")
    def test_zero_storage(self):
        for source in ["login/main", "admind/change", "sessiond/accounts", "devd/main"]:
            with self.subTest(source=source):
                binary = self.compile("-ffreestanding", "-O2", "-Ilib/okcrt/include", "-Isdk/include",
                                      "-I" + os.environ["OK_TEST_KERNEL_SDK"] + "/include", "-c", f"apps/{source}.c")
                # No initialized registry workspace or complete device rule table.
                self.assertLess(startup_size.elf(binary.read_bytes())[4], 1024)

    @unittest.skipUnless(os.environ.get("OK_TEST_DESKTOP_HOST"), "requires hosted desktop fonts and libraries")
    def test_greeter_snapshot_order(self):
        build = Path(os.environ["OK_TEST_DESKTOP_HOST"]).resolve()
        binary = self.compile("-Iapps/gui/session", "-ffunction-sections", "-Wl,--gc-sections",
                              "tests/desktop/greeter_startup_tests.c", "apps/gui/greeter/greeter.c",
                              "apps/gui/session/client.c", "apps/gui/installer/flow.c", "apps/gui/installer/view.c",
                              "apps/gui/installer/client.c",
                              *(build / "lib" / lib for lib in ("libokgui.a", "libharfbuzz.a", "libfreetype.a")),
                              "-lm", "-pthread")
        for trace in ("0", "1"):
            output = subprocess.check_output([binary, build / "stage/share/fonts/okgui"], cwd=self.work, text=True,
                                             env=dict(os.environ, OKGUI_TRACE=trace), timeout=10)
            marks, bad = startup.parse(output.splitlines())
            self.assertFalse(bad)
            expected = [("ready", "enroll"), ("ready", "login"), ("login-submit", "-"),
                        ("ready", "login"), ("login-submit", "-"),
                        ("ready", "login"), ("ready", "lock"), ("ready", "enroll")]
            self.assertEqual([(m.step, m.detail) for m in marks], expected if trace == "1" else [])

    @unittest.skipUnless(os.environ.get("OK_TEST_DESKTOP_HOST"), "requires hosted desktop fonts and libraries")
    def test_first_setup_presentation(self):
        build = Path(os.environ["OK_TEST_DESKTOP_HOST"]).resolve()
        source = self.work / "first.c"
        source.write_text('''
#define main greeter_main
#include "apps/gui/greeter/main.c"
#undef main
#include <assert.h>
int main(int argc, char** argv)
{
    static struct greeter g;
    static uint32_t pixels[1024 * 768];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 1024, 768, 1024);
    gui_font_data* data = gui_font_data_load(argv[1]);
    assert(data && !gr_init(&g.app, data, 1024, 768, 0));
    setup_init(&g.first, 1, NULL);
    assert(wizard(&g) && setup_fonts(&g.first, data));
    presented(&g, 1, 0);
    draw(&g, &canvas);
    presented(&g, 2, 0);
    presented(&g, 3, 0);
    setup_free(&g.first);
    gr_free(&g.app);
    gui_font_data_free(data);
}
''')
        binary = self.compile("-DOK_STARTUP_TRACE=1", "-Iapps/gui/session", "-ffunction-sections",
                              "-Wl,--gc-sections", source, "apps/gui/greeter/greeter.c", "apps/gui/session/client.c",
                              "apps/gui/installer/flow.c", "apps/gui/installer/view.c", "apps/gui/installer/client.c",
                              *(build / "lib" / lib for lib in ("libokgui.a", "libharfbuzz.a", "libfreetype.a")),
                              "-lm", "-pthread")
        output = subprocess.check_output([binary, build / "stage/share/fonts/okgui"], cwd=self.work, text=True)
        marks, bad = startup.parse(output.splitlines())
        self.assertFalse(bad)
        self.assertEqual([m.step for m in marks], ["wait", "ready"])
        self.assertEqual(marks[0].detail, "compositor")

    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "requires a native window SDK")
    def test_desktop(self):
        binary = self.compile("-I" + os.environ["OK_TEST_KERNEL_SDK"] + "/include", "-Iapps/gui/desktop",
                              "-DOK_GUI_NATIVE", "-ffunction-sections", "-Wl,--gc-sections",
                              "-Wl,--wrap=ioctl,--wrap=read,--wrap=gui_read_regular",
                              "tests/desktop/startup_tests.c", "apps/gui/desktop/entries.c", "lib/gui/names.c",
                              "lib/gui/canvas.c", "lib/gui/fileio.c")
        subprocess.run([binary], cwd=self.work, check=True, timeout=10)
