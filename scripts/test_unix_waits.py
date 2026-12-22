#!/usr/bin/env python3
"""Blocking connect() and accept() on UNIX stream sockets (scope=hardware, QEMU).

  test_unix_waits.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img --probe bootstrap.elf --out DIR

The probe is tests/musl/unix_wait_static.c, built with tools/build_musl_probe.py.
It fills a listener's queue and checks that a further connect waits for a
place, that accept waits for a connection, how a signal, SA_RESTART, SIGTERM
and the closing listener end the waits, that listen()'s backlog is honoured up
to the kernel's cap, and that eight clients and three acceptors on a queue of
two exchange every byte. Use --cpus 4 as well: the two sides then race.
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

CHECKS = 11
VERDICT = re.compile(rb"^(?:oksh> )?UNIX_WAIT_(PASS checks=(\d+)|FAIL [^\r\n]*)\r?$", re.M)


def judge(output: bytes) -> str | None:
    """What is wrong with the probe's output, if anything."""
    verdicts = VERDICT.findall(output)
    if len(verdicts) != 1:
        return f"{len(verdicts)} verdicts"
    text, checks = verdicts[0]
    if not checks:
        return text.decode()
    if int(checks) != CHECKS:
        return f"{int(checks)} checks ran, not {CHECKS}"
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
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="unix-waits-") as directory:
        work = Path(directory)
        disk = work / "disk.img"
        shutil.copy2(args.rootfs, disk)
        install(disk, work, {"/root/unix-wait": args.probe.read_bytes()}, mode="0755")
        guest = Guest(args, disk, args.out / f"{args.arch}-{args.cpus}.log", reboot=False)
        try:
            guest.boot(durable=False)
            start = guest.send("/root/unix-wait")
            guest.wait_for(lambda: VERDICT.search(guest.serial, start), "the probe's verdict")
            output = bytes(guest.serial[start:])
        finally:
            guest.process.kill()
            guest.process.wait()
            guest.log.write_bytes(guest.serial)
    wrong = judge(output)
    if wrong:
        raise SystemExit(f"UNIX_WAITS FAIL arch={args.arch} cpus={args.cpus} reason={wrong}")
    print(f"UNIX_WAITS PASS arch={args.arch} cpus={args.cpus} checks={CHECKS} scope=hardware")


if __name__ == "__main__":
    main()
