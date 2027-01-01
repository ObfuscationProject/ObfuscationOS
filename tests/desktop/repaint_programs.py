#!/usr/bin/env python3
"""Partial frames of the desktop programs against complete ones (scope=model).

  repaint_programs.py BUILD FONT_DIR NEW_DIR [--program NAME]... [--first N]
                      [--seeds N] [--steps N] [--trace]

BUILD is an output of `tools/build_desktop.py host`. Its repaint_* programs are
the shipped ones, from main() on. The Wayland build substitutes a test client.
The native build drives the real client through a model of /dev/windows.
Keys, clicks, drags, wheel turns, pastes and ticks arrive while the files,
processes, windows or accounts beside the program change too. After every frame the painted buffer and the screen must
equal a complete drawing. Every run has a directory of its own; the programs
can write nowhere else, start nothing and signal nothing.

The seeds are fixed: 1 to N (6). The host tests run them; after a change of
what a program damages, run some hundreds. A failure names the program, the
seed and the event; --program, --first, --seeds 1 and --trace show it alone.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[2]
APPLICATIONS = ("wldisks", "wlabout", "wlinstall", "wlshot", "wlcalc", "wlclock", "wlviewer", "wlmusic", "wlpkg",
                "wlterm", "wledit", "wlfiles", "wllogs", "wlsettings", "wltasks")
SHELL = ("wlgreeter", "wldesktop")
SEEDS, STEPS = 6, 800


def arguments(program: str, seed: int, work: Path) -> tuple[list[str], dict]:
    """The surroundings of one run: files in `work`, arguments and environment."""
    (work / "settings").write_text("locale=en\n")
    if program == "wlterm":
        return ["--", "/bin/sh"], {"REPAINT_WORLD": "shell"}
    if program == "wledit":
        (work / "note.txt").write_text("".join(f"line {n} of the document fj gQ\n" for n in range(60)))
        return ["note.txt"], {}
    if program == "wlfiles":
        for name in ("sub", "a directory with a long name"):
            (work / "files" / name).mkdir(parents=True)
        for name in (*(f"file{n}" for n in range(25)), "中文", "A\u030a\u0301\u0302"):
            (work / "files" / name).write_text(name)
        return ["--editor", "/bin/true", str(work / "files")], {}
    if program == "wlviewer":
        (work / "view.ppm").write_bytes((ROOT / "apps/gui/samples/ridge.ppm").read_bytes())
        return ["view.ppm"], {}
    if program == "wlmusic":
        (work / "songs").mkdir()
        for n in range(20):
            data = bytes(1600 * n)
            head = b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, 8000, 16000, 2, 16) + b"data"
            (work / "songs" / f"{n:02d} {'中文' * (n % 3)} song.wav").write_bytes(
                b"RIFF" + struct.pack("<I", len(data) + 36) + head + struct.pack("<I", len(data)) + data)
        return ["songs"], {}
    if program == "wllogs":
        (work / "log0").write_text("hello\n")
        (work / "log1").write_text("b\n")
        return ["--source", str(seed % 6), "log0", "log1", "log2"], {"REPAINT_WORLD": "logs"}
    if program == "wltasks":
        (work / "proc").mkdir()
        return ["--proc", "proc"], {"REPAINT_WORLD": "proc"}
    if program == "wlgreeter":
        return [], {"OK_GREETER_MODE": "lock", "OK_GREETER_USER": "ann", "OK_SESSION_ID": "1"} if seed % 3 == 0 else {}
    if program == "wldesktop":
        shutil.copytree(ROOT / "apps/gui/entries", work / "entries")
        return ["--entries", "entries", "--net-state", "net", "--input-method", "engine"], {"OK_SESSION_ID": "1"}
    return [], {}


def run_one(build: Path, fonts: Path, out: Path, program: str, seed: int, steps: int, trace: bool) -> str:
    work = out / f"{program}-{seed}"
    work.mkdir(parents=True)
    extra, env = arguments(program, seed, work)
    env = {"PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "HOME": str(work), "XDG_RUNTIME_DIR": ".",
           "OKGUI_SETTINGS": "settings", "OKGUI_NAMES": str(ROOT / "apps/gui/names/names.tsv"),
           "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "print_stacktrace=1",
           "REPAINT_SEED": str(seed), "REPAINT_STEPS": str(steps), "REPAINT_SHARE": str(fonts), **env}
    if (build / "stage/bin/native_tests").is_file():
        env["OK_DESKTOP"] = "7"
    if trace:
        env["REPAINT_TRACE"] = "1"
    log = work / "output.txt"
    with log.open("wb") as stream:
        done = subprocess.run([str(build / f"stage/bin/repaint_{program}"), "--font-dir", str(fonts), *extra], cwd=work,
                              env=env, stdin=subprocess.DEVNULL, stdout=stream, stderr=subprocess.STDOUT, timeout=600)
    text = log.read_text(errors="replace")
    summary = re.search(r"^repaint: (\d+) steps, (\d+) frames, 0 stale$", text, re.M)
    # A program may close itself early. The terminal does so only when the test has lost its shell.
    floor = steps // 20 if program == "wlterm" else 1
    if done.returncode or not summary or int(summary[1]) < floor or "runtime error" in text:
        raise AssertionError(f"{program}, seed {seed}, status {done.returncode}:\n{text[-3000:]}")
    if not trace:
        shutil.rmtree(work)
    return summary[2]


def compare(build: Path, fonts: Path, out: Path, programs: tuple[str, ...], seeds: int, first: int = 1,
            steps: int = STEPS, trace: bool = False) -> dict[str, int]:
    """Runs the seeds; the frames of each program. AssertionError names every failure."""
    frames, failures = dict.fromkeys(programs, 0), []
    jobs = 2 if (build / "stage/bin/native_tests").is_file() else 4
    with ThreadPoolExecutor(min(jobs, os.cpu_count() or 1)) as pool:
        jobs = [(program, pool.submit(run_one, build, fonts, out, program, seed, steps, trace))
                for program in programs for seed in range(first, first + seeds)]
        for program, job in jobs:
            try:
                frames[program] += int(job.result())
            except AssertionError as error:
                failures.append(str(error))
    if failures:
        raise AssertionError(f"{len(failures)} runs failed; the first ones:\n" + "\n".join(failures[:4]))
    return frames


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("build", type=Path)
    parser.add_argument("fonts", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--program", action="append", choices=APPLICATIONS + SHELL)
    parser.add_argument("--first", type=int, default=1)
    parser.add_argument("--seeds", type=int, default=SEEDS)
    parser.add_argument("--steps", type=int, default=STEPS)
    parser.add_argument("--trace", action="store_true")
    args = parser.parse_args()
    try:
        frames = compare(args.build.resolve(), args.fonts.resolve(), args.output.resolve(),
                         tuple(args.program or APPLICATIONS + SHELL), args.seeds, args.first, args.steps, args.trace)
    except AssertionError as error:
        print(f"FAIL {error}")
        return 1
    print(f"PASS scope=model partial frames equal complete ones: {frames}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
