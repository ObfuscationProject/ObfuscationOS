#!/usr/bin/env python3
"""A Linux program on the files of a Linux graphics driver in a driver domain (scope=hardware, QEMU).

  test_linux_graphics.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img --probe bootstrap.elf --out DIR

The kernel is built with --liblinux=y, and the image's boot archive carries the
virtio_gpu package of the liblinux repository (--linux_graphics_driver=FILE).
The probe is tests/musl/graphics_static.c, built with tools/build_musl_probe.py.
It makes, maps and shares buffers between processes, waits for fences with
timeouts, signals and SIGKILL, works from many threads at once and shows
pictures as a display server does. Use --cpus 4 as well.

With --mesa FILE in place of --probe the card has 3D (virtio-gpu-gl-pci), and
FILE, mesa-check of the mesa package, must draw with the host's graphics through
virgl. This opens a window on the host, since QEMU needs a display with OpenGL.
The card may have no screen then, so the probe cannot run there.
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
DEVICE_3D = ("-device", "virtio-gpu-gl-pci,id=card")
RENDERER = re.compile(rb"^GL_RENDERER=([^\r\n]*) (PASS|FAIL [^\r\n]*)\r?$", re.M)


def judge_driver(output: bytes) -> str | None:
    """What the kernel's own lines say against the driver, if anything."""
    if LOADED not in output or b"OK_LIBLINUX graphics=attached" not in output:
        return "the driver was not loaded"
    if b"graphics_end=" in output or output.count(b"OK_LIBLINUX graphics=attached") != 1:
        return "the driver ended"
    violations = [int(count) for count in re.findall(rb"\bviolations=(\d+)", output)]
    return f"lock violations {violations}" if any(violations) else None


def judge_mesa(output: bytes) -> str | None:
    """What is wrong with the output of mesa-check, if anything."""
    drawn = RENDERER.search(output)
    if not drawn or drawn[2] != b"PASS":
        return drawn[0].decode() if drawn else "no answer"
    if not drawn[1].startswith(b"virgl"):
        return f"the renderer is {drawn[1].decode()}"
    return judge_driver(output)


def judge(output: bytes) -> str | None:
    """What is wrong with the serial output from the boot on, if anything."""
    if LOADED not in output:
        return "the driver was not loaded"
    verdicts = VERDICT.findall(output)
    if len(verdicts) != 1:
        return f"{len(verdicts)} verdicts"
    if not verdicts[0][1]:
        return verdicts[0][0].decode()
    steps = tuple(name.decode() for name in re.findall(rb"GRAPHICS_STEP (\w+) ms=\d+", output))
    if steps != STEPS:
        return f"steps {steps}"
    return judge_driver(output)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, type=normalize_arch)
    for name in ("qemu", "kernel", "rootfs", "out"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    program = parser.add_mutually_exclusive_group(required=True)
    program.add_argument("--probe", type=Path)
    program.add_argument("--mesa", type=Path)
    parser.add_argument("--cpus", type=int, default=1)
    parser.add_argument("--timeout", type=float, default=300)
    args = parser.parse_args()
    if args.cpus > 1 and args.arch not in SMP_PROFILES:
        parser.error(f"{args.arch} has one CPU")
    args.devices = DEVICE_3D if args.mesa else DEVICE
    if args.mesa:
        args.display = "gtk,gl=on"
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="linux-graphics-") as directory:
        work = Path(directory)
        disk = work / "disk.img"
        shutil.copy2(args.rootfs, disk)
        install(disk, work, {"/root/graphics": (args.probe or args.mesa).read_bytes()}, mode="0755")
        guest = Guest(args, disk, args.out / f"{args.arch}-{args.cpus}.log", reboot=False)
        try:
            guest.boot(durable=False)
            start = guest.send("/root/graphics")
            verdict = RENDERER if args.mesa else VERDICT
            guest.wait_for(lambda: verdict.search(guest.serial, start), "the program's verdict")
        finally:
            guest.process.kill()
            guest.process.wait()
            guest.log.write_bytes(guest.serial)
    wrong = (judge_mesa if args.mesa else judge)(bytes(guest.serial))
    if wrong:
        raise SystemExit(f"LINUX_GRAPHICS FAIL arch={args.arch} cpus={args.cpus} reason={wrong}")
    steps = "mesa" if args.mesa else ",".join(STEPS)
    print(f"LINUX_GRAPHICS PASS arch={args.arch} cpus={args.cpus} steps={steps} scope=hardware")


if __name__ == "__main__":
    main()
