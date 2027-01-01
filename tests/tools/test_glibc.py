"""Negative controls for the optional glibc build and guest boundary."""
import argparse
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools")]

import build_glibc as glibc
import test_glibc_guest as gate
import oap


LOADER = glibc.PROFILES["x86_64"].loader


class GlibcTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.build = Path(temp.name)
        self.root = self.build / "root"
        self.root.mkdir()
        self.port = json.loads(glibc.PORT.read_bytes())

    def test_wrong_input_fails_before_creation(self):
        args = argparse.Namespace(arch="x86_64", archive=glibc.PORT, out=self.build / "new")
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            glibc.build(args)
        args.arch = "rv32"
        with self.assertRaisesRegex(ValueError, "producer"):
            glibc.build(args)
        self.assertFalse(args.out.exists())

    def fixture(self):
        package = self.build / "stage"
        (package / "lib").mkdir(parents=True)
        for name in ("libc.so.6", Path(LOADER).name):
            (package / "lib" / name).write_bytes(name.encode())
        version = self.port["version"]
        blob = oap.pack("glibc", version, "x86_64", "store", package, [])
        (self.build / "packages").mkdir()
        self.file = self.build / "packages" / oap.package_filename("glibc", version)
        self.file.write_bytes(blob)
        tests = self.build / "tests"
        tests.mkdir()
        for name in gate.REQUIRED:
            (tests / name).write_bytes(name.encode())
        manifest = self.build / "manifest.json"
        manifest.write_text(json.dumps(dict(
            schema=1, architecture="x86_64", version=version, archive_sha256=self.port["sha256"],
            loader=LOADER, status="built", package=dict(producer=oap.producer_record(blob, [self.build])),
            tests=dict(programs={n: glibc.digest(tests / n) for n in gate.REQUIRED}, libstdcxx=None))))
        return glibc.digest(manifest)

    def test_stage_preserves_musl(self):
        pin = self.fixture()
        musl = self.root / "lib/ld-musl-x86_64.so.1"
        musl.parent.mkdir()
        musl.symlink_to("../usr/lib/libc.so")
        gate.stage(self.root, self.build, pin, "x86_64")
        self.assertEqual(musl.readlink(), Path("../usr/lib/libc.so"))
        self.assertEqual((self.root / LOADER[1:]).read_bytes(), Path(LOADER).name.encode())
        self.assertEqual((self.root / glibc.LIB[1:] / "libc.so.6").read_bytes(), b"libc.so.6")

    def test_wrong_manifest_or_package(self):
        pin = self.fixture()
        with self.assertRaisesRegex(ValueError, "manifest"):
            gate.stage(self.root, self.build, "0" * 64, "x86_64")
        self.file.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "producer hash"):
            gate.stage(self.root, self.build, pin, "x86_64")

    def test_wrong_probe(self):
        pin = self.fixture()
        (self.build / "tests/dynamic").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "probe hash"):
            gate.stage(self.root, self.build, pin, "x86_64")

    def test_refuse_host_link(self):
        pin = self.fixture()
        (self.root / "var").symlink_to(self.build)
        with self.assertRaisesRegex(ValueError, "symlink"):
            gate.stage(self.root, self.build, pin, "x86_64")
        self.assertFalse((self.build / "pkg").exists())

    def test_echo_is_not_execution_and_failures_do_not_hide_later_results(self):
        class Guest:
            serial = b"OK_DISTRIBUTION boot=complete\nOK_ROOT_TIMESTAMPS policy=maintained\n"

            def boot(self):
                pass

            def run(self, command):
                if command.startswith(gate.BIN + "static "):
                    return "OK_NATIVE scope=hardware fault=contained\n"
                if command.startswith(gate.BIN + "dynamic "):
                    return "GLIBC_PASS dynamic\r\nEXIT_ZERO\r\n"
                if command.startswith(gate.BIN + "features threads "):
                    return "GLIBC_PASS threads\n"
                return command + "\nexecve=-38\n" + "OK_SMP_KERNEL debug=1\n" * 100

        record = {"checks": {}, "architecture": "x86_64", "cpus": 1}
        with contextlib.redirect_stdout(io.StringIO()):
            gate.exercise(Guest(), False, record)
        for key in ("loader_cli", "threads", "static"):
            self.assertEqual(record["checks"][key], "FAIL")
        self.assertIn("execve=-38", record["failures"]["loader_cli"])
        self.assertIn("fault=contained", record["failures"]["static"])
        self.assertEqual(record["checks"]["dynamic_again"], "pass")
        self.assertIn("exceptions", record["skipped"])

    def staged(self, arch):
        package = self.build / "package"
        lib = package / "lib"
        lib.mkdir(parents=True)
        loader = glibc.PROFILES[arch].loader
        for name in ("libc.so.6", Path(loader).name):
            (lib / name).write_bytes(name.encode())
        tests = self.build / "tests"
        tests.mkdir()
        programs = {}
        for name in gate.REQUIRED | {"exceptions"}:
            (tests / name).write_bytes(name.encode())
            programs[name] = glibc.digest(tests / name)
        manifest = self.build / "manifest.json"
        manifest.write_text(json.dumps(dict(
            schema=2, architecture=arch, version=self.port["version"], archive_sha256=self.port["sha256"],
            loader=loader, status="staged", runtime=glibc.inventory(package),
            tests=dict(programs=programs, libstdcxx={"path": "test"}))))
        return glibc.digest(manifest)

    def test_cross_stage_requires_matching_profile_and_loader(self):
        pin = self.staged("rv64")
        with self.assertRaisesRegex(ValueError, "identity"):
            gate.stage(self.root, self.build, pin, "aarch64")
        gate.stage(self.root, self.build, pin, "rv64")
        loader = self.root / "lib/ld-linux-riscv64-lp64d.so.1"
        self.assertEqual(loader.read_text(), loader.name)
        for link in self.root.rglob("*"):
            if link.is_symlink():
                self.assertLess(len(str(link.readlink())), 60)
        self.assertFalse((self.build / "packages").exists())

    def test_cross_stage_detects_changed_runtime(self):
        pin = self.staged("i386")
        (self.build / "package/lib/libc.so.6").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "inventory"):
            gate.stage(self.root, self.build, pin, "i386")

    def test_cross_stage_refuses_runtime_symlinks(self):
        pin = self.staged("aarch64")
        (self.build / "package/lib/link").symlink_to("libc.so.6")
        with self.assertRaisesRegex(ValueError, "runtime entry"):
            gate.stage(self.root, self.build, pin, "aarch64")

    def test_full_gate_required_for_packaging(self):
        checks = dict.fromkeys(gate.CASES, "pass")
        checks.update(dict.fromkeys(("abi_survey", "sysv", "low", "loader_cli", "native_after", "dynamic_again"), "pass"))
        record = {"checks": checks}
        self.assertFalse(gate.passed(record))
        checks["exceptions"] = "pass"
        self.assertEqual(len(checks), 19)
        self.assertTrue(gate.passed(record))
        checks["low"] = "FAIL"
        self.assertFalse(gate.passed(record))

    def test_smp_requires_two_online_cpus(self):
        class Guest:
            serial = (b"OK_DISTRIBUTION boot=complete\nOK_ROOT_TIMESTAMPS policy=maintained\n"
                      b"OK_SMP scope=hardware cpus=2 online=1 ap_start=unsupported ipi=fail\n")

            def boot(self):
                pass

        with self.assertRaisesRegex(RuntimeError, "online"):
            gate.exercise(Guest(), True, {"architecture": "x86_64", "cpus": 2, "checks": {}})

    def test_survey_keeps_optional_errors_and_requires_working_controls(self):
        lines = [f"{name}={value}" for name, value in gate.ABI_CONTROLS.items()]
        lines.extend(["auxv_key=3", "auxv_key=4", "clone3=123", "wait4=123", "readlink_exe=28", "rseq=-38"])
        record = {}
        self.assertTrue(gate.survey(lines, record))
        self.assertEqual(record["auxv_keys"], [3, 4])
        self.assertEqual(record["syscalls"]["rseq"], -38)
        self.assertFalse(gate.survey([line for line in lines if line != "statx=0"], record))


if __name__ == "__main__":
    unittest.main()
