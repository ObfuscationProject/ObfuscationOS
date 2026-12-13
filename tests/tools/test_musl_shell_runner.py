import importlib.util
import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
spec = importlib.util.spec_from_file_location("musl_shell_runner", ROOT / "scripts/test_musl_shell.py")
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


class SuiteJudgementTests(unittest.TestCase):
    SERIAL = (b"PASS: cat-prints-a-file\r\nFAIL: touch-creates-file\nSKIPPED: tar (not built)\n"
              b"UNTESTED: cpio-extracts-zero-length-hardlinks\nPASS: sed s///g\n")

    def test_parses_runtest_lines(self):
        self.assertEqual(runner.suite_results(self.SERIAL), {
            "cat-prints-a-file": "PASS", "touch-creates-file": "FAIL", "tar (not built)": "SKIPPED",
            "cpio-extracts-zero-length-hardlinks": "UNTESTED", "sed s///g": "PASS"})

    def test_kernel_failure_line(self):
        serial = b"oksh> \r\nOK_TEST_FAIL native-runtime=private MIPS handler resume unverified\r\nmore\n"
        self.assertEqual(runner.kernel_failure(serial), "OK_TEST_FAIL native-runtime=private MIPS handler resume unverified")
        self.assertIsNone(runner.kernel_failure(b"OK_TEST_PASS arch=mips\n"))

    def test_unlisted_failure_fails_the_gate(self):
        verdict = runner.judge_suite(runner.suite_results(self.SERIAL), {})
        self.assertEqual(verdict["status"], "fail")
        self.assertEqual(verdict["unexpected_failures"], ["touch-creates-file"])
        self.assertEqual(verdict["passed"], 2)

    def test_reviewed_failures_pass_and_stale_entries_fail(self):
        results = runner.suite_results(self.SERIAL)
        self.assertEqual(runner.judge_suite(results, {"touch-creates-file": "utimensat"})["status"], "pass")
        stale = runner.judge_suite(results, {"touch-creates-file": "utimensat", "sed s///g": "old"})
        self.assertEqual((stale["status"], stale["expected_failures_now_passing"]), ("fail", ["sed s///g"]))
        self.assertEqual(runner.judge_suite({}, {})["status"], "fail")

    def test_suite_plan_needs_applets_and_causes(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "plan"
            path.write_text("# comment\napplets echo cut\ntouch-creates-file\tutimensat is not routed\n")
            self.assertEqual(runner.suite_plan(path), (["echo", "cut"], {"touch-creates-file": "utimensat is not routed"}))
            for bad in ("applets echo\ntouch-creates-file\n", "applets echo\na\tx\na\ty\n", "applets echo\n\treason\n",
                        "a\tx\n", "applets a\napplets b\n"):
                path.write_text(bad)
                with self.assertRaises(ValueError, msg=bad):
                    runner.suite_plan(path)

    def test_repository_gate_plan_is_well_formed(self):
        applets, expected = runner.suite_plan(ROOT / "ports/busybox/testsuite-gate.txt")
        selected = {line.split("=")[0][7:].lower() for line in (ROOT / "ports/busybox/busybox.config").read_text().splitlines()
                    if line.startswith("CONFIG_") and line.endswith("=y")}
        self.assertTrue(set(applets) <= selected, set(applets) - selected)
        self.assertTrue(all(expected.values()))
        profiles = {"i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc"}
        checks = set(re.findall(r"^\s*check (\w+) ", (ROOT / "tests/userland/sh-acceptance.sh").read_text(), re.M))
        for arch in profiles:
            self.assertTrue(set(runner.sh_plan(ROOT / "ports/busybox/testsuite-gate.txt", arch)) <= checks)
        for line in (ROOT / "ports/busybox/testsuite-gate.txt").read_text().splitlines():
            if line.startswith(runner.SH_PLAN_PREFIX):
                self.assertTrue(set(line.split("\t")[0].split()[2].split(",")) <= profiles, line)


class ShJudgementTests(unittest.TestCase):
    PASSING = b"OK_MUSL_SH_CHECK a=pass\r\nOK_MUSL_SH_CHECK b=pass\r\nOK_MUSL_SH scope=hardware expansion=pass\r\n"
    FAILING = (b"OK_MUSL_SH_CHECK a=pass\r\nOK_MUSL_SH_CHECK b=FAIL expected=[round] actual=[]\r\n"
               b"OK_MUSL_SH_FAIL checks= b\r\n")

    def test_clean_run_passes_and_unlisted_failure_fails(self):
        self.assertEqual(runner.judge_sh(self.PASSING, {})["status"], "pass")
        verdict = runner.judge_sh(self.FAILING, {})
        self.assertEqual((verdict["status"], verdict["unexpected_failures"]), ("fail", ["b"]))

    def test_reviewed_failure_passes_only_while_it_fails(self):
        verdict = runner.judge_sh(self.FAILING, {"b": "memory"})
        self.assertEqual((verdict["status"], verdict["reviewed_failures"]), ("pass", {"b": "memory"}))
        stale = runner.judge_sh(self.PASSING, {"b": "memory"})
        self.assertEqual((stale["status"], stale["expected_failures_now_passing"]), ("fail", ["b"]))
        absent = runner.judge_sh(self.FAILING, {"b": "memory", "c": "gone"})
        self.assertEqual((absent["status"], absent["expected_failures_not_reported"]), ("fail", ["c"]))

    def test_incomplete_run_fails(self):
        self.assertEqual(runner.judge_sh(b"OK_MUSL_SH_CHECK a=pass\r\n", {})["status"], "fail")
        truncated = b"OK_MUSL_SH_CHECK a=pass\r\nOK_MUSL_SH_CHECK b=FAIL expected=[x] actual=[]\r\n"
        self.assertEqual(runner.judge_sh(truncated, {"b": "memory"})["status"], "fail")
        with self.assertRaises(RuntimeError):
            runner.judge_sh(b"OK_MUSL_SH_CHECK a=pass\nOK_MUSL_SH_CHECK a=pass\n", {})

    def test_sh_plan_selects_the_profile(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "plan"
            path.write_text("applets echo\nsh-acceptance bzip2 x86_64,i386\tmemory\ncut-x\tpath\n")
            self.assertEqual(runner.sh_plan(path, "x86_64"), {"bzip2": "memory"})
            self.assertEqual(runner.sh_plan(path, "arm32"), {})
            self.assertEqual(runner.suite_plan(path), (["echo"], {"cut-x": "path"}))
            for bad in ("sh-acceptance bzip2 x86_64\n", "sh-acceptance bzip2\tmemory\n",
                        "sh-acceptance bzip2 x86_64,x86_64\tmemory\n",
                        "sh-acceptance bzip2 x86_64\ta\nsh-acceptance bzip2 x86_64\tb\n"):
                path.write_text(bad)
                with self.assertRaises(ValueError, msg=bad):
                    runner.sh_plan(path, "x86_64")


if __name__ == "__main__":
    unittest.main()
