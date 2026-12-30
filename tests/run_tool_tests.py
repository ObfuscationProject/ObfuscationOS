#!/usr/bin/env python3
"""Schedule hosted tool modules by wall time and verify the completed runs."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

TOOLS = Path(__file__).resolve().parent / "tools"
TIMES = TOOLS.parent / "tool_times.json"
SHARDS = 4


def modules():
    names = sorted(str(p.relative_to(TOOLS)) for p in TOOLS.rglob("test_*.py"))
    if not names or any(not name.removesuffix(".py").isidentifier() for name in names):
        raise ValueError("expected importable test_*.py modules")
    return names


def schedule(names, times, count=SHARDS):
    # Longest first. New modules join discovery even before the next measurement.
    groups = [[] for _ in range(count)]
    loads = [0.0] * count
    for name in sorted(names, key=lambda name: (-times.get(name, 0.1), name)):
        index = min(range(count), key=loads.__getitem__)
        groups[index].append(name)
        loads[index] += times.get(name, 0.1)
    return groups, loads


class ToolResult(unittest.TextTestResult):
    def addError(self, test, err):
        # CalledProcessError's traceback omits output captured by the model.
        error = err[1]
        if isinstance(error, subprocess.CalledProcessError):
            for data in (error.stdout, error.stderr):
                if data:
                    self.stream.writeln(data.decode(errors="replace") if isinstance(data, bytes) else data)
        super().addError(test, err)


def run_module(name, output):
    suite = unittest.TestLoader().discover(str(TOOLS), pattern=name)
    expected = suite.countTestCases()
    result = unittest.TextTestRunner(verbosity=2, resultclass=ToolResult).run(suite)
    if not result.wasSuccessful() or not expected or result.testsRun != expected:
        raise SystemExit(f"{name}: ran {result.testsRun}/{expected} cases")
    output.write_text(json.dumps({"tests": result.testsRun, "skipped": len(result.skipped)}))


def run_shard(names, index, output):
    arch = os.environ["OK_TEST_KERNEL_ARCH"]
    mode = os.environ["OK_TEST_KERNEL_MODE"]
    if not (Path(os.environ["OK_TEST_KERNEL_SDK"]) / "manifest.json").is_file():
        raise ValueError("missing test SDK")
    output.mkdir(parents=True, exist_ok=True)
    results = []
    failed = []
    with tempfile.TemporaryDirectory() as work:
        for name in names:
            # A crash or sys.exit(0) must not count as a completed module.
            result = Path(work) / name
            print(f"--- {arch}/{mode} {name}", flush=True)
            start = time.monotonic()
            status = subprocess.run([sys.executable, "-B", __file__, "module", name, result])
            seconds = round(time.monotonic() - start, 3)
            if status.returncode or not result.is_file():
                print(f"FAILED {name} (exit {status.returncode})", flush=True)
                failed.append(name)
                continue
            results.append(dict(json.loads(result.read_text()), module=name, seconds=seconds))
            print(f"{name} {seconds}s", flush=True)
    report = dict(arch=arch, mode=mode, shard=index, results=results, failed=failed)
    (output / f"{arch}-{mode}-{index}.json").write_text(json.dumps(report, indent=2) + "\n")
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as summary:
            print(f"### {arch}/{mode} · shard {index}\n", file=summary)
            for name in failed:
                print(f"- `{name}` **failed**", file=summary)
            for row in results:
                print(f"- `{row['module']}` passed ({row['tests']} run, {row['skipped']} skipped, {row['seconds']}s)",
                      file=summary)
    if failed:
        raise SystemExit("Failed modules: " + ", ".join(failed))


def verify(reports, arches, names):
    # Audit actual completions independently of the timing table and scheduler.
    pending = {(arch, index) for arch in arches for index in range(SHARDS)}
    completed = {arch: Counter() for arch in arches}
    for report in reports:
        key = report["arch"], report["shard"]
        if type(report["shard"]) is not int or key not in pending or report["mode"] != "debug" or report["failed"]:
            raise ValueError(f"unexpected, duplicate or failed shard {key}")
        results = report["results"]
        pending.remove(key)
        completed[report["arch"]].update(row["module"] for row in results)
        if any(type(row["tests"]) is not int or row["tests"] <= 0 for row in results):
            raise ValueError(f"{key}: empty module")
        print(f"{key}: {len(results)} modules, {sum(r['tests'] for r in results)} cases, "
              f"{sum(r['skipped'] for r in results)} skipped, {sum(r['seconds'] for r in results):.1f}s")
    if pending:
        raise ValueError(f"missing shards: {sorted(pending)}")
    expected = Counter(names)
    for arch, actual in completed.items():
        if actual != expected:
            raise ValueError(f"{arch}: missing {expected - actual}, duplicate or unexpected {actual - expected}")
        print(f"{arch}: all {len(names)} modules completed exactly once")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    plan = commands.add_parser("plan")
    plan.add_argument("--owner", help="print the shard that needs this module's inputs")
    module = commands.add_parser("module")
    module.add_argument("name")
    module.add_argument("output", type=Path)
    run = commands.add_parser("run")
    run.add_argument("shard", type=int, choices=range(SHARDS))
    run.add_argument("output", type=Path)
    check = commands.add_parser("verify")
    check.add_argument("directory", type=Path)
    check.add_argument("arches", nargs="+")
    args = parser.parse_args()
    if args.action == "module":
        run_module(args.name, args.output)
        return
    if args.action == "verify":
        reports = (json.loads(path.read_text()) for path in sorted(args.directory.rglob("*.json")))
        verify(reports, args.arches, modules())
        return
    groups, loads = schedule(modules(), json.loads(TIMES.read_text()))
    if args.action == "plan":
        if args.owner:
            print(next(index for index, group in enumerate(groups) if args.owner in group))
            return
        for index, group in enumerate(groups):
            print(f"{index}: {loads[index]:.1f}s, {len(group)} modules", *group)
    else:
        run_shard(groups[args.shard], args.shard, args.output)


if __name__ == "__main__":
    main()
