#!/usr/bin/env python3
"""Halt after a UDP socket (scope=hardware, QEMU).

  test_halt_after_udp.py --arch A --qemu QEMU --kernel distro/kernel.bin --rootfs rootfs.ext4.img
                         --nic default|virtio|stalled|none [--workload open-close|send-close|none]
                         [--expect clean|refused|nic-fault] [--settle S]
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
- nic-fault: for an injected corrupt completion or reset timeout, require
  the matching clean=0 failure and abandoned stages without a storage seal.
Explicit virtio and stalled workloads must open and close the socket and
report the requested send length. With virtio, send-close must also deliver
the HALT datagram to the host. A clean stalled run with a workload must
report abandoned frames and zero abandoned stages.
--workload none skips the probe for any NIC. A clean baseline still
requires a sealed root, clean halt and filesystem checks.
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
configures the link (its neighbour and router solicitations).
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
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qemu_distro import command_for  # noqa: E402
import static_udp_peer as udp  # noqa: E402

PROMPT = b"oksh> "
MMIO = {"aarch64", "arm32", "rv64", "rv32"}
STORAGE = re.compile(rb"OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered writer=durable")
SEAL = b"OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable"
SEAL_LINE = re.compile(SEAL + rb"\r?\n")
CLEAN = b"OK_SHUTDOWN clean=1 action=halt"
CLEAN_LINE = re.compile(CLEAN + rb"\r?\n")
NIC_FAULTS = {
    b"Virtio net reset timed out",
    b"Virtio net TX used length is not zero",
    b"Virtio net TX used index exceeds published work",
    b"Virtio net completion violates descriptor ownership",
}
FAILURE = re.compile(rb"OK_SHUTDOWN clean=0 failed=([^\r\n]*)\r?\n")
REFUSAL = re.compile(rb"OK_INIT_CONTROL 1 ERROR code=([a-z]+)\r?\n")
PROBE = re.compile(rb"OK_NATIVE_UDP mode=([a-z-]+) socket=(\S+)(?: sent=(-?\d+) close=(-?\d+))?\r?\n")
LOSS = re.compile(rb"OK_SHUTDOWN abandoned_frames=(\d+) abandoned_stages=(\d+)\r?\n")
CHECKS = re.compile(rb"OK_SMP_KERNEL_CHECKS scope=hardware [^\r\n]*")


def probe_ok(nic: str, workload: str, probe: re.Match | None) -> bool:
    if probe is None:
        return workload == "none"
    if probe[1].decode() != workload:
        return False
    if nic not in ("virtio", "stalled"):
        return True
    expected = b"4" if workload == "send-close" else b"0"
    return probe[2] == b"pass" and probe[3] == expected and probe[4] == b"0"


def halt_result(tail: bytes) -> str | None:
    if FAILURE.search(tail):
        return "shutdown-failed"
    if CLEAN_LINE.search(tail):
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


def probe_frame(frame: bytes) -> bool:
    # Only the ephemeral source port and IPv4 identification vary between runs.
    if len(frame) != 60:
        return False
    port = int.from_bytes(frame[34:36], "big")
    ident = int.from_bytes(frame[18:20], "big")
    return port >= 49152 and frame == udp.datagram(
        udp.LOCAL_MAC, udp.PEER_MAC, udp.LOCAL_IP, udp.PEER_IP, port, 12345, ident, b"HALT")


def drain(sink: socket.socket) -> bool:
    """Drain queued frames, including any left when the guest exits."""
    received = False
    try:
        while frame := sink.recv(65536, socket.MSG_DONTWAIT):
            if probe_frame(frame):
                received = True
    except BlockingIOError:
        pass
    return received


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--nic", choices=("default", "virtio", "stalled", "none"), required=True)
    parser.add_argument("--workload", choices=("open-close", "send-close", "none"), default="open-close")
    parser.add_argument("--expect", choices=("clean", "refused", "nic-fault"), default="clean")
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
        record["frame_received"] = False
        serial = bytearray()

        def wait_for(predicate, timeout=args.timeout) -> bool:
            deadline = time.monotonic() + timeout
            while not predicate():
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return bool(predicate())
                readable, _, _ = select.select([process.stdout, sink], [], [], min(remaining, 0.1))
                if sink in readable:
                    record["frame_received"] |= probe_frame(sink.recv(65536))
                if process.stdout in readable:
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
                record["frame_received"] = False
                start = send(f"udp-probe {args.workload}")
                if not wait_for(lambda: PROBE.search(serial[start:]) and PROMPT in serial[start:]):
                    raise RuntimeError(f"udp-probe {args.workload} did not report")
                probe = PROBE.search(serial[start:])
                record["socket"] = probe[2].decode()
                record["sent"] = int(probe[3]) if probe[3] else None
                record["close"] = int(probe[4]) if probe[4] else None
            record["probe_ok"] = probe_ok(args.nic, args.workload, probe)

            wait_for(lambda: False, args.settle)
            start = send("service-ctl halt")
            wait_for(lambda: halt_result(serial[start:]) is not None)
        finally:
            process.send_signal(signal.SIGKILL)
            process.wait()
            record["frame_received"] |= drain(sink)
            sink.close()
            try:
                while chunk := os.read(process.stdout.fileno(), 65536):
                    serial.extend(chunk)
            except OSError:
                pass
            (args.out / "serial.log").write_bytes(bytes(serial))
        tail = bytes(serial[start:])
        record["result"] = halt_result(tail) or "timeout"
        seal = SEAL_LINE.search(tail)
        record["sealed"] = seal is not None
        losses = list(LOSS.finditer(tail))
        loss = losses[0] if losses else None
        if loss:
            record["abandoned_frames"] = int(loss[1])
            record["abandoned_stages"] = int(loss[2])
        checks = [dict(token.split(b"=", 1) for token in line.split()[2:] if b"=" in token)
                  for line in CHECKS.findall(serial)]
        record["lock_violations"] = max((int(c.get(b"lock_violations", b"0")) for c in checks), default=None)
        record["bkl_asserts"] = max((int(c.get(b"bkl_asserts", b"0")) for c in checks), default=None)
        header = subprocess.run(["dumpe2fs", "-h", str(disk)], capture_output=True, text=True)
        record["needs_recovery"] = "needs_recovery" in header.stdout
        record["fsck_clean"] = subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True).returncode == 0
        problems = []
        if len(losses) > 1:
            problems.append("multiple shutdown loss reports")
        if not record["probe_ok"]:
            problems.append("UDP probe did not complete the requested workload")
        if args.nic == "virtio" and args.workload == "send-close" and not record["frame_received"]:
            problems.append("host did not receive the HALT datagram")
        if record["lock_violations"]:
            problems.append(f"lock_violations={record['lock_violations']}")
        if record["bkl_asserts"]:
            problems.append(f"bkl_asserts={record['bkl_asserts']}")
        if expect == "nic-fault":
            failure = FAILURE.search(tail)
            if (not failure or failure[1] not in NIC_FAULTS or not loss or not int(loss[2])
                    or loss.end() > failure.start() or SEAL in serial or CLEAN in serial):
                problems.append("expected a NIC fault and abandoned stages without a seal")
        elif expect == "clean":
            clean = CLEAN_LINE.search(tail)
            if record["result"] != "clean-halt" or not clean or not seal or seal.end() > clean.start():
                problems.append(f"halt was {record['result']} sealed={record['sealed']}")
            if loss and (int(loss[2]) or not seal or seal.end() > loss.start()
                         or not clean or loss.end() > clean.start()):
                problems.append("invalid shutdown loss report for a clean halt")
            if args.nic == "stalled" and args.workload != "none" and (not loss or not int(loss[1])):
                problems.append("stalled NIC did not report abandoned frames")
            if header.returncode or record["needs_recovery"] or not record["fsck_clean"]:
                problems.append("sealed volume failed dumpe2fs, needs recovery or fails e2fsck -fn")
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
