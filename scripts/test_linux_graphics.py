#!/usr/bin/env python3
"""A Linux program on the files of a Linux graphics driver in a driver domain (scope=hardware, QEMU).

  test_linux_graphics.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img --probe bootstrap.elf --out DIR

The kernel is built with --liblinux=y, and the image's boot archive carries the
virtio_gpu package of the liblinux repository (--linux_graphics_driver=FILE).
The probe is tests/musl/graphics_static.c, built with tools/build_musl_probe.py.
It makes, maps and shares buffers between processes, waits for fences with
timeouts, signals and SIGKILL, works from many threads at once and shows
pictures as a display server does. Use --cpus 4 as well.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import shutil
import tempfile

from qemu_distro import SMP_PROFILES, normalize_arch
from test_power_actions import Guest
from test_session_devices import install

STEPS = ("memory", "waits", "many", "screen")
VERDICT = re.compile(rb"^(?:oksh> )?GRAPHICS_(PASS checks=(\d+)|FAIL [^\r\n]*)\r?$", re.M)
LOADED = b"OK_LIBLINUX package=loaded"
DEVICE = ("-device", "virtio-gpu-pci,id=card")


def judge(output: bytes) -> str | None:
    """What is wrong with the serial output from the boot on, if anything."""
    if LOADED not in output or b"OK_LIBLINUX graphics=attached" not in output:
        return "the driver was not loaded"
    verdicts = VERDICT.findall(output)
    if len(verdicts) != 1:
        return f"{len(verdicts)} verdicts"
    if not verdicts[0][1]:
        return verdicts[0][0].decode()
    steps = tuple(name.decode() for name in re.findall(rb"GRAPHICS_STEP (\w+) ms=\d+", output))
    if steps != STEPS:
        return f"steps {steps}"
    if b"graphics_end=" in output or output.count(b"OK_LIBLINUX graphics=attached") != 1:
        return "the driver ended"
    violations = [int(count) for count in re.findall(rb"\bviolations=(\d+)", output)]
    return f"lock violations {violations}" if any(violations) else None


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, type=normalize_arch)
    for name in ("qemu", "kernel", "rootfs", "probe", "out"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    parser.add_argument("--cpus", type=int, default=1)
    parser.add_argument("--timeout", type=float, default=300)
    args = parser.parse_args()
    if args.cpus > 1 and args.arch not in SMP_PROFILES:
        parser.error(f"{args.arch} has one CPU")
    args.devices = DEVICE
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="linux-graphics-") as directory:
        work = Path(directory)
        disk = work / "disk.img"
        shutil.copy2(args.rootfs, disk)
        install(disk, work, {"/root/graphics": args.probe.read_bytes()}, mode="0755")
        guest = Guest(args, disk, args.out / f"{args.arch}-{args.cpus}.log", reboot=False)
        try:
            guest.boot(durable=False)
            start = guest.send("/root/graphics")
            guest.wait_for(lambda: VERDICT.search(guest.serial, start), "the probe's verdict")
            output = bytes(guest.serial)
        finally:
            guest.process.kill()
            guest.process.wait()
            guest.log.write_bytes(guest.serial)
    wrong = judge(output)
    if wrong:
        raise SystemExit(f"LINUX_GRAPHICS FAIL arch={args.arch} cpus={args.cpus} reason={wrong}")
    print(f"LINUX_GRAPHICS PASS arch={args.arch} cpus={args.cpus} steps={','.join(STEPS)} scope=hardware")


if __name__ == "__main__":
    main()
