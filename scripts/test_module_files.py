#!/usr/bin/env python3
"""The module files gate: real user processes in a booted guest use a native
module's character device end to end (GPU plan K2, ObfuscationKernel
docs/modules/module-files.md; docs/DRIVER_MODULES.md, "Module files gate").

The guest boots the module-files fixture image (`xmake module-files-fixture-image`:
the distribution image whose boot archive also carries the files-fixture test
module and the two probes, and whose boot glue alone loads that module, after
the driver modules: OK_DRIVER_MODULE name=files-fixture state=loaded). User
space cannot load it itself yet: kmodload's load_module system call is not
routed in the kernel's native personality (ENOSYS). The harness

1. requires the fixture module loaded at boot;
2. runs, on the serial shell, `module-files-native` (okcrt, the native personality) and
   `module-files-musl` (static musl, the Linux personality); each opens
   /dev/okfixture/files0, ioctls with real user copies and a bad pointer
   (EFAULT), reads non-blocking (EAGAIN) and blocking (woken by the module's
   work item), polls (and, musl, epolls) before and after the module fills
   the buffer, makes an anonymous file and passes it by SCM_RIGHTS to a
   forked child that checks it with fget, maps the buffer object when the
   kernel provides driver-backed mappings, and checks through the module's
   counters that every file was released exactly once; the musl probe also
   runs ioctl, poll and blocking reads from five sibling threads at once;
3. requires each probe's `OK_MODULE_FILES_GATE ... result=pass` line. mmap
   may read `absent` (the kernel refuses mmap of a module file with ENODEV,
   as before GPU plan row 15) unless --require-mmap is given;
4. signal_read and signal_wait (ObfuscationKernel module-files.md "Signals"):
   the musl probe's parked read and in-place completion wait interrupted by
   a caught signal with and without SA_RESTART, its interruptible mutex
   (EINTR), SIGTERM ending a child inside the wait; the native probe's
   SIGTERM ending children parked in a read and inside the wait, and an
   ignored signal that does not. An in-place wait holds its CPU, so its
   signal must come from another CPU: the probes run the wait checks only
   with --smp N > 1 (signal_wait=n/a with one CPU). They may read `absent` (a
   fixture built without OK_MODULE_FILE_SIGNALS) unless --require-signals is
   given, which also requires the debug kernel's `OK_MODULE_CALL_SIGNALS ...
   result=pass` (its runtime-start check of every profile's task platform).

5. windows (ObfuscationKernel docs/modules/window-service.md): on /dev/windows
   a root manager and a program with another uid make a desktop, a window and
   buffers, draw into them from two processes, present them, read their
   events, wake a blocked reader when the desktop ends, and leave without
   cleaning up, 70 times nine megabytes;
6. window_input: the harness presses keys on the seat's virtio keyboard when a
   probe asks (OK_MODULE_FILES_INPUT). As the holder of the seat's lease the
   probe is the compositor, and the keys reach the window with the focus and
   not /dev/input. It copies and pastes, locks the desktop, whose window then
   hears nothing while the login screen's gets the next key, and gives the
   seat back, which ends the compositor's connection.

With --smp N (N > 1; x86_64, aarch64 and rv64 start secondary CPUs) the guest
has N CPUs, the module code must reach all of them and every counter of the
kernel's OK_SMP_KERNEL_CHECKS report after the probes must read 0.

scope=hardware here means QEMU emulated hardware driven by the guest; no
physical machine is involved. The last output line is PASS or FAIL.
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

from test_display_input import Qmp, client_view, guest_command
from test_smp_stress import CHECK_NAMES, CHECKS, MAX_LOCK_DEPTH, kernel_checks

PROMPT = b"oksh> "
LOADED = b"OK_DRIVER_MODULE name=files-fixture state=loaded"
GATE = re.compile(rb"OK_MODULE_FILES_GATE probe=(native|musl)((?: [a-z_]+=[a-z/]+)+) result=(pass|fail)\r?\n")
DETAIL = re.compile(rb"OK_MODULE_FILES_DETAIL [^\r\n]*")
INPUT = re.compile(rb"OK_MODULE_FILES_INPUT probe=(native|musl) key=([ab])\r?\n")
COUNTS = re.compile(rb"OK_MODULE_FILES_COUNTS [^\r\n]*")
# Fields each probe must report as pass; the others may read n/a.
REQUIRED = {
    "native": ("open", "ioctl", "efault", "read_eagain", "read_wake", "poll", "anon", "scm_rights", "pio",
               "anon_stat", "windows", "window_input", "events", "close"),
    "musl": ("open", "ioctl", "efault", "read_eagain", "read_wake", "poll", "epoll", "anon", "scm_rights",
             "threads", "pio", "anon_stat", "windows", "window_input", "events", "close"),
}
NOT_APPLICABLE = {"native": {"epoll": "n/a", "threads": "n/a"}, "musl": {}}
SIGNAL_FIELDS = ("signal_read", "signal_wait")
CALL_SIGNALS = re.compile(rb"OK_MODULE_CALL_SIGNALS scope=hardware [^\r\n]* result=(pass|fail)")


def gate_fields(match: re.Match) -> dict[str, str]:
    return dict(item.split("=", 1) for item in match.group(2).decode().split())


def check_probe(probe: str, fields: dict[str, str], verdict: str, require_mmap: bool,
                require_signals: bool = False, smp: int = 1) -> None:
    """Raises on the first problem of one probe's gate line."""
    for name in REQUIRED[probe]:
        if fields.get(name) != "pass":
            raise RuntimeError(f"{probe} probe: {name}={fields.get(name)}")
    for name, value in NOT_APPLICABLE[probe].items():
        if fields.get(name) != value:
            raise RuntimeError(f"{probe} probe: {name}={fields.get(name)}, expected {value}")
    mmap = fields.get("mmap")
    if mmap not in ("pass", "absent"):
        raise RuntimeError(f"{probe} probe: mmap={mmap}")
    if mmap == "absent" and require_mmap:
        raise RuntimeError(f"{probe} probe: mmap=absent but --require-mmap was given")
    for name in SIGNAL_FIELDS:
        value = fields.get(name)
        # The in-place wait checks need a second CPU.
        allowed = ("pass", "absent") if name == "signal_read" or smp > 1 else ("n/a", "absent")
        if value not in allowed:
            raise RuntimeError(f"{probe} probe: {name}={value}, expected one of {allowed}")
        if value == "absent" and require_signals:
            raise RuntimeError(f"{probe} probe: {name}=absent but --require-signals was given")
    failed = sorted(name for name, value in fields.items() if value == "fail")
    if failed or verdict != "pass":
        raise RuntimeError(f"{probe} probe: result={verdict} failed={failed}")


