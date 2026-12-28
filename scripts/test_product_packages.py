#!/usr/bin/env python3
"""The offline package source of a product image, used from the desktop
(scope=hardware: QEMU emulated devices).

The disk is a copy of `rootfs-product` with reports enabled. In a terminal of
the ordinary account: the seed is listed; `pkg install` is refused and names
`admin`; with it and the password the package is installed, runs and verifies.
After a reboot the program is still there. e2fsck finds the root clean twice.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import shutil
import sys
import tempfile

import test_desktop_workflow as day

NAME, VERSION = "greet", "2.0"  # the demonstration package of tools/build_packages.py, as the seed


def installed(g: day.Guest) -> None:
    day.started(g, "terminal", "OK_TERM")
    day.output(g, "pkg search", rf"^{NAME} {re.escape(VERSION)} *$", "the seed listed")
    day.output(g, f"pkg install {NAME}", r'put "admin" in front of the command$', "refused, with the way to do it")
    g.type(f"admin pkg install {NAME}\n", "terminal")
    day.admin_password(g, 1, day.PASSWORD)
    day.output(g, None, rf"^Installed {NAME} {re.escape(VERSION)}\.", "installed")
    day.output(g, NAME, rf"GREET_OK version={re.escape(VERSION)}", "the program runs")
    day.output(g, f"pkg verify {NAME}", rf"^{NAME} {re.escape(VERSION)}: ok", "verified")
    g.picture("installed")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    for name in ("--qemu", "--kernel", "--rootfs", "--reference", "--out"):
        parser.add_argument(name, required=True, type=Path)
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--size", default=day.DEFAULT_SIZE)
    parser.add_argument("--memory")
    parser.add_argument("--clock-offset", type=int, default=317)
    parser.add_argument("--timeout", type=float, default=900, help="Seconds per boot")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    day.apps.FAILURES += (b"OK_WINDOW_COMPOSITOR fail=", b"OK_GREETER fail=", b"OK_DESKTOP fail=", b"OK_IME fail=")
    guest = None
    with tempfile.TemporaryDirectory(prefix="ok-packages-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        day.ds.enable_reports(disk)
        try:
            guest = day.Guest(args, disk, Path(directory) / "qmp1.sock", out, "boot1")
            day.gate.account(guest)
            day.gate.desktop(guest, 1)
            installed(guest)
            guest.powered_off()
            guest.stop()
            day.clean(disk, out, "boot1")
            guest = day.Guest(args, disk, Path(directory) / "qmp2.sock", out, "boot2")
            ready = guest.expect(r"^OK_GREETER ready output=(\d+)x(\d+)", "the greeter")
            guest.mode = (int(ready.group(1)), int(ready.group(2)))
            guest.expect(r"mode=login message=none .*user=1 users=2 ", "the login screen, on the ordinary account")
            guest.use_tablet()
            guest.quiet()
            guest.secret(day.PASSWORD)
            guest.tap("ret")
            day.gate.desktop(guest, 1)
            guest.quiet()
            day.started(guest, "terminal", "OK_TERM")
            day.output(guest, NAME, rf"GREET_OK version={re.escape(VERSION)}", "still there after the reboot")
            guest.powered_off()
            guest.stop()
            day.clean(disk, out, "boot2")
            print(f"PASS scope=hardware arch={args.arch} package={NAME}-{VERSION}", flush=True)
            return 0
        except BaseException as error:
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            if guest is not None and guest.process.poll() is None:
                try:
                    day.shell.write_png(guest.screendump("failure"), out / "failure.png")
                except Exception:  # the first error is the one to report
                    pass
            return 1
        finally:
            if guest is not None:
                guest.stop()


if __name__ == "__main__":
    sys.exit(main())
