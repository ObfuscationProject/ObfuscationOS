#!/usr/bin/env python3
"""Run the seat0 client (apps/seatprobe) in a QEMU guest through the OS display
and input driver modules, and check what the emulated devices show.

The guest boots the distro image with a virtio-gpu, the board's ramfb where it
has fw_cfg, and a dedicated Virtio keyboard for the seat (the kernel rescue
console keeps the board's first keyboard and mouse). On the serial shell the
harness runs `seatprobe --blocking-virtio-keyboard`. When the client reports
that it waits for input, the harness takes a QMP screendump of every display
the client presented on, compares the quadrant colours and types KEY_A on the seat
keyboard (bound to the GPU console; the client reads it with a blocking read)
and, on boards with an i8042, KEY_B and a relative motion with no console
(the PS/2 keyboard and mouse) through QMP, and requires the client to read
each from its device through poll. Finally it types the rescue chord
(Ctrl+Alt+Backspace) on the seat keyboard: the kernel must revoke the lease
(OK_SEAT_REVOKE, the 8042 returned), the client's blocked read must return
LEASE_REVOKED, and ramfb must show the kernel rescue console again.

With --smp N (N > 1) the guest has N CPUs: every CPU must come online, the
driver modules' code must reach all of them (OK_DRIVER_MODULE code_sync=pass
online_cpus=N), and the kernel's check report that seatprobe's exit prints
(OK_SMP_KERNEL_CHECKS, armed once secondary CPUs run) must read 0 in every
counter, bkl_asserts, lock_violations and poll_audit_ready included.

scope=hardware here means emulated QEMU devices driven by the guest; no
physical machine is involved.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import select
import shutil
import socket
import subprocess
import tempfile
import time

from qemu_distro import command_for, qemu_exit
from test_smp_stress import CHECK_NAMES, CHECKS, MAX_LOCK_DEPTH, kernel_checks

MMIO = {"aarch64", "arm32", "rv64", "rv32"}
# Boards whose firmware interface (fw_cfg) carries a ramfb.
RAMFB = {"i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64"}
# Boards with an i8042 keyboard controller (PC, Malta).
PS2 = {"i386", "x86_64", "mips", "mips64"}
# Profiles whose distribution drivers reach PCI, where a qemu-xhci with a USB
# keyboard and mouse is attached (the virt boards' drivers use virtio-mmio).
USB = {"i386", "x86_64", "loongarch64", "mips", "mips64", "ppc"}
# seatprobe's pattern (apps/seatprobe/main.c): quadrant colours as RGB.
QUADRANTS = {"top_left": (255, 0, 0), "top_right": (0, 255, 0), "bottom_left": (0, 0, 255),
             "bottom_right": (255, 255, 0)}


def seat_devices(arch: str, mode: tuple[int, int] = (640, 480)) -> list[str]:
    """`mode` is the host display's size: the virtio-gpu driver starts in its
    largest mode that fits, or 1024x768 for the initial 640x480."""
    bus = "device" if arch in MMIO else "pci"
    # The seat keyboard is bound to the GPU's console, so QMP events sent to
    # that display reach it and no other keyboard.
    devices = ["-device", f"virtio-gpu-{bus},id=gpu0,xres={mode[0]},yres={mode[1]}",
               "-device", f"virtio-keyboard-{bus},id=seatkbd,display=gpu0"]
    if arch in USB:
        # The USB keyboard is bound to a second, unused virtio-gpu console so
        # QMP can address it apart from the seat keyboard and the unbound PS/2
        # keyboard (the virtio-gpu module drives the first GPU only). usb-mouse
        # cannot be bound; the harness selects the active mouse instead.
        devices += ["-device", "virtio-gpu-pci,id=gpu1", "-device", "qemu-xhci,id=xhci",
                    "-device", "usb-kbd,bus=xhci.0,id=usbkbd,display=gpu1",
                    "-device", "usb-mouse,bus=xhci.0,id=usbmouse"]
    return devices


def guest_command(qemu: Path, arch: str, kernel: Path, disk: Path, qmp: Path, native_profile: bool,
                  cpus: int = 1) -> list[str]:
    command = command_for(qemu, arch, kernel, disk, "none", native_profile=native_profile, cpus=cpus)
    command = ["ramfb,id=ramfb0" if item == "ramfb" else item for item in command]
    extra = seat_devices(arch)
    # virtio-mmio: the first -device gets the highest transport address and the
    # kernel rescue console takes the lowest-addressed keyboard, so the seat
    # devices go first. PCI (LoongArch's rescue keyboard): the lowest slot is
    # the rescue keyboard, so they go last.
    command = [command[0], *extra, *command[1:]] if arch in MMIO else [*command, *extra]
    return [*command, "-qmp", f"unix:{qmp},server=on,wait=off"]


class QmpPipes:
    """A QMP channel for QEMU's pipe backend on hosts without local sockets."""

    def __init__(self, path: Path):
        self.path = path
        for suffix in (".in", ".out"):
            os.mkfifo(str(path) + suffix, 0o600)
        self.reader = os.open(str(path) + ".out", os.O_RDWR)
        self.writer = os.open(str(path) + ".in", os.O_RDWR)

    def close(self):
        os.close(self.reader)
        os.close(self.writer)

    def settimeout(self, seconds: float):
        self.timeout = seconds

    def recv(self, size: int) -> bytes:
        if not select.select([self.reader], [], [], self.timeout)[0]:
            raise TimeoutError
        return os.read(self.reader, size)

    def sendall(self, data: bytes):
        while data:
            if not select.select([], [self.writer], [], self.timeout)[1]:
                raise TimeoutError
            data = data[os.write(self.writer, data):]


