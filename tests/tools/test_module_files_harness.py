"""The module files gate's line parsing and verdicts, and the fixture packager's
admission of the musl probe build (no guest runs here; scripts/test_module_files.py
is the guest gate)."""

import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "scripts"))
spec = importlib.util.spec_from_file_location("module_files_harness", root / "scripts" / "test_module_files.py")
harness = importlib.util.module_from_spec(spec)
spec.loader.exec_module(harness)
spec = importlib.util.spec_from_file_location("module_files_package", root / "tools" / "package_module_files_fixture.py")
package = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package)

NATIVE = (b"OK_MODULE_FILES_GATE probe=native open=pass ioctl=pass efault=pass read_eagain=pass read_wake=pass "
          b"poll=pass epoll=n/a anon=pass scm_rights=pass threads=n/a pio=pass anon_stat=pass signal_read=absent signal_wait=absent mmap=absent mmap_module=absent windows=pass window_input=pass events=pass close=pass "
          b"result=pass\r\n")
MUSL = (b"OK_MODULE_FILES_GATE probe=musl open=pass ioctl=pass efault=pass read_eagain=pass read_wake=pass "
        b"poll=pass epoll=pass anon=pass scm_rights=pass threads=pass pio=pass anon_stat=pass signal_read=pass signal_wait=n/a mmap=pass mmap_module=built map_info=pass "
        b"map_fault=pass map_evict=pass windows=pass window_input=pass events=pass close=pass result=pass\r\n")


def parse(line):
    match = harness.GATE.search(line)
    return match.group(1).decode(), harness.gate_fields(match), match.group(3).decode()


class GateLineTests(unittest.TestCase):
    def test_passing_lines(self):
        for line in (NATIVE, MUSL):
            probe, fields, verdict = parse(line)
            harness.check_probe(probe, fields, verdict, require_mmap=False)

    def test_absent_mmap_is_refused_on_request(self):
        probe, fields, verdict = parse(NATIVE)
        with self.assertRaisesRegex(RuntimeError, "require-mmap"):
            harness.check_probe(probe, fields, verdict, require_mmap=True)
        probe, fields, verdict = parse(MUSL)
        harness.check_probe(probe, fields, verdict, require_mmap=True)

    def test_absent_signals_are_refused_on_request(self):
        probe, fields, verdict = parse(NATIVE)
        harness.check_probe(probe, fields, verdict, require_mmap=False)
        with self.assertRaisesRegex(RuntimeError, "require-signals"):
            harness.check_probe(probe, fields, verdict, require_mmap=False, require_signals=True)
        # One CPU: the in-place wait checks read n/a.
        probe, fields, verdict = parse(MUSL)
        harness.check_probe(probe, fields, verdict, require_mmap=True, require_signals=True)
        with self.assertRaisesRegex(RuntimeError, "signal_wait"):
            harness.check_probe(probe, fields, verdict, require_mmap=True, require_signals=True, smp=4)
        # Several CPUs: they must pass.
        smp = MUSL.replace(b"signal_wait=n/a", b"signal_wait=pass")
        probe, fields, verdict = parse(smp)
        harness.check_probe(probe, fields, verdict, require_mmap=True, require_signals=True, smp=4)
        with self.assertRaisesRegex(RuntimeError, "signal_wait"):
            harness.check_probe(probe, fields, verdict, require_mmap=True, require_signals=True)
        probe, fields, verdict = parse(smp.replace(b"signal_wait=pass", b"signal_wait=fail"))
        with self.assertRaisesRegex(RuntimeError, "signal_wait"):
            harness.check_probe(probe, fields, verdict, require_mmap=False, smp=4)

    def test_the_kernel_call_signal_marker(self):
        line = (b"OK_MODULE_CALL_SIGNALS scope=hardware completed=pass interrupted=pass uninterruptible=pass "
                b"outside=pass completed_ms=20 interrupted_ms=0 lock_violations=0 result=pass\r\n")
        self.assertEqual(harness.CALL_SIGNALS.search(line).group(1), b"pass")
        self.assertEqual(harness.CALL_SIGNALS.search(line.replace(b"result=pass", b"result=fail")).group(1), b"fail")

    def test_a_failed_field_fails(self):
        for name in (b"read_wake", b"scm_rights", b"windows", b"events", b"close"):
            with self.subTest(name=name):
                line = MUSL.replace(name + b"=pass", name + b"=fail")
                probe, fields, verdict = parse(line)
                with self.assertRaises(RuntimeError):
                    harness.check_probe(probe, fields, verdict, require_mmap=False)

    def test_a_failed_mapping_sub_check_fails(self):
        probe, fields, verdict = parse(MUSL.replace(b"map_evict=pass", b"map_evict=fail"))
        with self.assertRaisesRegex(RuntimeError, "map_evict"):
            harness.check_probe(probe, fields, verdict, require_mmap=False)

    def test_the_musl_probe_must_run_epoll_and_threads(self):
        probe, fields, verdict = parse(MUSL.replace(b"threads=pass", b"threads=n/a"))
        with self.assertRaisesRegex(RuntimeError, "threads"):
            harness.check_probe(probe, fields, verdict, require_mmap=False)

    def test_the_native_probe_reports_no_epoll(self):
        probe, fields, verdict = parse(NATIVE.replace(b"epoll=n/a", b"epoll=pass"))
        with self.assertRaisesRegex(RuntimeError, "epoll"):
            harness.check_probe(probe, fields, verdict, require_mmap=False)

    def test_a_failed_verdict_fails(self):
        probe, fields, _ = parse(NATIVE)
        with self.assertRaisesRegex(RuntimeError, "result=fail"):
            harness.check_probe(probe, fields, "fail", require_mmap=False)

    def test_unknown_mmap_state_fails(self):
        probe, fields, verdict = parse(NATIVE.replace(b"mmap=absent", b"mmap=maybe"))
        with self.assertRaisesRegex(RuntimeError, "mmap=maybe"):
            harness.check_probe(probe, fields, verdict, require_mmap=False)


class PackagerAdmissionTests(unittest.TestCase):
    def build(self, directory, **changes):
        build = Path(directory)
        elf = build / "bootstrap.elf"
        elf.write_bytes(b"\x7fELF\x02\x01\x01\x03" + bytes(56))
        manifest = {"architecture": "x86_64", "mode": "debug", "status": "built-not-executed", "executed": False,
                    "probe_sha256": package.digest(package.PROBE_SOURCE),
                    "elf_sha256": hashlib.sha256(elf.read_bytes()).hexdigest()}
        manifest.update(changes)
        (build / "manifest.json").write_text(json.dumps(manifest))
        return build, package.digest(build / "manifest.json")

    def test_admits_the_exact_build(self):
        with tempfile.TemporaryDirectory() as directory:
            build, pin = self.build(directory)
            self.assertEqual(package.admit_musl_probe(build, pin, "x86_64", "debug")["mode"], "debug")

    def test_refuses_a_wrong_pin_profile_or_source(self):
        cases = ({}, {"architecture": "arm32"}, {"probe_sha256": "0" * 64}, {"status": "build-failed"})
        for index, changes in enumerate(cases):
            with self.subTest(changes=changes), tempfile.TemporaryDirectory() as directory:
                build, pin = self.build(directory, **changes)
                with self.assertRaises(SystemExit):
                    package.admit_musl_probe(build, "f" * 64 if index == 0 else pin, "x86_64", "debug")


if __name__ == "__main__":
    unittest.main()
