#!/usr/bin/env python3
"""Hosted model test of the WT3.2 Wayland stack (scope=model).

  run_host_tests.py --archives DIR --output NEW_DIR [--cc CC] [--sanitize]
                    [--musl-x86_64 BUILD_DIR]

Builds wayland-scanner, libwayland, pixman, the compositor (linked with the
in-memory seat backend, tests/compositor/backend_fake.c), wlprobe and wlgrow
with the host C compiler, from the pinned archives, then runs:

  session     compositor -> wlprobe with scripted input (KEY_A, motion,
              BTN_LEFT, wheel, KEY_ESC): the digest chain and the dumped
              frames for patterns A, B and C, the input markers and clean
              exits, as scripts/test_compositor.py checks in a guest;
  grow        compositor -> wlgrow: an unsealed pool grown twice (the third
              size no multiple of the page) with wl_shm_pool.resize, which
              libwayland's server follows with mremap; patterns D, E and F;
  revocation  a revoked lease: the compositor stops with status 3 and
              reports release=revoked;
  musl        (with --musl-x86_64) the session and grow scenarios again with
              the cross-built static musl x86_64 wlprobe and wlgrow from
              tools/build_compositor.py, which the host kernel can execute
              (the musl compositor needs seat0 and runs only in a guest).

This runs no guest and no kernel code; QEMU evidence is the guest gate's.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "tools"))
from test_compositor import frame_checks, pattern_pixel  # noqa: E402

MODE = (640, 480)
BACKGROUND = (0x20, 0x30, 0x40)


def run(command: list[str], log: Path, **kwargs) -> None:
    with log.open("a") as stream:
        stream.write("$ " + " ".join(map(str, command)) + "\n")
        stream.flush()
        subprocess.run(command, check=True, stdout=stream, stderr=subprocess.STDOUT, **kwargs)


def read_ppm(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    fields = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
    if not fields:
        raise ValueError(f"{path} is not an 8-bit PPM")
    return int(fields.group(1)), int(fields.group(2)), data[fields.end():]


def check_dump(path: Path, pattern: str, window: dict) -> None:
    width, height, pixels = read_ppm(path)
    if (width, height) != MODE:
        raise AssertionError(f"{path.name} is {width}x{height}")
    for y in range(window["y"], window["y"] + window["height"], 7):
        for x in range(window["x"], window["x"] + window["width"], 7):
            offset = (y * width + x) * 3
            want = pattern_pixel(pattern, x - window["x"], y - window["y"], window["width"], window["height"])
            if tuple(pixels[offset:offset + 3]) != ((want >> 16) & 255, (want >> 8) & 255, want & 255):
                raise AssertionError(f"{path.name}: pixel {x},{y} is not pattern {pattern}")
    if tuple(pixels[0:3]) != BACKGROUND:
        raise AssertionError(f"{path.name}: background {tuple(pixels[0:3])}")


class Session:
    """The compositor with the fake seat, a FIFO for input and a dump directory."""

    def __init__(self, work: Path, compositor: Path, client: Path, env_extra: dict | None = None):
        self.work = work
        work.mkdir(parents=True)
        (work / "dump").mkdir()
        self.fifo = work / "input"
        os.mkfifo(self.fifo)
        self.keep = os.open(self.fifo, os.O_RDWR | os.O_NONBLOCK)  # the FIFO never reports EOF
        env = dict(os.environ, COMPOSITOR_FAKE_INPUT=str(self.fifo), COMPOSITOR_FAKE_DUMP=str(work / "dump"),
                   COMPOSITOR_FAKE_MODE=f"{MODE[0]}x{MODE[1]}", **(env_extra or {}))
        env.pop("WAYLAND_DISPLAY", None)
        self.process = subprocess.Popen(
            [str(compositor), "--runtime-dir", str(work / "xdg"), "--exit-with-client", "--", str(client)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=work)
        self.output = bytearray()

    def text(self) -> str:
        return self.output.decode(errors="replace")

    def until(self, pattern: str, timeout: float = 20) -> re.Match:
        deadline = time.monotonic() + timeout
        while True:
            match = re.search(pattern, self.text())
            if match:
                return match
            if time.monotonic() > deadline:
                raise AssertionError(f"timeout waiting for {pattern!r}")
            readable, _, _ = select.select([self.process.stdout], [], [], 0.1)
            if readable:
                chunk = os.read(self.process.stdout.fileno(), 65536)
                if not chunk and self.process.poll() is not None:
                    raise AssertionError(f"session ended while waiting for {pattern!r}")
                self.output.extend(chunk)

    def send(self, *lines: str) -> None:
        os.write(self.keep, "".join(line + "\n" for line in lines).encode())

    def finish(self, timeout: float = 20) -> int:
        try:
            code = self.process.wait(timeout=timeout)
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait()
            self.output.extend(self.process.stdout.read() or b"")
            os.close(self.keep)
            (self.work / "output.txt").write_bytes(self.output)
        return code


def scenario_session(work: Path, compositor: Path, client: Path) -> dict:
    session = Session(work, compositor, client)
    try:
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=A size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        mapped = session.until(r"OK_COMPOSITOR toplevel=mapped surface=\d+ title=wlprobe app_id=\S+ x=(\d+) y=(\d+) "
                               r"width=(\d+) height=(\d+)\n")
        window = dict(zip(("x", "y", "width", "height"), map(int, mapped.groups())))
        frames = {"A": frame_checks(session.text(), "A", window)}
        session.send("key 30 1", "key 30 0")
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=B size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        frames["B"] = frame_checks(session.text(), "B", window)
        session.send("rel 6 4")
        session.until(r"OK_WL_CLIENT pointer=motion x=166 y=124")
        session.send("button 272 1", "button 272 0")
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=C size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        frames["C"] = frame_checks(session.text(), "C", window)
        session.send("wheel 1")
        session.until(r"OK_WL_CLIENT axis=0 value=-10")
        session.send("key 1 1", "key 1 0")
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        code = session.finish()
    text = session.text()
    for required in ("OK_WL_CLIENT key=30 state=1", "OK_COMPOSITOR input=key code=30 state=1 focus=1",
                     "OK_WL_CLIENT button=272 state=1 x=166 y=124", "OK_WL_CLIENT keyboard=enter",
                     "OK_WL_CLIENT pointer=enter x=160 y=120", "OK_WL_CLIENT exit=0",
                     "OK_COMPOSITOR exit=0 client_exit=0", "OK_COMPOSITOR release=pass"):
        if required not in text:
            raise AssertionError(f"missing marker: {required}")
    if code != 0:
        raise AssertionError(f"the compositor exited {code}")
    for pattern, record in frames.items():
        check_dump(work / "dump" / f"frame-{record['vblank_sequence']}.ppm", pattern, window)
    return {"window": window, "frames": frames}


def scenario_grow(work: Path, compositor: Path, client: Path) -> dict:
    session = Session(work, compositor, client)
    frames = {}
    try:
        line = r"OK_WL_GROW frame=\d+ pattern={} size=\d+x\d+ offset=\d+ digest=0x[0-9a-f]{{8}}\n"
        session.until(line.format("D"))
        mapped = session.until(r"OK_COMPOSITOR toplevel=mapped surface=\d+ title=wlgrow app_id=\S+ x=(\d+) y=(\d+) "
                               r"width=(\d+) height=(\d+)\n")
        window = dict(zip(("x", "y", "width", "height"), map(int, mapped.groups())))
        frames["D"] = frame_checks(session.text(), "D", window)
        for pattern in ("E", "F"):
            session.send("key 57 1", "key 57 0")
            session.until(line.format(pattern))
            frames[pattern] = frame_checks(session.text(), pattern, window)
        session.send("key 1 1", "key 1 0")
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        code = session.finish()
    text = session.text()
    sizes = [int(size) for size in re.findall(r"OK_WL_GROW pool=(?:created|grown) size=(\d+)", text)]
    if "sealed=no" not in text or len(sizes) != 3 or sizes[2] % 4096 == 0:
        raise AssertionError(f"pool did not grow unsealed in three steps: {sizes}")
    if "OK_WL_GROW exit=0" not in text or "OK_COMPOSITOR exit=0 client_exit=0" not in text or code != 0:
        raise AssertionError(f"unclean wlgrow session (exit {code})")
    for pattern, record in frames.items():
        check_dump(work / "dump" / f"frame-{record['vblank_sequence']}.ppm", pattern, window)
    return {"window": window, "frames": frames, "pool_sizes": sizes}


def scenario_revocation(work: Path, compositor: Path, client: Path) -> dict:
    session = Session(work, compositor, client)
    try:
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=A size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        session.send("revoke")
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        code = session.finish()
    text = session.text()
    for required in ("OK_COMPOSITOR revoked=pass", "OK_COMPOSITOR release=revoked", "OK_COMPOSITOR exit=3"):
        if required not in text:
            raise AssertionError(f"missing marker: {required}")
    if code != 3:
        raise AssertionError(f"the compositor exited {code}, expected 3")
    return {"exit": code}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--archives", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--musl-x86_64", type=Path, help="tools/build_compositor.py build output for x86_64 (its clients)")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.exists():
        raise SystemExit(f"output exists: {out}")
    out.mkdir(parents=True)
    log = out / "commands.log"
    result: dict = {"scope": "model (hosted; no guest)", "results": {}}
    status = 0
    try:
        tool = [sys.executable, "-B", str(ROOT / "tools/build_compositor.py")]
        run([*tool, "scanner", "--archives", str(args.archives), "--cc", args.cc, "--out", str(out / "scanner")], log)
        run([*tool, "host", "--scanner", str(out / "scanner"), "--archives", str(args.archives), "--cc", args.cc,
             "--out", str(out / "build"), *(["--sanitize"] if args.sanitize else [])], log)
        bin_dir = out / "build/stage/bin"
        compositor = bin_dir / "compositor"
        result["results"]["session"] = scenario_session(out / "session", compositor, bin_dir / "wlprobe")
        result["results"]["grow"] = scenario_grow(out / "grow", compositor, bin_dir / "wlgrow")
        result["results"]["revocation"] = scenario_revocation(out / "revocation", compositor, bin_dir / "wlprobe")
        if args.musl_x86_64:
            from build_compositor import admit
            admit(args.musl_x86_64, None, "x86_64")
            musl_bin = args.musl_x86_64.resolve() / "stage/bin"
            result["results"]["musl"] = scenario_session(out / "musl", compositor, musl_bin / "wlprobe")
            result["results"]["musl-grow"] = scenario_grow(out / "musl-grow", compositor, musl_bin / "wlgrow")
        result["status"] = "passed"
        print(f"PASS scope=model compositor host tests: {', '.join(result['results'])}")
    except (AssertionError, subprocess.CalledProcessError, ValueError, OSError) as error:
        result["status"] = "failed"
        result["error"] = repr(error)
        print(f"FAIL scope=model compositor host tests: {error}")
        status = 1
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    return status


if __name__ == "__main__":
    raise SystemExit(main())