class Qmp:
    REPLY_SECONDS = 120.0  # One answer, also of a QEMU that waits for its disk.
    GRACE_SECONDS = 5.0  # After the deadline, for a last question or `quit`.

    def __init__(self, path: Path | QmpPipes, deadline: float, process: subprocess.Popen | None = None):
        self.deadline = deadline
        self.socket = self.connect(path, deadline, process)
        self.buffer = b""
        self.answer_by = 0.0
        self.limit()
        self.receive()  # Greeting.
        self.command("qmp_capabilities")

    @staticmethod
    def connect(path, deadline, process):
        if isinstance(path, QmpPipes):
            return path
        while True:
            if process is not None and process.poll() is not None:
                output = (process.stdout.read() if process.stdout else b"").decode(errors="replace").strip()
                raise RuntimeError(f"{qemu_exit(process.returncode)}: {output[-500:]}")
            try:
                connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                connection.connect(str(path))
                return connection
            except OSError:
                connection.close()
                if time.monotonic() > deadline:
                    raise RuntimeError("QMP socket did not come up")
                time.sleep(0.1)

    def limit(self) -> None:
        now = time.monotonic()
        self.answer_by = max(min(self.deadline, now + self.REPLY_SECONDS), now + self.GRACE_SECONDS)

    def receive(self) -> dict:
        while b"\n" not in self.buffer:
            self.socket.settimeout(max(self.answer_by - time.monotonic(), 0.001))
            try:
                chunk = self.socket.recv(65536)
            except TimeoutError:
                raise RuntimeError("QEMU does not answer on QMP") from None
            if not chunk:
                raise RuntimeError("QMP connection closed")
            self.buffer += chunk
        line, self.buffer = self.buffer.split(b"\n", 1)
        return json.loads(line)

    def command(self, name: str, **arguments) -> dict:
        self.limit()
        self.socket.settimeout(self.answer_by - time.monotonic())
        self.socket.sendall(json.dumps({"execute": name, "arguments": arguments}).encode() + b"\n")
        while True:
            reply = self.receive()
            if "return" in reply:
                return reply["return"]
            if "error" in reply:
                raise RuntimeError(f"QMP {name}: {reply['error']}")


