#!/usr/bin/env python3
"""The compositor as the graphical session's display server in a QEMU guest
(scope=hardware: emulated devices driven by the guest).

  test_compositor_session.py --arch A --qemu QEMU --kernel kernel.bin
      --rootfs rootfs.ext4.img --package fixtures/compositor/package/root --out NEW_DIR

The journalled ext4 root gets, offline with debugfs, the staged programs and
keymap data of the compositor fixture package and an /etc/services.conf with
seatd, a service that creates /run/wayland (apps/wlshell without arguments)
and the compositor as user 71 (`display`) without arguments: PID1's notify
readiness, seatd and the unprivileged user are the real ones. sessiond's part
is played by `wlshell --driver` on the console, which starts clients as the
greeter (72) and as two users.

1. PID1 reports the compositor ready; the driver's OKCOMP1 brings up the
   greeter and a session, locks and unlocks it; `service-ctl restart` ends the
   compositor with status 0, the lease goes back and a new one without any
   session comes up. The program is then moved aside and wlshell takes its
   place in PID1's graph, so that the seat is free for the next one.
2. A traced compositor, started by the driver as user 71 the same way, runs
   the whole scenario of scripts/compositor_session.py, with real uids: peers
   of the wrong uid are refused on both sockets, root included. Colours are
   read from QMP screendumps, keys and the pointer are QMP input events.
3. The seat: `seatctl revoke` takes it and `seatctl switch` gives it back with
   the session still locked; Ctrl+Alt+Backspace takes the lease away in the
   kernel, the compositor stays, does not take it back by itself and gets it
   again from seatd; a restarted seatd is found again.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import desktop_session as ds
from compositor_session import LOCK, ONE, WALL, ALL_EDGES, Peer, layer, run_scenario, window
from test_compositor import guest_command
from test_display_input import Qmp, client_view, read_ppm

SERVICES = (b"OK_SERVICE_MANIFEST 2\n"
            b"service seatd notify /bin/seatd - 0 0\n"
            b"service rundir notify /bin/wlshell - 0 0\n"
            b"service compositor notify /bin/compositor seatd,rundir 71 71\n"
            b"service console simple /bin/oksh - 0 0\n")
ASIDE = "/bin/compositor-aside"
QCODES = {30: "a", 48: "b", 46: "c"}
FAILURES = (r"OK_TEST_FAIL [^\n]*", r"OK_COMPOSITOR fail=[^\n]*", r"OK_WLSHELL name=\S+ fail=[^\n]*",
            r"OK_DRIVER fail=[^\n]*", r"state=failed[^\n]*")


def install(disk: Path, package: Path, directory: Path) -> None:
    """The programs, the keymap data and services.conf, root-owned, into the image."""
    services = directory / "services.conf"
    services.write_bytes(SERVICES)
    commands = [f"rm /etc/services.conf"]
    files = [(services, "/etc/services.conf", 0o644)]
    for program in ("compositor", "wlshell"):
        files.append((package / "bin" / program, f"/bin/{program}", 0o755))
    xkb = package / "usr/share/X11/xkb"
    folders = {Path("/usr"), Path("/usr/share")}
    for path in sorted(xkb.rglob("*")):
        if path.is_file():
            target = Path("/usr/share/X11/xkb") / path.relative_to(xkb)
            files.append((path, str(target), 0o644))
            folders.update(parent for parent in target.parents if len(parent.parts) > 2)
    for folder in sorted(folders):
        commands.append(f"mkdir {folder}")
    for source, target, mode in files:
        commands += [f"write {source} {target}", f"sif {target} uid 0", f"sif {target} gid 0",
                     f"sif {target} mode 0100{mode:o}"]
    script = directory / "debugfs.cmd"
    script.write_text("\n".join(commands) + "\n")
    subprocess.run(["debugfs", "-w", "-f", str(script), str(disk)], check=True, capture_output=True)
    for source, target, _ in files:
        data = subprocess.run(["debugfs", "-R", f"cat {target}", str(disk)], check=True, capture_output=True).stdout
        if data != source.read_bytes():
            raise RuntimeError(f"debugfs did not install {target} (is the image full?)")
    fsck = subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True, text=True)
    if fsck.returncode:
        raise RuntimeError(f"the edited image is not clean:\n{fsck.stdout}")


class Guest(Peer):
    greeter_uid, user_uid, other_session_uid, other_uid = 72, 1000, 1001, 1002

    def __init__(self, command: list[str], qmp_path: Path, out: Path, timeout: float):
        super().__init__()
        self.serial = bytearray()
        self.log = (out / "serial.log").open("wb", buffering=0)
        self.out = out
        self.deadline = time.monotonic() + timeout
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT)
        self.qmp = Qmp(qmp_path, self.deadline)
        self.view, self.viewed = "", 0
        self.dump: tuple[float, int, int, bytes] | None = None

    def text(self) -> str:
        if self.viewed != len(self.serial):
            self.view = client_view(bytes(self.serial)).decode(errors="replace").replace("\r", "")
            self.viewed = len(self.serial)
        return self.view

    def pump(self) -> None:
        if time.monotonic() > self.deadline:
            raise AssertionError("the gate's time is over")
        wait, grown = 0.05, False
        while select.select([self.process.stdout], [], [], wait)[0]:
            chunk = os.read(self.process.stdout.fileno(), 65536)
            if not chunk:
                raise AssertionError("QEMU exited")
            self.serial.extend(chunk)
            self.log.write(chunk)
            wait, grown = 0, True
        if grown:
            for bad in FAILURES:
                match = re.search(bad, self.text())
                if match:
                    raise AssertionError(f"guest failure: {match.group(0)}")

    def line(self, text: str) -> None:
        self.process.stdin.write(text.encode() + b"\n")
        self.process.stdin.flush()

    def ctl_send(self, request: str) -> None: self.line(f"ctl {request}")
    def drop(self) -> None: self.line("drop")
    def start_client(self, name: str, uid: int, display: str) -> None: self.line(f"client {name} {uid} {display}")
    def to_client(self, name: str, line: str) -> None: self.line(f"to {name} {line}")

    def connect(self) -> None:
        self.line("connect")
        self.wait(r"OK_DRIVER connected\n", "the control connection")

    def events(self, *events: dict) -> None:
        self.qmp.command("input-send-event", device="gpu0", events=list(events))

    def key(self, code: int | str, down: bool) -> None:
        qcode = code if isinstance(code, str) else QCODES[code]
        self.events({"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}})

    def rel(self, dx: int, dy: int) -> None:
        self.events({"type": "rel", "data": {"axis": "x", "value": dx}},
                    {"type": "rel", "data": {"axis": "y", "value": dy}})

    def button(self, down: bool) -> None:
        self.events({"type": "btn", "data": {"down": down, "button": "left"}})

    def pixel(self, x: int, y: int) -> tuple[int, int, int]:
        # One dump serves the points of one look; the next look is a new one.
        if not self.dump or time.monotonic() - self.dump[0] > 0.1:
            path = self.out / "screen.ppm"
            self.qmp.command("screendump", filename=str(path), device="gpu0")
            width, height, pixels = read_ppm(path)
            if (width, height) != self.mode:
                raise AssertionError(f"gpu0 is {width}x{height}")
            self.dump = (time.monotonic(), width, height, pixels)
        offset = (y * self.dump[1] + x) * 3
        return tuple(self.dump[3][offset:offset + 3])

    def keep(self, name: str) -> None:
        self.qmp.command("screendump", filename=str(self.out / f"{name}.ppm"), device="gpu0")

    def run(self, command: str, pattern: str) -> re.Match:
        self.act()
        self.line(f"run {command}")
        return self.wait(pattern, command)

    def stop(self) -> None:
        self.process.terminate()
        try:
            self.process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        self.log.write(self.process.stdout.read() or b"")
        self.log.close()


def supervised(peer: Guest) -> dict:
    """The compositor PID1 started: no options, no trace, user 71."""
    ready = peer.wait(r"OK_COMPOSITOR ready control=/run/wayland/control output=(\S+) mode=(\d+)x(\d+) devices=(\d+)\n",
                      "the supervised compositor", 240)
    peer.mode = (int(ready.group(2)), int(ready.group(3)))
    peer.wait(r"NATIVE_PID1 [^\n]*event=notify-ready service=compositor", "PID1 seeing it ready", 60)
    peer.wait(r"OK_COMPOSITOR seat=enabled grant=\d+ generation=\d+\n", "seatd's grant", 60)
    peer.wait(r"oksh> ", "the console", 120)
    peer.act()
    peer.line("/bin/wlshell --driver")
    peer.wait(r"OK_DRIVER up\n", "the driver")
    peer.act()
    peer.connect()
    peer.ctl("STATUS", "OKCOMP1 STATUS active=0 locked=0 greeter=0 sessions=0 ready=0")
    greeter = peer.ctl(f"GREETER uid={peer.greeter_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
    peer.client("greeter", peer.greeter_uid, greeter)
    layer(peer, "greeter", "lock", "lock", ALL_EDGES, (0, 0), 0, 2, LOCK)
    point = (peer.mode[0] // 4, peer.mode[1] // 4)
    peer.pixels({point: LOCK}, "the greeter")
    display = peer.ctl(f"START id=5 uid={peer.user_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
    peer.client("desk", peer.user_uid, display)
    layer(peer, "desk", "wall", "background", ALL_EDGES, (0, 0), 0, 0, WALL)
    peer.pixels({point: WALL}, "the session")
    peer.ctl("LOCK id=5")
    peer.pixels({point: LOCK}, "locked", 2.0)
    peer.ctl("UNLOCK id=5")
    peer.pixels({point: WALL}, "unlocked")
    if re.search(r"OK_COMPOSITOR (?:input=key|content|frame=)", peer.text()):
        raise AssertionError("an untraced compositor wrote input or content records")
    ended(peer, "restart")
    for name in ("greeter", "desk"):
        peer.wait(rf"OK_DRIVER exited name={name} status=\d+\n", f"{name} without its compositor")
    peer.wait(r"NATIVE_PID1 [^\n]*event=notify-ready service=compositor", "the new compositor", 60)
    peer.wait(r"OK_COMPOSITOR seat=enabled grant=\d+ generation=\d+\n", "its seat", 60)
    peer.connect()
    peer.ctl("STATUS", "OKCOMP1 STATUS active=0 locked=0 greeter=0 sessions=0 ready=0")
    peer.run(f"/bin/mv /bin/compositor {ASIDE}", r"OK_DRIVER exited name=run status=0\n")
    peer.run("/bin/ln /bin/wlshell /bin/compositor", r"OK_DRIVER exited name=run status=0\n")
    ended(peer, "the last restart")
    peer.wait(r"NATIVE_PID1 [^\n]*event=notify-ready service=compositor", "the stand-in service", 60)
    return {"output": ready.group(1), "mode": list(peer.mode), "restarted": True}


def ended(peer: Guest, what: str) -> None:
    """PID1 restarts the compositor: an orderly end and the lease given back."""
    peer.run("/bin/service-ctl restart compositor", r"OK_COMPOSITOR stopping signal=15\n")
    peer.wait(r"OK_COMPOSITOR release=pass ", f"the lease given back at {what}")
    peer.wait(r"NATIVE_PID1 [^\n]*event=reap service=compositor [^\n]*status=0\n", f"exit status 0 at {what}")
    peer.wait(r"OK_DRIVER eof\n", f"the control connection's end at {what}")


def seat(peer: Guest, client: int) -> dict:
    """The lease going away and coming back under a locked session."""
    point = (peer.mode[0] // 4, peer.mode[1] // 4)
    display = peer.ctl(f"START id=9 uid={peer.user_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
    peer.client("last", peer.user_uid, display)
    window(peer, "last", "w", (400, 300), ONE)
    peer.ctl("LOCK id=9")
    # seatd may count a compositor that PID1 ended as forced: the kernel closes
    # the descriptors of an exiting process a moment before it is gone.
    asked = r"OKSEAT1 STATUS active=(\d+) [^\n]*forced=(\d+)"
    forced = peer.run("/bin/seatctl status", asked).group(2)
    peer.act()
    began = time.monotonic()
    peer.line("run /bin/seatctl revoke")
    peer.wait(r"OK_COMPOSITOR seat=released reason=disable\n", "the lease released for seatd")
    peer.wait(r"OKSEAT1 OK", "seatd's answer")
    released = time.monotonic() - began
    status = peer.run("/bin/seatctl status", asked)
    if status.groups() != ("0", forced):
        raise AssertionError(f"the seat after revoke: {status.group(0)}")
    peer.run(f"/bin/seatctl switch {client}", r"OK_COMPOSITOR seat=enabled grant=\d+ generation=\d+\n")
    peer.wait(r"shown=greeter id=0\n", "the greeter, not the session")
    peer.pixels({point: LOCK, (peer.mode[0] // 2 - 8, peer.mode[1] // 2 - 8): LOCK}, "locked with the seat back")
    peer.ctl("UNLOCK id=9")
    peer.pixels({(peer.mode[0] // 2 - 8, peer.mode[1] // 2 - 8): ONE}, "unlocked with the seat back")
    # The rescue chord.
    peer.act()
    for code, down in (("ctrl", True), ("alt", True), ("backspace", True), ("backspace", False), ("alt", False),
                       ("ctrl", False)):
        peer.key(code, down)
    peer.wait(r"OK_COMPOSITOR seat=released reason=rescue-chord\n", "the compositor seeing the chord")
    time.sleep(2)
    peer.absent(r"OK_COMPOSITOR seat lease=pass", "the lease taken back against the chord")
    peer.keep("rescue-console")
    peer.run("/bin/seatctl revoke", r"OKSEAT1 OK")
    peer.run(f"/bin/seatctl switch {client}", r"OK_COMPOSITOR seat=enabled grant=\d+ generation=\d+\n")
    peer.pixels({(peer.mode[0] // 2 - 8, peer.mode[1] // 2 - 8): ONE}, "the session after the chord")
    # A new seatd.
    peer.run("/bin/service-ctl restart seatd", r"OK_COMPOSITOR seat=released reason=eof\n")
    peer.wait(r"OK_COMPOSITOR seatd=opened id=\d+\n", "the new seatd", 60)
    peer.wait(r"OK_COMPOSITOR seat=enabled grant=\d+ generation=\d+\n", "the new seatd's grant")
    peer.pixels({(peer.mode[0] // 2 - 8, peer.mode[1] // 2 - 8): ONE}, "the session under the new seatd")
    return {"release_seconds": round(released, 2)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--package", required=True, type=Path, help="The compositor fixture package's root directory")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=900)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result: dict = {"arch": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "failed"}
    with tempfile.TemporaryDirectory(prefix="ok-compsess-") as name:
        directory = Path(name)
        disk, qmp_path = directory / "disk.img", directory / "qmp.sock"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        install(disk, args.package.resolve(), directory)
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                                args.arch == "ppc")
        result["command"] = command
        peer = Guest(command, qmp_path, out, args.timeout)
        try:
            result["supervised"] = supervised(peer)
            peer.act()
            peer.line(f"start {ASIDE} --trace --idle-period {peer.idle_period}")
            peer.wait(r"OK_DRIVER ready=1\n", "the traced compositor's readiness byte")
            client = int(peer.wait(r"OK_COMPOSITOR seatd=opened id=(\d+)\n", "its registration").group(1))
            peer.wait(r"OK_COMPOSITOR seat=enabled grant=\d+ generation=\d+\n", "its seat")
            peer.connect()
            result["scenario"] = run_scenario(peer)
            result["seat"] = seat(peer, client)
            peer.act()
            peer.line("signal 15")
            peer.wait(r"OK_COMPOSITOR release=pass ", "the lease given back")
            peer.wait(r"OK_DRIVER exited name=compositor status=0\n", "the compositor's exit status")
            peer.line("quit")
            peer.wait(r"OK_DRIVER down\n", "the driver's end")
            result["status"] = "passed"
            print(f"PASS scope=hardware arch={args.arch} compositor=session user=71 supervised=pid1 seat=seatd "
                  f"checks={','.join(result['scenario']['checks'])} lock_after={result['scenario']['lock']['after']} "
                  f"end_grace={result['scenario']['end_grace_seconds']} "
                  f"seat_release={result['seat']['release_seconds']} chord=pass seatd_restart=pass", flush=True)
            return 0
        except (AssertionError, RuntimeError, OSError) as error:
            result["error"] = str(error)
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            peer.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    sys.exit(main())