def smp_checks(serial: bytes, start: int, cpus: int) -> dict:
    sync = re.findall(rb"OK_DRIVER_MODULE code_sync=(\S+) online_cpus=(\d+)", serial)
    if not sync or sync[-1] != (b"pass", str(cpus).encode()):
        raise RuntimeError(f"driver module code did not reach {cpus} CPUs: {sync[-1:] if sync else 'no report'}")
    reports = list(CHECKS.finditer(serial, start))
    if not reports:
        raise RuntimeError("no OK_SMP_KERNEL_CHECKS report after the probes")
    checks = kernel_checks(reports[-1].group(0))
    nonzero = {name: checks[name] for name in CHECK_NAMES if name != "max_lock_depth" and checks[name]}
    if nonzero:
        raise RuntimeError(f"OK_SMP_KERNEL_CHECKS counters are not 0: {nonzero}")
    if checks["max_lock_depth"] > MAX_LOCK_DEPTH:
        raise RuntimeError(f"max_lock_depth={checks['max_lock_depth']} above {MAX_LOCK_DEPTH}")
    return {"cpus": cpus, "code_sync": "pass", "checks_line": reports[-1].group(0).decode().strip()}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The module-files fixture image's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.simplefs.img of the same build")
    parser.add_argument("--out", required=True, type=Path, help="New directory for the log and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=300)
    parser.add_argument("--smp", type=int, default=1, help="QEMU vCPUs; above 1 also checks the SMP reports")
    parser.add_argument("--require-mmap", action="store_true",
                        help="Refuse mmap=absent (a kernel with driver-backed mappings, GPU plan row 15)")
    parser.add_argument("--require-signals", action="store_true",
                        help="Refuse signal_read/signal_wait=absent and require OK_MODULE_CALL_SIGNALS result=pass")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    serial = bytearray()
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running",
                    "smp": args.smp, "require_mmap": args.require_mmap, "require_signals": args.require_signals}
    with tempfile.TemporaryDirectory(prefix="ok-module-files-") as directory:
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
                    raise RuntimeError(f"QEMU exited while waiting for {what}")
                serial.extend(chunk)
                for bad in (b"OK_TEST_FAIL ", b"state=failed"):
                    if bad in serial:
                        raise RuntimeError(f"guest failure marker {bad.decode().strip()}")

        def run(line: bytes, done, what: str) -> bytes:
            """Types one shell command and waits for `done` and the next prompt."""
            start = len(serial)
            pressed = 0
            process.stdin.write(line + b"\n")
            process.stdin.flush()

            def finished() -> bool:
                nonlocal pressed
                text = client_view(bytes(serial[start:]))
                for wanted in INPUT.findall(text)[pressed:]:
                    pressed += 1
                    for down in (True, False):
                        qmp.command("input-send-event", device="gpu0", events=[
                            {"type": "key", "data": {"down": down, "key": {"type": "qcode",
                                                                            "data": wanted[1].decode()}}}])
                return done(text) and text.rstrip().endswith(PROMPT.rstrip())
            receive_until(finished, what)
            return client_view(bytes(serial[start:]))

        try:
            qmp = Qmp(qmp_path, deadline, process)
            receive_until(lambda: b"OK_DISTRIBUTION boot=complete" in serial and PROMPT in serial, "the shell")
            if LOADED not in serial:
                raise RuntimeError("the fixture image did not load the files-fixture module at boot")
            result["module"] = "loaded"
            if args.require_signals:
                marker = CALL_SIGNALS.search(serial)
                if not marker or marker.group(1) != b"pass":
                    raise RuntimeError("the debug kernel reported no OK_MODULE_CALL_SIGNALS result=pass")
                result["call_signals"] = marker.group(0).decode()
            probes_start = len(serial)
            probes = {}
            for probe in ("native", "musl"):
                transcript = run(f"module-files-{probe}{' --smp' if args.smp > 1 else ''}".encode(),
                                 lambda text, probe=probe: re.search(
                                     rb"OK_MODULE_FILES_GATE probe=" + probe.encode() + rb" [^\r\n]*\r?\n", text)
                                 is not None, f"the {probe} probe")
                match = GATE.search(transcript)
                if not match or match.group(1).decode() != probe:
                    line = re.search(rb"OK_MODULE_FILES_GATE [^\r\n]*", transcript)
                    raise RuntimeError(f"{probe} probe line is malformed: {line.group(0).decode() if line else '?'}")
                fields = gate_fields(match)
                detail = DETAIL.search(transcript)
                counts = COUNTS.search(transcript)
                probes[probe] = {"line": match.group(0).decode().strip(), "fields": fields,
                                 "verdict": match.group(3).decode(),
                                 "detail": detail.group(0).decode() if detail else None,
                                 "counts": counts.group(0).decode() if counts else None}
                result["probes"] = probes
                check_probe(probe, fields, match.group(3).decode(), args.require_mmap, args.require_signals,
                            args.smp)
            if args.smp > 1:
                result["smp_checks"] = smp_checks(bytes(serial), probes_start, args.smp)
            result["status"] = "passed"
            mmap = ",".join(f"{name}:{probes[name]['fields']['mmap']}" for name in probes)
            signals = ",".join(f"{name}:{probes[name]['fields'].get('signal_wait')}" for name in probes)
            smp = f" smp={args.smp} checks=0" if args.smp > 1 else ""
            for probe in probes.values():
                print(probe["line"], flush=True)
            print(f"PASS scope=hardware arch={args.arch} probes=native,musl mmap={mmap} signals={signals}{smp}",
                  flush=True)
            return 0
        except BaseException as error:
            result["status"] = "failed"
            result["error"] = repr(error)
            for probe in result.get("probes", {}).values():
                print(probe["line"], flush=True)
                if probe["detail"]:
                    print(probe["detail"], flush=True)
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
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
            (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
