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
        for name in ("libc.so.6", Path(glibc.LOADER).name):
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
            loader=glibc.LOADER, status="built", package=dict(producer=oap.producer_record(blob, [self.build])),
            tests=dict(programs={n: glibc.digest(tests / n) for n in gate.REQUIRED}, libstdcxx=None))))
        return glibc.digest(manifest)

    def test_stage_preserves_musl(self):
        pin = self.fixture()
        musl = self.root / "lib/ld-musl-x86_64.so.1"
        musl.parent.mkdir()
        musl.symlink_to("../usr/lib/libc.so")
        self.assertFalse(gate.stage(self.root, self.build, pin))
        self.assertEqual(musl.readlink(), Path("../usr/lib/libc.so"))
        self.assertEqual((self.root / glibc.LOADER[1:]).read_bytes(), Path(glibc.LOADER).name.encode())
        self.assertEqual((self.root / glibc.LIB[1:] / "libc.so.6").read_bytes(), b"libc.so.6")

    def test_wrong_manifest_or_package(self):
        pin = self.fixture()
        with self.assertRaisesRegex(ValueError, "manifest"):
            gate.stage(self.root, self.build, "0" * 64)
        self.file.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "producer hash"):
            gate.stage(self.root, self.build, pin)

    def test_wrong_probe(self):
        pin = self.fixture()
        (self.build / "tests/dynamic").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "probe hash"):
            gate.stage(self.root, self.build, pin)

    def test_refuse_host_link(self):
        pin = self.fixture()
        (self.root / "var").symlink_to(self.build)
        with self.assertRaisesRegex(ValueError, "symlink"):
            gate.stage(self.root, self.build, pin)
        self.assertFalse((self.build / "pkg").exists())

    def test_echo_is_not_execution_and_failures_do_not_hide_later_results(self):
        class Guest:
            serial = b"OK_DISTRIBUTION boot=complete\nOK_ROOT_TIMESTAMPS policy=maintained\n"

            def boot(self):
                pass

            def run(self, command):
                if command.startswith(gate.BIN + "dynamic "):
                    return "GLIBC_PASS dynamic\r\nEXIT_ZERO\r\n"
                if command.startswith(gate.BIN + "features threads "):
                    return "GLIBC_PASS threads\n"
                return command + "\nexecve=-38\n" + "OK_SMP_KERNEL debug=1\n" * 100

        record = {"checks": {}}
        with contextlib.redirect_stdout(io.StringIO()):
            gate.exercise(Guest(), False, record)
        for key in ("loader_cli", "threads", "static"):
            self.assertEqual(record["checks"][key], "FAIL")
        self.assertIn("execve=-38", record["failures"]["loader_cli"])
        self.assertEqual(record["checks"]["dynamic_again"], "pass")
        self.assertIn("exceptions", record["skipped"])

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
