#!/usr/bin/env python3
"""Boot one image with several `-m` sizes, small and large.

A size is good when the disk, the entropy source and the network card start,
the root is mounted from that disk, the shell reads and writes a file, and
the kernel says what it does with the RAM: OK_BOOT_MEMORY_LIMIT appears
exactly when RAM lies outside the profile's window. Before the PCI window
moved out of RAM, x86 machines from 771 MiB up lost their disk.

Only guest execution counts here. QEMU refusing a size is an error, not a
pass: ask for sizes the machine takes (the
kernel's docs/qualification/BOOT_MEMORY_MAP.md lists the limits).
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time

from qemu_distro import SMP_PROFILES, command_for, normalize_arch

MMIO = {"aarch64", "arm32", "rv64", "rv32"}
PROMPT = "oksh> "
# Written to the root disk and read back; the echoed input is no line "sized".
COMMANDS = ("echo sized > /root/size-probe", "cat /root/size-probe")
ANSWER = re.compile(r"^(?:oksh> )?sized\r?$", re.M)
DRIVERS = ("virtio-blk", "virtio-rng", "virtio-net")
LIMIT = re.compile(r"^OK_BOOT_MEMORY_LIMIT found_mib=(\d+) ignored_mib=(\d+) window=0x[0-9a-f]+\.\.0x[0-9a-f]+ message=",
                   re.M)


def mebibytes(size: str) -> int:
    match = re.fullmatch(r"([1-9][0-9]*)([MG])", size)
    if not match:
        raise argparse.ArgumentTypeError(f"not a memory size: {size}")
    return int(match[1]) * (1024 if match[2] == "G" else 1)


def judge(text: str) -> list[str]:
    """What is wrong with a finished boot transcript."""
    text = text.replace("\r", "")
    wrong = [f"driver {name} did not load" for name in DRIVERS
             if f"OK_DRIVER_MODULE name={name} state=loaded" not in text]
    if not re.search(r"^OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw", text, re.M):
        wrong.append("the root is not on the virtio disk")
    if not ANSWER.search(text):
        wrong.append("the shell did not write and read a file")
    if "OK_TEST_FAIL" in text:
        wrong.append("the kernel reported a failure")
    limits = LIMIT.findall(text)
    ignored = re.findall(r"^OK_BOOT_MEMORY_EXCLUDED .* reason=(?:unmapped|address-width|capacity)$", text, re.M)
    if bool(ignored) != (len(limits) == 1):
        wrong.append("ignored RAM and OK_BOOT_MEMORY_LIMIT do not match")
    return wrong


def command(qemu: Path, arch: str, kernel: Path, disk: Path, size: str, cpus: int) -> list[str]:
    result = command_for(qemu, arch, kernel, disk, "none", native_profile=arch == "ppc", cpus=cpus)
    result[result.index("-m") + 1] = size
    # The card has to start, not to reach anything: it needs no backend.
    return result + ["-nic", "none", "-device", "virtio-net-device" if arch in MMIO else "virtio-net-pci"]


def boot(arguments: list[str], timeout: float) -> str:
    process = subprocess.Popen(arguments, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output, asked, deadline = b"", 0, time.monotonic() + timeout
    try:
        while time.monotonic() < deadline:
            if select.select([process.stdout], [], [], 0.2)[0]:
                chunk = os.read(process.stdout.fileno(), 65536)
                if not chunk:
                    break
                output += chunk
            text = output.decode(errors="replace")
            if asked < len(COMMANDS) and text.count(PROMPT) > asked:
                process.stdin.write(COMMANDS[asked].encode() + b"\n")
                process.stdin.flush()
                asked += 1
            if ANSWER.search(text) or "OK_NATIVE startup=" in text or "panic" in text:
                break
    finally:
        process.terminate()
        process.wait()
    return output.decode(errors="replace")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, type=normalize_arch)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--sizes", required=True, nargs="+", help="QEMU -m values such as 1024M or 2G")
    parser.add_argument("--cpus", type=int, default=1)
    parser.add_argument("--timeout", type=float, default=240)
    parser.add_argument("--output", required=True, type=Path, help="directory for one serial log per size")
    args = parser.parse_args()
    if args.cpus > 1 and args.arch not in SMP_PROFILES:
        parser.error(f"{args.arch} has one CPU")
    args.output.mkdir(parents=True, exist_ok=True)
    failed = 0
    for size in args.sizes:
        asked = mebibytes(size)
        with tempfile.TemporaryDirectory(prefix="memory-size-") as directory:
            kernel, disk = Path(directory) / args.kernel.name, Path(directory) / "disk.img"
            shutil.copy2(args.kernel, kernel)
            shutil.copy2(args.rootfs, disk)
            text = boot(command(args.qemu, args.arch, kernel, disk, size, args.cpus), args.timeout)
        (args.output / f"{args.arch}-{size}-{args.cpus}.log").write_text(text)
        wrong = judge(text)
        limit = LIMIT.search(text.replace("\r", ""))
        used = f"ignored_mib={limit[2]}" if limit else "ignored_mib=0"
        failed += bool(wrong)
        print(f"MEMORY_SIZE {'FAIL' if wrong else 'PASS'} arch={args.arch} cpus={args.cpus} asked_mib={asked} {used}"
              + "".join(f" reason={reason!r}" for reason in wrong), flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
