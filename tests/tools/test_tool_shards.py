"""Hosted controls for scheduling, completed runs and build handoffs."""
import copy
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests"))
import run_tool_tests as runner


class ToolShards(unittest.TestCase):
    def test_longest_first_and_unknown_module(self):
        times = dict(a=10, b=6, c=4)
        groups, loads = runner.schedule("dcba", times, 2)
        self.assertEqual(groups, [["a", "d"], ["b", "c"]])
        self.assertEqual(loads, [10.1, 10])
        self.assertEqual(runner.schedule("abcd", times, 2), (groups, loads))

    def test_real_matrix_covers_discovery(self):
        names = runner.modules()
        groups, loads = runner.schedule(names, json.loads(runner.TIMES.read_text()))
        self.assertCountEqual([name for group in groups for name in group], names)
        self.assertTrue(all(loads))
        workflow = (ROOT / ".github/workflows/ci.yml").read_text()
        jobs = workflow.split("\n  tool-tests:\n")[1].split("\n  distro:\n")[0]
        self.assertIn(f"shard: {list(range(runner.SHARDS))}", jobs)
        self.assertIn("arch: [x86_64, arm32, ppc]", jobs)
        self.assertIn("fail-fast: false", jobs)
        self.assertIn("if: always()", jobs.split("  tool-coverage:")[1])
        self.assertIn('verify "$RUNNER_TEMP/results" x86_64 arm32 ppc', jobs)
        self.assertNotIn(" -b artifact-test", workflow)
        self.assertIn("plan --owner test_release_notices.py", jobs)
        self.assertIn('export RELEASE_ARCHIVES="$HOME/desktop-archives"', jobs)
        self.assertNotIn("tests/tools/test_release_notices.py", workflow)
        owner = subprocess.check_output([sys.executable, "-B", runner.__file__, "plan", "--owner",
                                         "test_release_notices.py"])
        self.assertIn("test_release_notices.py", groups[int(owner)])

    def test_shared_builds_have_one_producer_and_pinned_consumers(self):
        workflow = (ROOT / ".github/workflows/ci.yml").read_text()
        # Store packages of the profiles without a ports bundle build their own musl.
        store = workflow.split("\n  store-packages:\n")[1].split("\n  musl-userland:\n")[0]
        cross, guests = store.split("\n  store-guests:\n")
        self.assertIn("needs: store-inputs", cross)
        self.assertIn("arch: [i386, aarch64, rv64, rv32, loongarch64, mips, mips64, ppc]", cross)
        self.assertIn("needs: [store-inputs, kernel-sdk, ports]", guests)
        self.assertIn("arch: [x86_64, arm32]", guests)
        self.assertIn("steps: &store-steps", cross)
        self.assertIn("steps: *store-steps", guests)
        self.assertIn("if [[ $GUEST != true ]]; then\n            xmake port-build --name=musl ", store)
        shared = workflow.replace(store, "")
        for build in ("port-build --name=musl ", "port-build --name=busybox ", "build_net_services.py ",
                      "build_compositor.py scanner ", "build_desktop.py fonts "):
            self.assertEqual(shared.count(build), 1, build)
        for job in ("desktop-native", "desktop-guest", "musl-userland"):
            steps = workflow.split(f"\n  {job}:\n")[1]
            pins = ["kernel-sdk.outputs[matrix.arch]", "ports.outputs[matrix.arch]"]
            if job.startswith("desktop"):
                pins += ["desktop-assets.outputs.sha256", "native-reference.outputs.native"
                         if job == "desktop-native" else "desktop-reference.outputs.wayland"]
            for pin in pins:
                self.assertIn("sha256: ${{ needs." + pin + " }}", steps.split("      - name: Upload")[0])

    def test_parallel_checks_keep_each_failure_and_run_once(self):
        with tempfile.TemporaryDirectory() as directory:
            summary = Path(directory) / "summary"
            env = dict(os.environ, GITHUB_STEP_SUMMARY=str(summary), RUNNER_TEMP=directory)
            for codes in ((7, 0, 0), (0, 9, 0), (0, 0, 0)):
                summary.write_text("")
                result = subprocess.run(["bash", "-euo", "pipefail", "-c", """
                    source .github/checks.sh
                    start_check first bash -c "echo one; exit $1"
                    start_check second bash -c "echo two; exit $2"
                    start_check third bash -c "echo three; exit $3"
                    finish_checks
                """, "checks", *map(str, codes)], cwd=ROOT, env=env, capture_output=True, text=True)
                self.assertEqual(bool(result.returncode), any(codes), result.stderr)
                for name, message, code in zip(("first", "second", "third"), ("one", "two", "three"), codes):
                    self.assertEqual(result.stdout.splitlines().count(message), 1)
                    status = f"failed (exit {code})" if code else "passed"
                    self.assertIn(f"**{name}** — {status}", summary.read_text())

    def test_coverage_is_per_profile_and_counts_actual_completions(self):
        arches = ["x86_64", "ppc"]
        names = [f"test_{i}.py" for i in range(runner.SHARDS)]
        good = [dict(arch=arch, mode="debug", shard=i, failed=[],
                     results=[dict(module=name, tests=1, skipped=0, seconds=1)])
                for arch in arches for i, name in enumerate(names)]
        with patch("sys.stdout", io.StringIO()):
            runner.verify(good, arches, names)
            for mutation in ("missing", "duplicate", "wrong", "failed", "empty", "profile", "mode",
                             "lost shard", "extra shard"):
                bad = copy.deepcopy(good)
                first = bad[0]["results"]
                if mutation == "missing":
                    first.clear()
                elif mutation == "duplicate":
                    bad[1]["results"].extend(first)
                elif mutation == "wrong":
                    first[0]["module"] = "test_stale.py"
                elif mutation == "failed":
                    bad[0]["failed"].append(names[0])
                elif mutation == "empty":
                    first[0]["tests"] = 0
                elif mutation == "profile":
                    bad[0]["arch"] = "ppc"
                elif mutation == "mode":
                    bad[0]["mode"] = "release"
                elif mutation == "lost shard":
                    bad.pop()
                else:
                    bad.append(good[0])
                with self.subTest(mutation=mutation), self.assertRaises(ValueError):
                    runner.verify(bad, arches, names)

    def test_failure_log_and_later_completion(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            (work / "manifest.json").write_text("{}")
            (work / "tools").mkdir()
            (work / "run.py").write_bytes(Path(runner.__file__).read_bytes())
            (work / "tool_times.json").write_text("{}")
            error = "raise subprocess.CalledProcessError(1, 'model', b'captured stdout', 'captured stderr')"
            for name, body in (("bad", "self.fail('visible sentinel')"), ("exit", "raise SystemExit(0)"),
                               ("command", error),
                               ("empty", ""), ("good", "pass")):
                code = "import subprocess, unittest\nclass Model(unittest.TestCase):\n    def test_case(self): " + body
                (work / f"tools/test_{name}.py").write_text(body if name in ("exit", "empty") else code)
            env = dict(os.environ, GITHUB_STEP_SUMMARY=str(work / "summary"),
                       OK_TEST_KERNEL_ARCH="ppc", OK_TEST_KERNEL_MODE="debug",
                       OK_TEST_KERNEL_SDK=str(work))
            command = "import run; run.run_shard(run.modules(), 0, run.Path('results'))"
            result = subprocess.run([sys.executable, "-B", "-c", command], env=env, cwd=work,
                                    capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("visible sentinel", result.stderr)
            self.assertIn("captured stdout\ncaptured stderr", result.stderr)
            report = json.loads((work / "results/ppc-debug-0.json").read_text())
            self.assertEqual(report["failed"], ["test_bad.py", "test_command.py", "test_empty.py", "test_exit.py"])
            self.assertEqual([row["module"] for row in report["results"]], ["test_good.py"])
            self.assertIn("`test_good.py` passed (1 run", (work / "summary").read_text())
            self.assertIn("`test_bad.py` **failed**", (work / "summary").read_text())

    def test_digest_precedes_extraction_and_modes_survive(self):
        restore = ROOT / ".github/actions/restore-build/restore.sh"
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            archive = work / "bundle.tar"
            with tarfile.open(archive, "w") as tar:
                entry = tarfile.TarInfo("stage/.config")
                entry.mode = 0o755
                entry.size = 2
                tar.addfile(entry, io.BytesIO(b"ok"))
            pin = hashlib.sha256(archive.read_bytes()).hexdigest()
            target = work / "stage/.config"
            for wrong in ("", "0" * 64, pin + "x"):
                result = subprocess.run(["bash", restore, archive, wrong], cwd=work, capture_output=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(target.exists())
            subprocess.run(["bash", restore, archive, pin], cwd=work, check=True)
            self.assertEqual(target.read_bytes(), b"ok")
            self.assertTrue(os.access(target, os.X_OK))


class HostedWork(unittest.TestCase):
    def test_session_models_compile_shared_sources_once(self):
        import test_sessiond as session
        import test_sessiond_loop as loop
        with patch.object(session, "SDK", "sdk"), patch.dict(os.environ, OK_TEST_KERNEL_SDK="sdk"), \
                patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 0, stdout=b"")) as run:
            models = session.SessiondTests
            self.addCleanup(models.tearDownClass)
            models.setUpClass()
            for source in session.SOURCES:
                self.assertEqual(sum(str(ROOT / source) in map(str, call.args[0])
                                     for call in run.call_args_list), 1, source)
            case = loop.SessionLoopTests
            self.addCleanup(case.doClassCleanups)
            case.setUpClass()
            case("test_loop").test_loop()
            case("test_model").test_model()
            self.assertEqual(sum("tests/sessiond_loop_tests.c" in call.args[0] for call in run.call_args_list), 1)

    def test_ext4_fixture_batches_all_owner_changes(self):
        import test_console_logging_disk as logging
        with tempfile.TemporaryDirectory() as directory, patch.object(subprocess, "run") as run:
            run.return_value.stderr = "debugfs version\n"
            model = logging.ConsoleLoggingDiskTests()
            model.image(Path(directory), None, {"files": ["/bin/test"]})
            self.assertEqual(run.call_count, 2)
            commands = run.call_args.kwargs["input"].splitlines()
            self.assertEqual(len(commands), 20)
            for field in ("uid", "gid"):
                self.assertIn(f"set_inode_field /bin/test {field} 0", commands)

    def test_sdk_parser_reuses_text_but_not_rewritten_headers(self):
        import test_kernel_sdk as fixture
        import kernel_sdk as sdk
        with tempfile.TemporaryDirectory() as directory:
            header = Path(directory) / "syscall.h"
            header.write_text(fixture.UAPI_HEADER + "\n/* repeated parse */\n")
            with patch.object(sdk, "require_uapi_defines", wraps=sdk.require_uapi_defines) as checks:
                sdk.validate_uapi_version(header)
                calls = checks.call_count
                sdk.validate_uapi_version(header)
                self.assertEqual(checks.call_count, calls)
                header.write_text(header.read_text().replace("OK_UAPI_VERSION_MINOR", "MISSING_MINOR"))
                with self.assertRaises(ValueError):
                    sdk.validate_uapi_version(header)
        pattern = r"^int sample = (\d+);$"
        with patch.object(sdk.re, "finditer", wraps=sdk.re.finditer) as scans:
            def values(value):
                return sdk.contract_declaration_values(f"int sample = {value};", "sample", pattern)
            values(17).clear()
            scans.reset_mock()
            self.assertEqual(values(17), ["17"])
            scans.assert_not_called()
            self.assertEqual(values(18), ["18"])

    def test_command_membership_does_not_rescan_extras(self):
        import test_native_signal_delivery_x86_64 as signal

        class Lines(tuple):
            def __contains__(self, value):
                raise AssertionError("linear lookup per line")

        span = b"cmd\none\ntwo\ndone\noksh> "
        extra = Lines([b"one", b"two"])
        signal.evidence.validate_command(span, b"cmd", b"done", extra)
        with self.assertRaises(ValueError):
            signal.evidence.validate_command(span.replace(b"two", b"two!"), b"cmd", b"done", extra)

    def test_vector_records_are_indexed_once_across_cases(self):
        import test_native_pipe_vector as vector

        class Rows(list):
            scans = 0

            def __iter__(self):
                self.scans += 1
                return super().__iter__()

        span = vector.events("x86_64")
        rows = Rows(vector.e.pipe_events(span, "x86_64", allow_signal=True))
        self.assertEqual(vector.e.guest_cases(span, "x86_64", native=rows)["cases"], 288)
        self.assertLessEqual(rows.scans, 3)
        rows.append({"position": -1, "vector": True})
        with self.assertRaisesRegex(ValueError, "escaped"):
            vector.e.guest_cases(span, "x86_64", native=rows)

    def test_signal_cases_use_local_rows_with_interleaved_diagnostics(self):
        import test_signal_wait_guest_protocol as signal
        protocol = signal.evidence
        data = signal.events("x86_64").replace(b"\n", b"\nother diagnostic\n")
        original = protocol._case

        def bounded(rows, begin, parent, *args):
            self.assertIs(rows[0], begin)
            self.assertIs(rows[-1], parent)
            return original(rows, begin, parent, *args)

        with patch.object(protocol, "_case", bounded):
            self.assertEqual(protocol.validate_cases(data, "x86_64")["cases"], 184)

    def test_record_index_preserves_order_duplicates_and_bounds(self):
        import test_native_signal_delivery_x86_64 as signal
        for positions in ([1, 4, 4, 6, 8], [6, 1, 8, 4, 4], []):
            rows = [dict(position=value, ordinal=i) for i, value in enumerate(positions)]
            select = signal.evidence.index_records(rows)
            for low, high in ((4, 6), (4, 4), (2, 3), (0, 8), (8, 1)):
                self.assertEqual(select(low, high), [row for row in rows if low <= row["position"] <= high])

    def test_descriptor_mutations_share_only_immutable_parts(self):
        import test_native_pipe_inherited_bounds as bounds
        with patch.object(bounds.vector, "transcript", return_value=[b"first", b"second"]) as build:
            first = list(bounds.template("vector", "model"))
            first[0] = b"mutated"
            self.assertEqual(list(bounds.template("vector", "model")), [b"first", b"second"])
            build.assert_called_once_with("model")
        bounds.template.cache_clear()

    def test_vector_wrapper_checks_each_command_ledger_once(self):
        import test_native_pipe_vector as vector
        parts = vector.transcript("x86_64")
        with patch.object(vector.e, "pipe_events", wraps=vector.e.pipe_events) as checks:
            self.assertEqual(vector.validate(parts, "x86_64")["runs"], 2)
            self.assertEqual(sum(call.kwargs["allow_signal"] for call in checks.call_args_list), 2)
