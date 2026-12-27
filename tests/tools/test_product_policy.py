"""Hosted models of the guest report switch and the target compiler driver."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_compositor  # noqa: E402
import musl_cc  # noqa: E402
import ports  # noqa: E402


class ProductPolicyTests(unittest.TestCase):
    def test_only_root_can_opt_in_and_the_decision_is_cached(self):
        with tempfile.TemporaryDirectory() as work:
            program = Path(work) / "policy"
            subprocess.run(["cc", "-std=c11", "-D_XOPEN_SOURCE=700", "-Dlstat=report_stat",
                            "-Wall", "-Wextra", "-Werror", "-I", ROOT / "lib/gui", ROOT / "lib/gui/report.c",
                            ROOT / "tests/desktop/report_policy.c", "-o", program], check=True)
            for state in ("absent", "user", "link", "writable", "nonempty"):
                with self.subTest(state=state):
                    env = dict(os.environ, GUI_REPORTS="1", OKGUI_TRACE="1")
                    self.assertEqual(subprocess.check_output([program, state], env=env), b"")
            allowed = subprocess.check_output([program, "root"], env=dict(os.environ, OKGUI_TRACE="0"))
            for record in (b"key=42", b"preedit=7879", b"commit=616263", b"row=1 text=616263"):
                self.assertIn(record, allowed)
        compositor = (ROOT / "apps/compositor/main.c").read_text()
        self.assertIn("comp_reports = gui_reports_enabled()", compositor)
        self.assertIn("comp_tracing = comp_reports &&", compositor)
        self.assertIn("comp_reports ? comp_token", (ROOT / "apps/compositor/window.c").read_text())

    def test_reports_are_enabled_on_the_private_disk_before_boot(self):
        for gate in ("desktop_apps", "desktop_clipboard", "desktop_shell", "desktop_workflow",
                     "input_method", "input_method_lock", "tablet_input"):
            with self.subTest(gate=gate):
                script = (ROOT / f"scripts/test_{gate}.py").read_text()
                enable = script.index("ds.enable_reports(disk)")
                self.assertLess(script.index("shutil.copy2(args.rootfs, disk)"), enable)
                self.assertLess(enable, script.index("Guest(args") if "Guest(args" in script else script.index("Guest(command"))
                self.assertNotIn("OKGUI_TRACE", script)
                self.assertNotIn("trace_clients", script)

    def test_compositor_binds_report_and_input_headers(self):
        sources = build_compositor.build_inputs()["sources"]
        for header in ("lib/gui/reports.h", "drivers/input/loss.h", "apps/compositor/input_dispatch.h",
                       "apps/compositor/input_batch.h", "apps/compositor/pointer_frame.h"):
            self.assertEqual(sources[header], build_compositor.digest(ROOT / header))

    def test_driver_maps_assertion_strings_in_c_and_cxx(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            profile = ports.driver_profile("x86_64", build / "musl", {"cflags": [], "ldflags": [], "mode": "debug"},
                                           {"compiler": "gcc", "bindir": str(build / "tc/bin")}, None, [], build)
            for suffix in ("c", "cc"):
                source = build / ("file." + suffix)
                source.write_text('const char* location = __FILE__;\n')
                obj = build / "file.o"
                subprocess.run(musl_cc.compile_command(profile, ["-c", str(source), "-o", str(obj)]), check=True)
                self.assertNotIn(os.fsencode(build), obj.read_bytes())
                self.assertIn(b"/usr/src/build/file.", obj.read_bytes())
            profile["frontend"] = {"path": "clang", "flags": [], "include": "/clang/include"}
            self.assertIn(f"-ffile-prefix-map={build}=/usr/src/build", musl_cc.compile_command(profile, []))
        supplement = (ROOT / "tools/mips64_softfp.py").read_text()
        for source in ("ROOT", "bindir.parent", "output"):
            self.assertIn(f"-ffile-prefix-map={{{source}}}=", supplement)
        flags = (ROOT / "xmake/arch.lua").read_text()
        for directory in ("os.projectdir()", "ok_user_kernel_sdk()"):
            self.assertIn(f'"-ffile-prefix-map=" .. {directory}', flags)
