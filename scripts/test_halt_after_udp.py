#!/usr/bin/env python3
"""Halt after a UDP socket (scope=hardware, QEMU).

  test_halt_after_udp.py --arch A --qemu QEMU --kernel distro/kernel.bin --rootfs rootfs.ext4.img
                         --nic default|virtio|stalled|none [--workload open-close|send-close|none]
                         [--expect clean|refused|drain-timeout] [--settle S]
                         --out DIR [--timeout T]

The journalled `rootfs-ext4` root boots to the serial shell. Workload
`open-close` runs `udp-probe open-close` (a native UDP socket, closed again:
what libuuid's MAC lookup does); `send-close` also sends one datagram to the
static peer. With a NIC the distribution drives, the socket starts the link
and leaves it configured; without one the socket is refused. Then
`service-ctl halt`:
- clean: it must seal the durable root (OK_STORAGE_SHUTDOWN ... clean_sealed)
  and end with OK_SHUTDOWN clean=1 action=halt; the volume must need no
  recovery and pass `e2fsck -fn`.
- refused: PREPARE is refused with EOPNOTSUPP (OK_INIT_CONTROL 1 ERROR
  code=unsupported) and nothing is sealed.
- drain-timeout: the device keeps its TX descriptors through the bounded
  drain. The kernel reports abandoned frames and stages, then dispatches
  the halt with clean=0. No storage seal may appear.
Explicit virtio and stalled workloads must open and close the socket and
report the requested send length.
--settle waits that many seconds between the workload and the halt.

--nic default keeps the QEMU command of scripts/qemu_distro.command_for (the
board's default NIC: virtio-net-pci on loongarch64 virt and ppce500, which the
distribution binds; e1000, pcnet, a PCI NIC on the virtio-mmio Arm boards or
none elsewhere; the SysToolchain QEMU has no user networking, so a default NIC
has no backend that takes frames). virtio adds a modern virtio-net
(virtio-net-device on the virtio-mmio boards, virtio-net-pci,disable-legacy=on
elsewhere) on a socket netdev whose host end this script drains, so the
device completes every transmit. stalled puts the same device on a QEMU hub
without a peer: QEMU then holds a transmitted frame and its descriptor stays
in flight. A default NIC without a backend behaves the same once the kernel
configures the link (its neighbour and router solicitations), so it can also time out.
none is `-nic none`.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import select
import shutil
import signal
import subprocess
import sys
import socket
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qemu_distro import command_for  # noqa: E402

PROMPT = b"oksh> "
MMIO = {"aarch64", "arm32", "rv64", "rv32"}
STORAGE = re.compile(rb"OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered writer=durable")
SEAL = b"OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable"
CLEAN = b"OK_SHUTDOWN clean=1 action=halt"
FAILURE = re.compile(rb"OK_SHUTDOWN clean=0 failed=([^\r\n]*)\r?\n")
REFUSAL = re.compile(rb"OK_INIT_CONTROL 1 ERROR code=([a-z]+)\r?\n")
PROBE = re.compile(rb"OK_NATIVE_UDP mode=([a-z-]+) socket=(\S+)(?: sent=(-?\d+) close=(-?\d+))?\r?\n")
LOSS = re.compile(rb"OK_SHUTDOWN abandoned_frames=(\d+) abandoned_stages=(\d+)\r?\n")
CHECKS = re.compile(rb"OK_SMP_KERNEL_CHECKS scope=hardware [^\r\n]*")


def probe_ok(nic: str, workload: str, probe: re.Match | None) -> bool:
    if probe is None:
        return workload == "none" and nic not in ("virtio", "stalled")
    if probe[1].decode() != workload:
        return False
    if nic not in ("virtio", "stalled"):
        return True
    expected = b"4" if workload == "send-close" else b"0"
    return probe[2] == b"pass" and probe[3] == expected and probe[4] == b"0"


def halt_result(tail: bytes) -> str | None:
    failure = FAILURE.search(tail)
    if failure:
        loss = LOSS.search(tail, 0, failure.start())
        if failure[1] == b"NIC transmit drain timed out" and loss and int(loss[1]) and int(loss[2]):
            return "drain-timeout"
        return "shutdown-failed"
    if CLEAN in tail:
        return "clean-halt"
    refusal = REFUSAL.search(tail)
    return f"refused-{refusal[1].decode()}" if refusal else None


def nic_args(arch: str, nic: str, fd: int | None = None) -> list[str]:
    """QEMU NIC arguments; virtio needs the QEMU end `fd` of a datagram socket pair."""
    if nic == "default":
        return []
    argv = ["-nic", "none"]
    if nic in ("virtio", "stalled"):
        device = "virtio-net-device" if arch in MMIO else "virtio-net-pci"
        properties = "" if arch in MMIO else ",disable-legacy=on"
        netdev = f"socket,id=n0,fd={fd}" if nic == "virtio" else "hubport,id=n0,hubid=0"
        argv += ["-netdev", netdev, "-device", f"{device},netdev=n0,mac=02:11:22:33:44:55{properties}"]
    return argv


def drain(sink: socket.socket) -> None:
    """The host end of the virtio netdev: take every frame until QEMU exits."""
    try:
        while sink.recv(65536):
            pass
    except OSError:
        pass


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--nic", choices=("default", "virtio", "stalled", "none"), required=True)
    parser.add_argument("--workload", choices=("open-close", "send-close", "none"), default="open-close")
    parser.add_argument("--expect", choices=("clean", "refused", "drain-timeout"), default="clean")
    parser.add_argument("--settle", type=float, default=0)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=240)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    expect = args.expect
    record = {"arch": args.arch, "nic": args.nic, "workload": args.workload, "expect": expect,
              "settle": args.settle, "scope": "hardware", "platform": "qemu"}
    with tempfile.TemporaryDirectory(prefix="ok-halt-udp-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        # The x86 image is an IDE disk QEMU locks: boot a private copy.
        kernel = Path(directory) / args.kernel.name
        shutil.copy2(args.kernel, kernel)
        sink, peer = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
        command = command_for(args.qemu.resolve(), args.arch, kernel, disk, "none",
                              native_profile=args.arch == "ppc") + nic_args(args.arch, args.nic, peer.fileno())
        record["argv"] = command
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   pass_fds=(peer.fileno(),))
        peer.close()
        threading.Thread(target=drain, args=(sink,), daemon=True).start()
        serial = bytearray()

        def wait_for(predicate) -> bool:
            deadline = time.monotonic() + args.timeout
            while not predicate():
                if time.monotonic() >= deadline or process.poll() is not None:
                    return bool(predicate())
                readable, _, _ = select.select([process.stdout], [], [], 0.1)
                if readable:
                    chunk = os.read(process.stdout.fileno(), 65536)
                    if not chunk:
                        return bool(predicate())
                    serial.extend(chunk)
            return True

        def send(text: str) -> int:
            start = len(serial)
            process.stdin.write((text + "\n").encode())
            process.stdin.flush()
            return start

        try:
            if not wait_for(lambda: PROMPT in serial):
                raise RuntimeError("guest did not reach the shell")
            if not STORAGE.search(serial):
                raise RuntimeError("guest did not mount the journalled root with the durable writer")
            probe = None
            if args.workload != "none":
                start = send(f"udp-probe {args.workload}")
                if not wait_for(lambda: PROBE.search(serial[start:]) and PROMPT in serial[start:]):
                    raise RuntimeError(f"udp-probe {args.workload} did not report")
                probe = PROBE.search(serial[start:])
                record["socket"] = probe[2].decode()
                record["sent"] = int(probe[3]) if probe[3] else None
                record["close"] = int(probe[4]) if probe[4] else None
            record["probe_ok"] = probe_ok(args.nic, args.workload, probe)

            def halt() -> tuple[str, bool]:
                start = send("service-ctl halt")
                wait_for(lambda: halt_result(serial[start:]) is not None)
                tail = bytes(serial[start:])
                loss = LOSS.search(tail)
                if loss:
                    record["abandoned_frames"] = int(loss[1])
                    record["abandoned_stages"] = int(loss[2])
                return halt_result(tail) or "timeout", SEAL in tail

            time.sleep(args.settle)
            record["result"], record["sealed"] = halt()
        finally:
            process.send_signal(signal.SIGKILL)
            process.wait()
            sink.close()
            try:
                while chunk := os.read(process.stdout.fileno(), 65536):
                    serial.extend(chunk)
            except OSError:
                pass
            (args.out / "serial.log").write_bytes(bytes(serial))
        checks = [dict(token.split(b"=", 1) for token in line.split()[2:] if b"=" in token)
                  for line in CHECKS.findall(serial)]
        record["lock_violations"] = max((int(c.get(b"lock_violations", b"0")) for c in checks), default=None)
        record["bkl_asserts"] = max((int(c.get(b"bkl_asserts", b"0")) for c in checks), default=None)
        header = subprocess.run(["dumpe2fs", "-h", str(disk)], capture_output=True, text=True).stdout
        record["needs_recovery"] = "needs_recovery" in header
        record["fsck_clean"] = subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True).returncode == 0
        problems = []
        if not record["probe_ok"]:
            problems.append("UDP probe did not complete the requested workload")
        if record["lock_violations"]:
            problems.append(f"lock_violations={record['lock_violations']}")
        if record["bkl_asserts"]:
            problems.append(f"bkl_asserts={record['bkl_asserts']}")
        if expect == "drain-timeout":
            if record["result"] != expect or SEAL in serial or CLEAN in serial:
                problems.append("expected a TX drain timeout without a seal")
        elif expect == "clean":
            if record["result"] != "clean-halt" or not record["sealed"]:
                problems.append(f"halt was {record['result']} sealed={record['sealed']}")
            if record["needs_recovery"] or not record["fsck_clean"]:
                problems.append("sealed volume needs recovery or fails e2fsck -fn")
        elif record["result"] != "refused-unsupported" or record["sealed"]:
            problems.append(f"expected refused-unsupported, got {record['result']} sealed={record['sealed']}")
        record["status"] = "fail" if problems else "pass"
        record["problems"] = problems
        (args.out / "result.json").write_text(json.dumps(record, indent=2) + "\n")
    print(f"[halt-after-udp] {args.arch} nic={args.nic} workload={args.workload} socket={record.get('socket')} "
          f"sent={record.get('sent')} settle={args.settle:g}: {record['result']} sealed={record['sealed']} expect={expect} "
          f"{record['status']}{(': ' + '; '.join(problems)) if problems else ''}", flush=True)
    return 1 if problems else 0


if __name__ == "__main__":
    raise SystemExit(main())