def read_ppm(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    fields = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    if not fields or fields.group(3) != b"255":
        raise ValueError(f"{path.name} is not an 8-bit PPM")
    width, height = int(fields.group(1)), int(fields.group(2))
    return width, height, data[fields.end():]


def quadrant_colours(path: Path) -> dict[str, tuple[int, int, int]]:
    width, height, pixels = read_ppm(path)
    points = {"top_left": (width // 4, height // 4), "top_right": (3 * width // 4, height // 4),
              "bottom_left": (width // 4, 3 * height // 4), "bottom_right": (3 * width // 4, 3 * height // 4)}
    result = {}
    for name, (x, y) in points.items():
        offset = (y * width + x) * 3
        result[name] = tuple(pixels[offset:offset + 3])
    return result


# One-shot kernel diagnostics (OK_NATIVE interrupt=/timer=) start a line of
# their own, so with several CPUs one can land inside a line the client is
# writing: "O\r\nOK_NATIVE ...\r\nK_INPUT_CLIENT ...". The client's line is
# rejoined when the text after the diagnostic does not start a line itself.
# With nothing after it the line was whole: a last line must not wait for more.
KERNEL_INTERJECTION = re.compile(rb"\r?\nOK_NATIVE scope=hardware (?:interrupt|timer)=[a-z_]+\r?\n")

# The console's login and shell prompts end without a newline, so a line another
# program writes next follows on the same row. It is still a line of its own.
REPORT_START = rb"(?:OK_|NATIVE_PID1 |netd: )"
PROMPT_BEFORE_REPORT = re.compile(rb"^((?:Login|(?:New a|A)ccount name|(?:New p|Repeat new p|P)assword):|oksh>) "
                                  rb"(?=" + REPORT_START + rb")", re.M)

# The console takes a long line in pieces of 256 bytes, and the kernel's periodic
# reports can come between two of them.
SPLIT_RECORD = re.compile(rb"^((?!OK_[A-Z0-9_]+ (?:version=\d+ )?scope=)OK_[^\r\n]{253}(?:[^\r\n]{256})*)"
                          rb"(\r?\n(?:\r?\n|OK_[A-Z0-9_]+ (?:version=\d+ )?scope=[^\n]*\n)+)"
                          rb"((?!OK_)[^\r\n]+)(?=\r?\n)", re.M)


# On another CPU the terminal can finish its write between the leading
# newline of a kernel report and OK_ENTRY_STACKS itself.
SPLIT_PTY = re.compile(rb"^(?=OK_TERM pty offset=\d+ hex=[0-9a-f]+\r?\n)"
                       rb"((?:[^\r\n]{256})+)(\r?\n)([0-9a-f]+)(?=\r?\nOK_ENTRY_STACKS version=1 scope=actual-user )",
                       re.M)


# The child wait diagnostic writes the whole line without a leading newline.
PTY_CHILD_WAIT = re.compile(rb"^(?=OK_TERM pty offset=\d+ hex=[0-9a-f]+OK_NATIVE_CHILD_WAIT )"
                            rb"((?:[^\r\n]{256})+)(OK_NATIVE_CHILD_WAIT pid=\d+ tid=\d+ [^\r\n]+\r?\n)"
                            rb"([0-9a-f]+)(\r?\n)", re.M)


def console_prompt(text: str) -> str:
    """Match the trailing space, including the separator inserted by client_view."""
    return re.escape(text) + r"(?: |\n(?=" + REPORT_START.decode() + r"))"


def client_view(data: bytes) -> bytes:
    def rejoin(match: re.Match) -> bytes:
        rest = data[match.end():match.end() + len(b"NATIVE_PID1 ")]
        return b"\n" if not rest or rest.startswith((b"OK_", b"oks", b"NATIVE_PID1 ", b"netd: ")) else b""
    # As long as before: callers keep offsets into the view.
    view = PROMPT_BEFORE_REPORT.sub(rb"\1\n", KERNEL_INTERJECTION.sub(rejoin, data))
    view = SPLIT_PTY.sub(rb"\1\3\2", view)
    view = PTY_CHILD_WAIT.sub(rb"\1\3\4\2", view)
    joined = 1
    while joined:
        view, joined = SPLIT_RECORD.subn(rb"\1\3\2", view)
    return view


def smp_checks(serial: bytes, cpus: int, start: int = 0) -> dict:
    """The SMP requirements of a passing --smp run; raises on the first problem."""
    sync = re.findall(rb"OK_DRIVER_MODULE code_sync=(\S+) online_cpus=(\d+)", serial)
    if not sync or sync[-1] != (b"pass", str(cpus).encode()):
        raise RuntimeError(f"driver module code did not reach {cpus} CPUs: {sync[-1:] if sync else 'no report'}")
    reports = list(CHECKS.finditer(serial, start))
    if not reports:
        raise RuntimeError("no OK_SMP_KERNEL_CHECKS report after seatprobe exited")
    checks = kernel_checks(reports[-1].group(0))
    nonzero = {name: value for name, value in checks.items() if name not in ("debug", "max_lock_depth") and value}
    if nonzero:
        raise RuntimeError(f"OK_SMP_KERNEL_CHECKS counters are not 0: {nonzero}")
    if checks["max_lock_depth"] > MAX_LOCK_DEPTH:
        raise RuntimeError(f"max_lock_depth={checks['max_lock_depth']} above {MAX_LOCK_DEPTH}")
    return {"cpus": cpus, "code_sync": "pass", "checks_line": reports[-1].group(0).decode().strip(),
            "checks": checks}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New directory for the log, screendumps and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=240)
    parser.add_argument("--smp", type=int, default=1, help="QEMU vCPUs; above 1 also checks the SMP reports")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    serial = bytearray()
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running"}
    with tempfile.TemporaryDirectory(prefix="ok-seat-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        qmp_path = Path(directory) / "qmp.sock"
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                                args.native_profile, args.smp)
        result["command"] = command
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        assert process.stdin is not None and process.stdout is not None
        deadline = time.monotonic() + args.timeout

        def receive_until(predicate, what: str):
            while not predicate():
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"timeout waiting for {what}")
                readable, _, _ = select.select([process.stdout], [], [], 0.1)
                if not readable:
                    continue
                chunk = os.read(process.stdout.fileno(), 4096)
                if not chunk:
                    raise RuntimeError(f"{qemu_exit(process.wait(timeout=5))} while waiting for {what}")
                serial.extend(chunk)
                for bad in (b"OK_TEST_FAIL ", b"OK_SEAT_CLIENT fail=", b"isolation=fail", b"state=failed"):
                    if bad in serial:
                        raise RuntimeError(f"guest failure marker {bad.decode().strip()}")

        try:
            qmp = Qmp(qmp_path, deadline)
            receive_until(lambda: b"OK_DISTRIBUTION boot=complete" in serial and b"oksh> " in serial, "the shell")
            start = len(serial)
            process.stdin.write(b"seatprobe --blocking-virtio-keyboard\n")
            process.stdin.flush()
            receive_until(lambda: re.search(rb"OK_INPUT_CLIENT ready devices=\d+\r?\n", client_view(serial[start:])) is not None,
                          "the client's input wait")
            transcript = client_view(serial[start:]).decode(errors="replace")
            displays = re.findall(r"OK_DISPLAY_CLIENT scope=hardware display=(\d+) device=(\S+) mode=(\d+)x(\d+) "
                                  r"present=pass vblank=pass event=pass blocking_read=pass poll=pass sequence=(\d+)", transcript)
            result["displays"] = [{"node": f"/dev/display{d[0]}", "device": d[1], "mode": f"{d[2]}x{d[3]}",
                                   "sequence": int(d[4])} for d in displays]
            devices = {d[1] for d in displays}
            expected = {"virtio-gpu0"} | ({"ramfb0"} if args.arch in RAMFB else set())
            if devices != expected:
                raise RuntimeError(f"client presented on {sorted(devices)}, expected {sorted(expected)}")
            started = [(d[2], d[3]) for d in displays if d[1] == "virtio-gpu0"]
            if started != [("1024", "768")]:
                raise RuntimeError(f"virtio-gpu0 started in {sorted(started)} for a host size of 640x480, expected 1024x768")
            # virtio-gpu offers several modes: the client switched to 800x600.
            mode_set = re.search(r"OK_DISPLAY_CLIENT scope=hardware display=\d+ device=virtio-gpu0 mode_set=pass "
                                 r"modes=(\d+) mode=(\d+)x(\d+)", transcript)
            if not mode_set or int(mode_set.group(1)) != 8 or (mode_set.group(2), mode_set.group(3)) != ("800", "600"):
                raise RuntimeError("the client did not switch virtio-gpu0 to its second mode")
            result["mode_set"] = {"modes": int(mode_set.group(1)), "mode": "800x600"}
            expected_size = {"virtio-gpu0": [800, 600], "ramfb0": [640, 480]}
            checks = {}
            for device, qom in (("virtio-gpu0", "gpu0"), ("ramfb0", "ramfb0")):
                if device not in devices:
                    continue
                dump = out / f"{device}.ppm"
                qmp.command("screendump", filename=str(dump), device=qom)
                colours = quadrant_colours(dump)
                checks[device] = {"colours": colours, "pattern": colours == QUADRANTS,
                                  "size": list(read_ppm(dump)[:2])}
                if colours != QUADRANTS:
                    raise RuntimeError(f"{device} screendump does not show the pattern: {colours}")
                if checks[device]["size"] != expected_size[device]:
                    raise RuntimeError(f"{device} screendump is {checks[device]['size']}, expected {expected_size[device]}")
            result["screendumps"] = checks
            if b"OK_SEAT_CLIENT isolation=pass lease_busy=pass present_refused=pass map_refused=pass poll_refused=pass" \
                    not in client_view(bytes(serial)):
                raise RuntimeError("isolation markers missing")
            inputs = set(re.findall(r"OK_INPUT_CLIENT device=(\S+) node=", transcript))
            expected_inputs = ({"virtio-input0"} | ({"ps2-keyboard0", "ps2-mouse0"} if args.arch in PS2 else set()) |
                               ({"usb-keyboard0", "usb-mouse0"} if args.arch in USB else set()))
            if inputs != expected_inputs:
                raise RuntimeError(f"client reads {sorted(inputs)}, expected {sorted(expected_inputs)}")
            # 'a' to the seat keyboard (bound to the GPU console), which the
            # client reads with a blocking read; with no console, 'b' reaches
            # the PS/2 keyboard and relative motion the PS/2 mouse.
            def key(qcode, down):
                return {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}
            for down in (True, False):
                qmp.command("input-send-event", device="gpu0", events=[key("a", down)])
            if "ps2-keyboard0" in inputs:
                for down in (True, False):
                    qmp.command("input-send-event", events=[key("b", down)])
            def motion(mouse_name, dx, dy):
                # Unbound relative events go to the active mouse: select it.
                mice = qmp.command("human-monitor-command", **{"command-line": "info mice"})
                index = re.search(r"Mouse #(\d+): " + re.escape(mouse_name), mice)
                if not index:
                    raise RuntimeError(f"QEMU lists no {mouse_name}: {mice!r}")
                qmp.command("human-monitor-command", **{"command-line": f"mouse_set {index.group(1)}"})
                qmp.command("input-send-event", events=[{"type": "rel", "data": {"axis": "x", "value": dx}},
                                                        {"type": "rel", "data": {"axis": "y", "value": dy}}])
            if "ps2-mouse0" in inputs:
                motion("QEMU PS/2 Mouse", 12, 7)
            if "usb-keyboard0" in inputs:
                for down in (True, False):
                    qmp.command("input-send-event", device="gpu1", events=[key("c", down)])
            if "usb-mouse0" in inputs:
                motion("QEMU HID Mouse", 9, 4)
            receive_until(lambda: b"OK_SEAT_CLIENT waiting_revoke\n" in client_view(serial[start:]).replace(b"\r", b""),
                          "the client's revocation wait")
            transcript = client_view(serial[start:]).decode(errors="replace")
            received = {name: (int(kind), int(code)) for name, kind, code in re.findall(
                r"OK_INPUT_CLIENT scope=hardware device=(\S+) type=(\d+) code=(\d+) value=-?\d+ input=pass", transcript)}
            wanted = {"virtio-input0": (1, 30)}
            if "ps2-keyboard0" in inputs:
                wanted["ps2-keyboard0"] = (1, 48)
            if "ps2-mouse0" in inputs:
                wanted["ps2-mouse0"] = (2, received.get("ps2-mouse0", (2, 0))[1])
            if "usb-keyboard0" in inputs:
                wanted["usb-keyboard0"] = (1, 46)
            if "usb-mouse0" in inputs:
                wanted["usb-mouse0"] = (2, received.get("usb-mouse0", (2, 0))[1])
            if received != wanted or "virtio-input0 type=1 code=30 value=1 input=pass blocking=1" not in transcript:
                raise RuntimeError(f"input read {received}, expected {wanted} (seat keyboard by blocking read)")
            result["input"] = {name: {"type": kind, "code": code} for name, (kind, code) in received.items()}
            # The rescue chord on the seat keyboard: the kernel revokes the lease.
            for qcode in ("ctrl", "alt", "backspace"):
                qmp.command("input-send-event", device="gpu0", events=[key(qcode, True)])
            for qcode in ("backspace", "alt", "ctrl"):
                qmp.command("input-send-event", device="gpu0", events=[key(qcode, False)])
            # Whole lines: the client's verdict and the kernel's report.
            receive_until(lambda: re.search(rb"OK_SEAT_CLIENT revoked=\S+ event=\S+ present_refused=\S+\r?\n",
                                            client_view(serial[start:])) is not None and
                          re.search(rb"OK_SEAT_REVOKE scope=hardware reason=rescue-chord pid=\d+ rescue_input=\S+\r?\n",
                                    client_view(serial[start:])) is not None, "the revocation")
            transcript = client_view(serial[start:]).decode(errors="replace")
            if "OK_SEAT_CLIENT revoked=pass event=lease_revoked present_refused=pass" not in transcript:
                raise RuntimeError("the client did not see its lease revoked")
            revoke = re.search(r"OK_SEAT_REVOKE scope=hardware reason=rescue-chord pid=\d+ rescue_input=(\S+)", transcript)
            if not revoke or revoke.group(1) != "returned":
                raise RuntimeError("the kernel kept the rescue keyboard lent after the revocation")
            result["revocation"] = {"rescue_input": revoke.group(1)}
            if "ramfb0" in devices:
                time.sleep(0.5)
                after = out / "ramfb0-after-release.ppm"
                qmp.command("screendump", filename=str(after), device="ramfb0")
                colours = quadrant_colours(after)
                result["rescue_reclaim"] = colours != QUADRANTS
                if colours == QUADRANTS:
                    raise RuntimeError("ramfb still shows the client's buffer after the lease was revoked")
            receive_until(lambda: re.search(console_prompt("oksh>").encode(),
                                            client_view(serial[start:])[transcript.find("revoked=pass"):]), "the prompt")
            if args.smp > 1:
                # The report seatprobe's exit printed precedes the prompt.
                result["smp"] = smp_checks(bytes(serial), args.smp, start)
            result["status"] = "passed"
            smp = f" smp={args.smp} checks=0" if args.smp > 1 else ""
            print(f"PASS scope=hardware arch={args.arch} displays={sorted(devices)} inputs={sorted(received)} "
                  f"rescue_reclaim={result.get('rescue_reclaim', 'n/a')}{smp}", flush=True)
            return 0
        except BaseException as error:
            result["status"] = "failed"
            result["error"] = repr(error)
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            # Keep whatever QEMU printed last (its own diagnostics included).
            end = time.monotonic() + 1.0
            while process.poll() is None and time.monotonic() < end:
                readable, _, _ = select.select([process.stdout], [], [], 0.1)
                if readable:
                    chunk = os.read(process.stdout.fileno(), 4096)
                    if not chunk:
                        break
                    serial.extend(chunk)
            if process.poll() is not None:
                serial.extend(process.stdout.read() or b"")
                result["qemu_exit"] = process.returncode
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            (out / "serial.log").write_bytes(serial)
            (out / "result.json").write_text(json.dumps(result, indent=2, default=list) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
