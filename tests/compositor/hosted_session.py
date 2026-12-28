#!/usr/bin/env python3
"""The compositor's session mode on the host (scope=model; no guest, no kernel code).

As a module it gives tests/compositor/run_host_tests.py a fake sessiond, a
fake seatd and their scenarios. As a program it runs a greeter and a session
leader on the hosted compositor, for developing them without a guest:

  hosted_session.py --build DIR --output NEW_DIR [--mode WxH]
                    [--greeter "CMD ARGS"] [--leader "CMD ARGS"]

DIR is a `tools/build_compositor.py host` output (run_host_tests.py leaves one
in OUTPUT/build). It opens the greeter's socket and, with --leader, session 1,
starts the commands with WAYLAND_DISPLAY set (restarting neither), prints
everything they and the compositor write, and reads commands from stdin:

  ctl TEXT               OKCOMP1 TEXT, e.g. `ctl LOCK id=1`
  start | greeter        the leader (START id=1 first) or the greeter again
  key CODE [0|1]         an evdev key code: a press and release, or one of them
  rel DX DY | button [0|1] | wheel N
  shot PATH              the last presented frame as a PPM
  sleep SECONDS | quit

Input and frames go through tests/compositor/backend_fake.c.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import resource
import select
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from compositor_session import Peer, run_scenario, rgb  # noqa: E402,F401


class Hosted(Peer):
    """The compositor in its session mode with the in-memory seat; this
    object is sessiond and starts the clients, all as the invoking user."""

    def __init__(self, work: Path, bin_dir: Path, xkb_root: Path, options: list[str] | None = None,
                 mode: tuple[int, int] = (640, 480), env_extra: dict | None = None, defer_ready: bool = False):
        super().__init__()
        self.work, self.bin, self.mode = work, bin_dir, mode
        self.greeter_uid = self.user_uid = self.other_session_uid = os.getuid()
        self.other_uid = os.getuid() + 1
        self.idle_period = 1
        (work / "dump").mkdir(parents=True)
        self.dir = work / "run"
        fifo = work / "input"
        os.mkfifo(fifo)
        self.fifo = os.open(fifo, os.O_RDWR | os.O_NONBLOCK)
        self.output = ""
        self.streams: dict[int, object] = {}  # descriptor -> process or None (the control socket)
        self.control: socket.socket | None = None
        self.control_text = b""
        self.clients: dict[str, subprocess.Popen] = {}
        ready, ready_write = os.pipe()
        env = {"PATH": os.environ.get("PATH", ""), "COMPOSITOR_FAKE_INPUT": str(fifo),
               "COMPOSITOR_FAKE_DUMP": str(work / "dump"), "COMPOSITOR_FAKE_MODE": f"{mode[0]}x{mode[1]}",
               "OK_SERVICE_READY_FD": str(ready_write), **(env_extra or {})}
        for name in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
            if name in os.environ:
                env[name] = os.environ[name]
        if ready_write > 31:
            raise RuntimeError("no descriptor below 32 for the readiness pipe")
        self.process = subprocess.Popen(
            [str(bin_dir / "compositor"), "--session-dir", str(self.dir), "--control-uid", str(os.getuid()),
             "--idle-period", str(self.idle_period), "--xkb-root", str(xkb_root), "--trace",
             *(options if options is not None else ["--seatd", "none"])],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=work,
            pass_fds=[ready_write])
        os.close(ready_write)
        self.watch(self.process)
        self.ready = ready
        if not defer_ready:
            self.wait_ready()
        else:
            self.wait(r"seatd=unreachable path=\S+ errno=\d+\n")
        self.connect()

    def wait_ready(self) -> None:
        ready = self.ready
        readable, _, _ = select.select([ready], [], [], 30)
        byte = os.read(ready, 1) if readable else b""
        os.close(ready)
        self.ready = -1
        if byte != b"R":
            self.pump()
            self.kill()
            raise AssertionError(f"no readiness byte: {byte!r}\n{self.output}")

    def watch(self, process: subprocess.Popen) -> None:
        self.streams[process.stdout.fileno()] = process

    # Peer
    def text(self) -> str:
        return self.output

    def pump(self) -> None:
        wait = 0.02
        while True:
            files = list(self.streams) + ([self.control.fileno()] if self.control else [])
            readable, _, _ = select.select(files, [], [], wait)
            if not readable:
                return
            wait = 0
            for descriptor in readable:
                if self.control and descriptor == self.control.fileno():
                    data = self.control.recv(4096)
                    self.control_text += data
                    while b"\n" in self.control_text:
                        line, self.control_text = self.control_text.split(b"\n", 1)
                        self.output += f"OK_DRIVER reply={line.decode()}\n"
                    if not data:
                        self.output += "OK_DRIVER eof\n"
                        self.control.close()
                        self.control = None
                    continue
                data = os.read(descriptor, 65536)
                if data:
                    self.output += data.decode(errors="replace")
                else:
                    del self.streams[descriptor]

    def ctl_send(self, request: str) -> None:
        self.control.sendall(f"OKCOMP1 {request}\n".encode())

    def connect(self) -> None:
        self.control = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.control.connect(str(self.dir / "control"))
        self.control_text = b""

    def drop(self) -> None:
        self.control.close()
        self.control = None

    def spawn(self, name: str, command: list[str], display: str, env_extra: dict | None = None) -> None:
        env = dict(os.environ, WAYLAND_DISPLAY=display, XDG_RUNTIME_DIR=str(self.work), ASAN_OPTIONS="detect_leaks=0",
                   **(env_extra or {}))
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   env=env, cwd=self.work)
        self.clients[name] = process
        self.watch(process)

    def start_client(self, name: str, uid: int, display: str) -> None:
        self.spawn(name, [str(self.bin / "wlshell"), name], display)

    def to_client(self, name: str, line: str) -> None:
        self.clients[name].stdin.write(line.encode() + b"\n")
        self.clients[name].stdin.flush()

    def input(self, *lines: str) -> None:
        os.write(self.fifo, "".join(line + "\n" for line in lines).encode())

    def key(self, code: int, down: bool) -> None:
        self.input(f"key {code} {int(down)}")

    def rel(self, dx: int, dy: int) -> None:
        self.input(f"rel {dx} {dy}")

    def button(self, down: bool) -> None:
        self.input(f"button 272 {int(down)}")

    def frame(self) -> Path | None:
        found = max(((int(path.stem[6:]), path) for path in (self.work / "dump").glob("frame-*.ppm")), default=None)
        return found[1] if found else None

    def pixel(self, x: int, y: int) -> tuple[int, int, int]:
        path = self.frame()
        data = path.read_bytes() if path else b""
        header = len(f"P6\n{self.mode[0]} {self.mode[1]}\n255\n")
        offset = header + (y * self.mode[0] + x) * 3
        if len(data) != header + self.mode[0] * self.mode[1] * 3:
            return -1, -1, -1  # still being written
        return tuple(data[offset:offset + 3])

    # The end
    def kill(self) -> None:
        for process in [*self.clients.values(), self.process]:
            if process.poll() is None:
                process.kill()
            process.wait()

    def finish(self) -> int:
        """SIGTERM, as PID1 stops a service; the exit status."""
        try:
            self.process.send_signal(signal.SIGTERM)
            deadline = time.monotonic() + 20
            while self.process.poll() is None and time.monotonic() < deadline:
                self.pump()
            return self.process.wait(timeout=1)
        finally:
            self.close()

    def close(self) -> None:
        self.kill()
        self.pump()
        if self.control:
            self.control.close()
        for process in [*self.clients.values(), self.process]:
            process.stdout.close()
            if process.stdin:
                process.stdin.close()
        if self.ready >= 0:
            os.close(self.ready)
        os.close(self.fifo)
        (self.work / "output.txt").write_text(self.output)


class Seatd:
    """A scripted broker: the socket, one peer, lines in and out."""

    def __init__(self, path: Path, peer: Hosted):
        path.unlink(missing_ok=True)
        self.path, self.peer = path, peer
        self.listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.listener.bind(str(path))
        self.listener.listen(4)
        self.connection: socket.socket | None = None
        self.input = b""

    def accept(self) -> None:
        self.listener.settimeout(10)
        self.connection, _ = self.listener.accept()
        self.connection.settimeout(10)

    def line(self) -> str:
        while b"\n" not in self.input:
            data = self.connection.recv(256)
            if not data:
                return ""
            self.input += data
        line, self.input = self.input.split(b"\n", 1)
        return line.decode()

    def say(self, line: str) -> None:
        self.connection.sendall(line.encode() + b"\n")

    def stop(self) -> None:
        self.connection.close()
        self.listener.close()
        self.path.unlink(missing_ok=True)


def expect(got, wanted, what: str) -> None:
    if got != wanted:
        raise AssertionError(f"{what}: {got!r}, expected {wanted!r}")


def check_idle_timers(pid: int) -> None:
    # The initial vblank disarms the present watchdog.
    info = Path(f"/proc/{pid}/fdinfo")
    if not info.is_dir():
        return
    for _ in range(50):
        try:
            timers = [line for fd in info.iterdir() for line in fd.read_text().splitlines()
                      if line.startswith("it_value:")]
        except FileNotFoundError:  # a descriptor closed during the scan
            timers = []
        if timers and all(line.endswith("(0, 0)") for line in timers):
            return
        time.sleep(0.01)
    raise AssertionError(f"timer still armed without a user session: {timers}")


def scenario_sessions(work: Path, bin_dir: Path, xkb_root: Path) -> dict:
    peer = Hosted(work, bin_dir, xkb_root)
    try:
        peer.ctl("STATUS", "OKCOMP1 STATUS active=0 locked=0 greeter=0 sessions=0 ready=0")
        check_idle_timers(peer.process.pid)
        result = run_scenario(peer)
        result["late_vblank"] = lock_waits_for_the_vblank(peer)
        code = peer.finish()
        expect(code, 0, "exit after SIGTERM")
        expect(sorted(path.name for path in peer.dir.iterdir()), [], "sockets left behind")
        if "OK_COMPOSITOR release=pass" not in peer.output:
            raise AssertionError("the lease was not released")
        return result
    except BaseException:
        if peer.process.poll() is None:
            peer.close()
        raise


def out_of_descriptors(work: Path, bin_dir: Path, xkb_root: Path) -> int:
    """With no descriptor left a new client is refused, the others go on."""
    peer = Hosted(work, bin_dir, xkb_root)
    connections = []
    try:
        display = peer.ctl(f"START id=1 uid={peer.user_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
        peer.client("app", peer.user_uid, display)
        peer.tell("app", "window w 200 100 0x20a040")
        peer.wait(r"name=app presented key=w\n")
        resource.prlimit(peer.process.pid, resource.RLIMIT_NOFILE, (48, 48))
        peer.act()
        for _ in range(40):
            connections.append(socket.socket(socket.AF_UNIX, socket.SOCK_STREAM))
            connections[-1].connect(display)
        peer.wait(r"client=refused reason=descriptors errno=24\n")
        peer.act()
        peer.tap(30)
        peer.wait(r"name=app key key=w code=30 state=0\n", "a key with no descriptor left")
        for connection in connections:
            connection.close()
        time.sleep(0.3)
        peer.client("next", peer.user_uid, display)
        expect(peer.finish(), 0, "exit after SIGTERM")
        return len(re.findall(r"client=refused reason=descriptors", peer.output))
    except BaseException:
        if peer.process.poll() is None:
            peer.close()
        raise
    finally:
        for connection in connections:
            connection.close()


def lock_waits_for_the_vblank(peer: Hosted) -> str:
    """LOCK is not answered for a frame that was already on its way, nor
    before the frame without the session completed."""
    display = peer.ctl(f"START id=3 uid={peer.user_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
    peer.client("late", peer.user_uid, display)
    peer.tell("late", "window w 200 100 0x20a040")
    peer.wait(r"name=late presented key=w\n")
    peer.act()
    peer.input("vblank hold", "rel 1 1")  # a frame with the session in flight
    peer.wait(r"OK_FAKE held sequence=\d+\n", "a held frame")
    peer.act()
    peer.ctl_send("LOCK id=3")
    peer.wait(r"locked id=3\n")
    for held in ("the frame with the session", "the frame without it"):
        time.sleep(0.2)
        peer.absent(r"reply=OKCOMP1 OK", f"LOCK answered before {held} completed")
        peer.input("vblank go", "vblank hold") if held == "the frame with the session" else peer.input("vblank go")
        if held == "the frame with the session":
            peer.wait(r"OK_FAKE held sequence=\d+\n", "the next held frame")
    peer.wait(r"lock=answered id=3 after=frame", "the lock's record")
    peer.wait(r"reply=OKCOMP1 OK\n", "the lock's answer")
    peer.ctl("END id=3")
    return "pass"


def scenario_seatd(work: Path, bin_dir: Path, xkb_root: Path) -> dict:
    """OKSEAT1 against a scripted seatd."""
    work.mkdir(parents=True)
    # No surfaces or callbacks to drive another repaint after a lost vblank.
    path = work / "hold.sock"
    peer = Hosted(work / "held", bin_dir, xkb_root, ["--seatd", str(path)], defer_ready=True)
    try:
        seatd = Seatd(path, peer)
        seatd.accept()
        expect(seatd.line(), "OKSEAT1 OPEN", "the registration")
        seatd.say("OKSEAT1 OPENED id=1")
        peer.input("lose")
        expect(bool(select.select([peer.ready], [], [], 10)[0]), True, "waiting for SWITCH")
        expect(os.read(peer.ready, 1), b"W", "waiting without readiness")
        seatd.say("OKSEAT1 ENABLE grant=1")
        peer.wait_ready()
        peer.wait(r"present=watchdog", "lost background")
        expect(peer.frame().name, "frame-2.ppm", "replacement background")
        seatd.stop()
    finally:
        peer.close()
    path, busy = work / "seatd.sock", work / "busy"
    peer = Hosted(work / "c", bin_dir, xkb_root, ["--seatd", str(path)], env_extra={"COMPOSITOR_FAKE_BUSY": str(busy)}, defer_ready=True)
    try:
        peer.input("vblank hold")
        # The control socket accepts sessiond before service readiness.
        display = peer.ctl(f"GREETER uid={peer.greeter_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
        peer.client("greeter", peer.greeter_uid, display)
        peer.tell("greeter", "layer lock 3 15 0 0 0 2 0x102030")
        peer.wait(r"name=greeter mapped key=lock\n")
        time.sleep(0.3)
        expect(peer.frame(), None, "a frame without the lease")
        expect(select.select([peer.ready], [], [], 0)[0], [], "readiness before the lease")
        seatd = Seatd(path, peer)
        seatd.accept()
        expect(seatd.line(), "OKSEAT1 OPEN", "the registration")
        seatd.say("OKSEAT1 OPENED id=4")
        peer.act()
        seatd.say("OKSEAT1 ENABLE grant=11")
        peer.wait(r"OK_FAKE held sequence=1\n", "the first frame in flight")
        expect(select.select([peer.ready], [], [], 0)[0], [], "readiness before the first vblank")
        expect(select.select([seatd.connection], [], [], 0)[0], [], "confirmation before the first vblank")
        peer.input("vblank go")
        expect(seatd.line(), "OKSEAT1 ACQUIRED grant=11 generation=1", "the first picture")
        peer.wait_ready()
        peer.wait(r"shown=greeter id=0\n")
        peer.wait(r"name=greeter presented key=lock\n")
        peer.pixels({(9, 9): 0x102030}, "the greeter with the lease")
        # A session, and DISABLE while a key is held.
        display = peer.ctl(f"START id=1 uid={peer.user_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
        peer.client("app", peer.user_uid, display)
        peer.tell("app", "window w 200 100 0x20a040")
        peer.wait(r"name=app focus key=w\n")
        peer.wait(r"name=app presented key=w\n")  # keys go to what is on the screen
        peer.act()
        peer.key(30, True)
        peer.wait(r"name=app key key=w code=30 state=1\n")
        peer.act()
        began = time.monotonic()
        seatd.say("OKSEAT1 DISABLE grant=11")
        expect(seatd.line(), "OKSEAT1 DISABLED grant=11", "the release")
        released = time.monotonic() - began
        if released > 1:
            raise AssertionError(f"DISABLE took {released:.2f} s")
        peer.wait(r"release=pass presents=\d+\n")
        peer.wait(r"name=app unfocused key=w\n")
        frames = peer.frame()
        # Without the seat a lock is answered at once: the kernel blanked the screen.
        peer.ctl("LOCK id=1")
        peer.wait(r"locked id=1\n")
        # The holder before is not gone yet: refused, then taken.
        busy.touch()
        peer.act()
        seatd.say("OKSEAT1 ENABLE grant=12")
        expect(seatd.line(), "OKSEAT1 ACQUIRE-FAILED grant=12 errno=16", "a busy seat")
        expect(peer.frame(), frames, "a frame without the lease")
        seatd.say("OKSEAT1 DISABLE grant=12")
        expect(seatd.line(), "OKSEAT1 DISABLED grant=12", "retirement of the busy grant")
        busy.unlink()
        seatd.say("OKSEAT1 ENABLE grant=13")
        expect(seatd.line(), "OKSEAT1 ACQUIRED grant=13 generation=2", "the retried acquisition")
        peer.wait(r"shown=greeter id=0\n")
        peer.pixels({(9, 9): 0x102030, (300, 230): 0x102030}, "locked after the seat came back")
        # The key held at DISABLE does not appear pressed or stuck.
        peer.act()
        peer.tap(48)
        peer.wait(r"name=greeter key key=lock code=48 state=0\n")
        peer.absent(r"code=30", "the key held before the switch")
        peer.ctl("UNLOCK id=1")
        # The rescue chord: the kernel takes the lease; the compositor stays and reports it.
        peer.act()
        peer.input("revoke")
        expect(seatd.line(), "OKSEAT1 REVOKED grant=13", "the report of a revoked lease")
        peer.wait(r"seat=released reason=rescue-chord\n")
        time.sleep(1.2)
        peer.absent(r"seat lease=pass", "the lease taken back against the chord")
        seatd.say("OKSEAT1 DISABLE grant=13")
        expect(seatd.line(), "OKSEAT1 DISABLED grant=13", "the acknowledgement without a lease")
        peer.act()
        seatd.say("OKSEAT1 ENABLE grant=14")
        expect(seatd.line(), "OKSEAT1 ACQUIRED grant=14 generation=3", "the seat after the chord")
        peer.wait(r"shown=user id=1\n")
        peer.pixels({(300, 230): 0x20a040}, "the session after the chord")
        # A blank that failed: the kernel still shows the session, so LOCK waits.
        peer.act()
        peer.input("blank 0")
        seatd.say("OKSEAT1 DISABLE grant=14")
        expect(seatd.line(), "OKSEAT1 DISABLED grant=14", "the release without a blank")
        peer.act()
        peer.ctl_send("LOCK id=1")
        peer.wait(r"locked id=1\n")
        time.sleep(0.3)
        peer.absent(r"reply=OKCOMP1 OK", "LOCK answered with the session's picture on the screen")
        peer.input("blank 1")
        peer.wait(r"lock=answered id=1 after=suspend", "the lock's record")
        peer.wait(r"reply=OKCOMP1 OK\n", "the lock's answer")
        peer.ctl("UNLOCK id=1")
        seatd.say("OKSEAT1 ENABLE grant=15")
        expect(seatd.line(), "OKSEAT1 ACQUIRED grant=15 generation=4", "the seat after the failed blank")
        # A new seatd.
        peer.act()
        seatd.stop()
        peer.wait(r"release=pass presents=\d+\n", "the release when seatd goes away")
        peer.wait(r"seatd=disconnected reason=eof\n")
        seatd = Seatd(path, peer)
        seatd.accept()
        expect(seatd.line(), "OKSEAT1 OPEN", "the registration at the new seatd")
        seatd.say("OKSEAT1 OPENED id=1")
        seatd.say("OKSEAT1 ENABLE grant=1")
        expect(seatd.line(), "OKSEAT1 ACQUIRED grant=1 generation=5", "the new seatd's grant")
        # Refused input ends the connection and the lease with it.
        peer.act()
        seatd.say("OKSEAT1 ENABLE grant=01")
        peer.wait(r"seatd=disconnected reason=malformed\n")
        peer.wait(r"release=pass presents=\d+\n")
        seatd.accept()
        expect(peer.finish(), 0, "exit after SIGTERM")
        seatd.stop()
        return {"release_seconds": round(released, 3)}
    except BaseException:
        if peer.process.poll() is None:
            peer.close()
        raise


def interactive(args) -> int:
    width, height = (int(value) for value in args.mode.split("x"))
    stage = args.build.resolve() / "stage"
    peer = Hosted(args.output.resolve(), stage / "bin", stage / "share/X11/xkb", mode=(width, height))
    printed = 0

    def flush() -> None:
        nonlocal printed
        peer.pump()
        sys.stdout.write(peer.output[printed:])
        sys.stdout.flush()
        printed = len(peer.output)

    greeter = peer.ctl(f"GREETER uid={os.getuid()}", r"OKCOMP1 OK display=(\S+)").group(1)
    displays: dict[str, str] = {}

    def start_leader() -> None:
        displays["1"] = peer.ctl(f"START id=1 uid={os.getuid()}", r"OKCOMP1 OK display=(\S+)").group(1)
        peer.spawn("leader", shlex.split(args.leader), displays["1"], {"OK_SESSION_ID": "1"})

    def start_greeter() -> None:
        peer.spawn("greeter", shlex.split(args.greeter), greeter, {"OK_GREETER_MODE": "login"})

    if args.greeter:
        start_greeter()
    if args.leader:
        start_leader()
    pending = b""
    try:
        while peer.process.poll() is None:
            flush()
            readable, _, _ = select.select([0], [], [], 0.05)
            if not readable:
                continue
            data = os.read(0, 4096)
            pending += data
            while b"\n" in pending or (not data and pending):
                line, _, pending = pending.partition(b"\n")
                words = line.decode().split()
                if not words:
                    continue
                verb, rest = words[0], words[1:]
                if verb == "quit":
                    data = b""
                    pending = b""
                    break
                if verb == "ctl":
                    peer.ctl_send(" ".join(rest))
                elif verb == "start" and args.leader:
                    start_leader()
                elif verb == "greeter" and args.greeter:
                    start_greeter()
                elif verb in ("key", "button") and len(rest) >= (verb == "key"):
                    code = rest[0] if verb == "key" else "272"
                    states = rest[1:] if verb == "key" else rest
                    peer.input(*(f"{verb} {code} {state}" for state in (states or ["1", "0"])))
                elif verb in ("rel", "wheel"):
                    peer.input(" ".join(words))
                elif verb == "shot" and rest and peer.frame():
                    time.sleep(0.2)
                    shutil.copyfile(peer.frame(), rest[0])
                elif verb == "sleep" and rest:
                    until = time.monotonic() + float(rest[0])
                    while time.monotonic() < until:
                        flush()
                else:
                    print(f"unknown command: {line.decode()}", flush=True)
            if not data:
                break
        return peer.finish()
    finally:
        flush()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--mode", default="1280x800")
    parser.add_argument("--greeter")
    parser.add_argument("--leader")
    args = parser.parse_args()
    if args.output.exists():
        raise SystemExit(f"output exists: {args.output}")
    return interactive(args)


if __name__ == "__main__":
    raise SystemExit(main())
