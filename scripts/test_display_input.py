#!/usr/bin/env python3
"""Run the seat0 client (apps/seatprobe) in a QEMU guest through the OS display
and input driver modules, and check what the emulated devices show.

The guest boots the distro image with a virtio-gpu, the board's ramfb where it
has fw_cfg, and a dedicated Virtio keyboard for the seat (the kernel rescue
console keeps the board's first keyboard and mouse). On the serial shell the
harness runs `seatprobe`; when the client reports that it waits for input, the
harness takes a QMP screendump of every display the client presented on and
compares the pattern's quadrant colours, then types KEY_A on the seat
keyboard (bound to the GPU console) and, on boards with an i8042, KEY_B with
no console (the PS/2 keyboard) through QMP, and requires the client to read
each from its device. After the client released the lease, ramfb must show
the kernel rescue console again.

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

from qemu_distro import command_for

MMIO = {"aarch64", "arm32", "rv64", "rv32"}
# Boards whose firmware interface (fw_cfg) carries a ramfb.
RAMFB = {"i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64"}
# Boards with an i8042 keyboard controller (PC, Malta).
PS2 = {"i386", "x86_64", "mips", "mips64"}
# seatprobe's pattern (apps/seatprobe/main.c): quadrant colours as RGB.
QUADRANTS = {"top_left": (255, 0, 0), "top_right": (0, 255, 0), "bottom_left": (0, 0, 255),
             "bottom_right": (255, 255, 0)}


def seat_devices(arch: str) -> list[str]:
    bus = "device" if arch in MMIO else "pci"
    # The seat keyboard is bound to the GPU's console, so QMP events sent to
    # that display reach it and no other keyboard.
    return ["-device", f"virtio-gpu-{bus},id=gpu0", "-device", f"virtio-keyboard-{bus},id=seatkbd,display=gpu0"]


def guest_command(qemu: Path, arch: str, kernel: Path, disk: Path, qmp: Path, native_profile: bool) -> list[str]:
    command = command_for(qemu, arch, kernel, disk, "none", native_profile=native_profile)
    command = ["ramfb,id=ramfb0" if item == "ramfb" else item for item in command]
    extra = seat_devices(arch)
    # virtio-mmio: the first -device gets the highest transport address and the
    # kernel rescue console takes the lowest-addressed keyboard, so the seat
    # devices go first. PCI (LoongArch's rescue keyboard): the lowest slot is
    # the rescue keyboard, so they go last.
    command = [command[0], *extra, *command[1:]] if arch in MMIO else [*command, *extra]
    return [*command, "-qmp", f"unix:{qmp},server=on,wait=off"]


class Qmp:
    def __init__(self, path: Path, deadline: float):
        while True:
            try:
                self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.socket.connect(str(path))
                break
            except OSError:
                self.socket.close()
                if time.monotonic() > deadline:
                    raise RuntimeError("QMP socket did not come up")
                time.sleep(0.1)
        self.buffer = b""
        self.receive()  # Greeting.
        self.command("qmp_capabilities")

    def receive(self) -> dict:
        while b"\n" not in self.buffer:
            chunk = self.socket.recv(65536)
            if not chunk:
                raise RuntimeError("QMP connection closed")
            self.buffer += chunk
        line, self.buffer = self.buffer.split(b"\n", 1)
        return json.loads(line)

    def command(self, name: str, **arguments) -> dict:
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
                                args.native_profile)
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
                    raise RuntimeError(f"QEMU exited while waiting for {what}")
                serial.extend(chunk)
                for bad in (b"OK_TEST_FAIL ", b"OK_SEAT_CLIENT fail=", b"isolation=fail", b"state=failed"):
                    if bad in serial:
                        raise RuntimeError(f"guest failure marker {bad.decode().strip()}")

        try:
            qmp = Qmp(qmp_path, deadline)
            receive_until(lambda: b"OK_SYSTEM_GUI boot=complete" in serial and b"oksh> " in serial, "the shell")
            start = len(serial)
            process.stdin.write(b"seatprobe\n")
            process.stdin.flush()
            receive_until(lambda: b"OK_INPUT_CLIENT ready" in serial[start:], "the client's input wait")
            transcript = serial[start:].decode(errors="replace")
            displays = re.findall(r"OK_DISPLAY_CLIENT scope=hardware display=(\d+) device=(\S+) mode=(\d+)x(\d+) "
                                  r"present=pass vblank=pass event=pass sequence=(\d+)", transcript)
            result["displays"] = [{"node": f"/dev/display{d[0]}", "device": d[1], "mode": f"{d[2]}x{d[3]}",
                                   "sequence": int(d[4])} for d in displays]
            devices = {d[1] for d in displays}
            expected = {"virtio-gpu0"} | ({"ramfb0"} if args.arch in RAMFB else set())
            if devices != expected:
                raise RuntimeError(f"client presented on {sorted(devices)}, expected {sorted(expected)}")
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
            result["screendumps"] = checks
            if b"OK_SEAT_CLIENT isolation=pass lease_busy=pass present_refused=pass map_refused=pass" not in serial:
                raise RuntimeError("isolation markers missing")
            inputs = set(re.findall(r"OK_INPUT_CLIENT device=(\S+) node=", transcript))
            expected_inputs = {"virtio-input0"} | ({"ps2-keyboard0"} if args.arch in PS2 else set())
            if inputs != expected_inputs:
                raise RuntimeError(f"client reads {sorted(inputs)}, expected {sorted(expected_inputs)}")
            # 'a' to the seat keyboard (bound to the GPU console); 'b' with no
            # console reaches the unbound PS/2 keyboard.
            keys = [("gpu0", "a")] + ([(None, "b")] if "ps2-keyboard0" in inputs else [])
            for console, qcode in keys:
                for down in (True, False):
                    event = {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}
                    if console:
                        qmp.command("input-send-event", device=console, events=[event])
                    else:
                        qmp.command("input-send-event", events=[event])
            receive_until(lambda: b"OK_SEAT_CLIENT release=pass" in serial[start:], "the client's release")
            transcript = serial[start:].decode(errors="replace")
            received = dict(re.findall(r"OK_INPUT_CLIENT scope=hardware device=(\S+) type=1 code=(\d+) value=1 "
                                       r"input=pass", transcript))
            wanted = {"virtio-input0": "30"} | ({"ps2-keyboard0": "48"} if "ps2-keyboard0" in inputs else {})
            if received != wanted:
                raise RuntimeError(f"keys read {received}, expected {wanted}")
            result["input"] = received
            if "ramfb0" in devices:
                time.sleep(0.5)
                after = out / "ramfb0-after-release.ppm"
                qmp.command("screendump", filename=str(after), device="ramfb0")
                colours = quadrant_colours(after)
                result["rescue_reclaim"] = colours != QUADRANTS
                if colours == QUADRANTS:
                    raise RuntimeError("ramfb still shows the client's buffer after the lease ended")
            receive_until(lambda: b"oksh> " in serial[start + transcript.find("release=pass"):], "the prompt")
            result["status"] = "passed"
            print(f"PASS scope=hardware arch={args.arch} displays={sorted(devices)} inputs={sorted(received)} "
                  f"rescue_reclaim={result.get('rescue_reclaim', 'n/a')}", flush=True)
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
