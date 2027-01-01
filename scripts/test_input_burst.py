#!/usr/bin/env python3
"""A burst of key events through the seat keyboard reaches a busy seat0
client complete and in order (scope=hardware: QEMU emulated devices).

The guest boots the distribution image with the seat devices of
scripts/test_display_input.py. On the serial shell `seatprobe
--input-burst=N --input-busy-us=U --input-read-events=R` takes the seat0 lease
and reads key events from the keyboards, R records per read, spinning U
microseconds of CPU after each read, as a client busy rendering would. The
harness then sends N key events (presses and releases of letters, one QMP
input-send-event each, as fast as QMP takes them) to the seat keyboard. The
client must report all N in the order sent, and both reported drop counters of
the device must be 0. The client also reports the most records one read
returned (`max_read`); with a large R and a long spin the reads that drain a
burst return more records than the kernel copies out in one chunk (64), so
the kernel's multi-chunk read path is exercised.

The Virtio input driver holds one buffer per event; QEMU drops an event that
finds none. Before fix/virtio-input-queue the driver reposted buffers only
when seat0 was serviced, so such a burst lost events (docs/DRIVER_MODULES.md).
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
import tempfile
import time

from qemu_desktop import check_smp
from qemu_distro import qemu_exit
from test_display_input import Qmp, client_view, guest_command, smp_checks

LETTERS = "abcdefghijklmnopqrstuvwxyz"
EVDEV = {"a": 30, "b": 48, "c": 46, "d": 32, "e": 18, "f": 33, "g": 34, "h": 35, "i": 23, "j": 36, "k": 37,
         "l": 38, "m": 50, "n": 49, "o": 24, "p": 25, "q": 16, "r": 19, "s": 31, "t": 20, "u": 22, "v": 47,
         "w": 17, "x": 45, "y": 21, "z": 44}


def expected(count: int) -> list[tuple[int, int]]:
    """Event n presses (even n) or releases (odd n) letter n // 2."""
    return [(EVDEV[LETTERS[(n // 2) % 26]], 1 - n % 2) for n in range(count)]


def event_count(value: str) -> int:
    count = int(value)
    # Two-digit letter codes use five bytes each, including the separator.
    if not 1 <= count <= 8192 // 5:
        raise argparse.ArgumentTypeError("expected 1 to 1638 events for seatprobe's sequence buffer")
    return count


def sequence(keys: int, encoded: str) -> list[tuple[int, int]]:
    events = [] if encoded == "-" else [tuple(map(int, item.split(":"))) for item in encoded.split(",")]
    if len(events) != keys:
        raise RuntimeError(f"truncated seatprobe sequence: reported {keys} keys but encoded {len(events)}")
    return events


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--smp", type=int, default=1, help="Number of guest CPUs (default 1)")
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New directory for the log and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--trace-queue-full", action="store_true",
                        help="Trace QEMU virtio_input_queue_full in input.trace (requires QEMU log tracing)")
    parser.add_argument("--events", type=event_count, default=100, help="Key events (1-1638)")
    parser.add_argument("--busy-us", type=int, default=20000)
    parser.add_argument("--read-events", type=int, default=16, help="Records the client asks for per read (1-512)")
    parser.add_argument("--timeout", type=float, default=300)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    serial = bytearray()
    result: dict = {"architecture": args.arch, "cpus": args.smp, "scope": "hardware (QEMU emulated devices)", "status": "running",
                    "events": args.events, "busy_us": args.busy_us, "read_events": args.read_events}
    with tempfile.TemporaryDirectory(prefix="ok-burst-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        qmp_path = Path(directory) / "qmp.sock"
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                                args.native_profile, cpus=args.smp)
        if args.trace_queue_full:
            command.extend(["-trace", "enable=virtio_input_queue_full,file=" + str(out / "input.trace").replace(",", ",,")])
        result["command"] = command
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + args.timeout

        def pump(timeout: float) -> None:
            readable, _, _ = select.select([process.stdout], [], [], timeout)
            if readable:
                chunk = os.read(process.stdout.fileno(), 65536)
                if not chunk:
                    raise RuntimeError(qemu_exit(process.wait(timeout=5)))
                serial.extend(chunk)
                for bad in (b"OK_TEST_FAIL ", b"OK_SEAT_CLIENT fail="):
                    if bad in serial:
                        raise RuntimeError(f"guest failure marker {bad.decode().strip()}")

        def until(predicate, what: str) -> None:
            while not predicate():
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"timeout waiting for {what}")
                pump(0.1)

        try:
            qmp = Qmp(qmp_path, deadline, process)
            until(lambda: b"OK_DISTRIBUTION boot=complete" in serial and b"oksh> " in serial, "the shell")
            if args.smp > 1:
                result["smp"] = check_smp(serial, args.arch, args.smp)
            start = len(serial)
            process.stdin.write(f"seatprobe --input-burst={args.events} --input-busy-us={args.busy_us} "
                                f"--input-read-events={args.read_events} --input-wait-ms=60000 --no-revoke\n".encode())
            process.stdin.flush()
            until(lambda: b"OK_INPUT_BURST ready" in serial[start:], "the client's burst wait")
            want = expected(args.events)
            sent = time.monotonic()
            for n in range(args.events):
                letter = LETTERS[(n // 2) % 26]
                qmp.command("input-send-event", device="gpu0", events=[
                    {"type": "key", "data": {"down": n % 2 == 0, "key": {"type": "qcode", "data": letter}}}])
            result["send_seconds"] = round(time.monotonic() - sent, 3)
            until(lambda: re.search(rb"OK_INPUT_BURST keys=\d+ [^\n]*elapsed_ms=\d+ max_read=\d+ recovery=\d+\r?\n",
                                    client_view(bytes(serial[start:]))) is not None, "the burst report")
            text = client_view(bytes(serial[start:])).decode(errors="replace")
            report = re.search(r"OK_INPUT_BURST keys=(\d+) device=(\S+) sequence=(\S+) dropped=(\d+) driver_dropped=(\d+) queued=(\d+) "
                               r"elapsed_ms=(\d+) max_read=(\d+) recovery=(\d+)", text)
            if not report:
                raise RuntimeError("malformed seatprobe burst report")
            got = sequence(int(report.group(1)), report.group(3))
            result["report"] = {"keys": int(report.group(1)), "device": report.group(2), "dropped": int(report.group(4)),
                                "driver_dropped": int(report.group(5)), "queued": int(report.group(6)), "elapsed_ms": int(report.group(7)),
                                "max_read": int(report.group(8)), "recovery": int(report.group(9))}
            missing = len(want) - len(got)
            result["received"] = len(got)
            if got != want[:len(got)] or missing or int(report.group(4)) or int(report.group(5)) or int(report.group(9)):
                first = next((i for i, (a, b) in enumerate(zip(got, want)) if a != b), len(got))
                result["first_difference"] = first
                raise RuntimeError(f"{len(got)} of {len(want)} key events in order up to {first}, "
                                   f"kernel dropped {report.group(4)}, driver dropped {report.group(5)}, recovery {report.group(9)}")
            until(lambda: b"OK_SEAT_CLIENT release=pass" in serial[start:], "the lease release")
            if args.smp > 1:
                until(lambda: b"oksh> " in serial[start:], "the prompt after seatprobe")
                result["probe"] = smp_checks(bytes(serial), args.smp, start)
            result["status"] = "passed"
            print(f"PASS scope=hardware arch={args.arch} burst={args.events} received={len(got)} in_order=yes "
                  f"device={report.group(2)} dropped=0 driver_dropped=0 busy_us={args.busy_us} read_events={args.read_events} "
                  f"max_read={report.group(8)} send_s={result['send_seconds']}",
                  flush=True)
            return 0
        except BaseException as error:
            result["status"] = "failed"
            result["error"] = repr(error)
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            process.kill()
            process.wait()
            serial.extend(process.stdout.read() or b"")
            (out / "serial.log").write_bytes(serial)
            (out / "result.json").write_text(json.dumps(result, indent=2, default=list) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
