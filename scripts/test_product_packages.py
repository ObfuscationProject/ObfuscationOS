#!/usr/bin/env python3
"""The offline package source of a product image, used from the desktop
(scope=hardware: QEMU emulated devices).

The disk is a copy of `rootfs-product` with reports enabled. In a terminal of
the ordinary account: the seed is listed; `pkg install` is refused and names
`admin`; with it and the password the package is installed, runs and verifies.
After a reboot the program is still there. e2fsck finds the root clean twice.
With --load the terminal runs a background HTTP download, comparison and
rename loop alongside the installation. The host checks both files after reboot.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import shutil
import sys
import tempfile

import test_desktop_workflow as day

# The demonstration package of tools/build_packages.py, as the seed. A release seeds the store set:
# --package lua --version 5.4.9 --run "lua -v" --answer "Lua 5\\.4\\.9"
NAME, VERSION, RUN, ANSWER = "greet", "2.0", "greet", r"GREET_OK version=2\.0"


def finish(guest: day.Guest, args, disk: Path, out: Path) -> None:
    guest.powered_off()
    guest.stop()
    if args.smp > 1:
        report = day.check_desktop_smp(guest.serial, args.arch, args.smp)
        print(f"{guest.label} SMP {report}", flush=True)
    day.clean(disk, out, guest.label)


def installed(g: day.Guest, args) -> None:
    name, version = args.package, args.version
    day.started(g, "terminal", "OK_TERM")
    day.output(g, "pkg search", rf"^{name} {re.escape(version)} *$", "the seed listed")
    day.output(g, f"pkg install {name}", r'put "admin" in front of it$', "refused, with the way to do it")
    if args.load:
        day.network(g)
        ready = day.output(g, f"url={day.URL}; fetch -o base $url && echo prepared || echo prepare-failed",
                           r"^(prepared|prepare-failed)$", "the reference file")
        if ready != "prepared":
            raise RuntimeError("reference download failed")
        g.type("(n=0; while [ ! -e stop ]; do fetch -o part $url && cmp base part && "
               "mv part copy || exit 1; n=$((n+1)); done; echo $n >count) >load.log 2>&1 & worker=$!\n", "terminal")
    g.type(f"admin pkg install {name}\n", "terminal")
    day.admin_password(g, 1, day.PASSWORD)
    day.output(g, None, rf"^Installed {name} {re.escape(version)}\.", "installed")
    day.output(g, args.run, args.answer, "the program runs")
    day.output(g, f"pkg verify {name}", rf"^{name} {re.escape(version)}: ok", "verified")
    if args.load:
        row = day.output(g, "touch stop && wait $worker && n=$(cat count) && echo copies=$n || echo load-failed",
                         r"^(copies=\d+|load-failed)$", "the download worker finished")
        if not re.fullmatch(r"copies=[1-9]\d*", row):
            raise RuntimeError("download, comparison or rename failed")
        print(f"  {row}", flush=True)
    g.picture("installed")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    for name in ("--qemu", "--kernel", "--rootfs", "--reference", "--out"):
        parser.add_argument(name, required=True, type=Path)
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--load", action="store_true", help="Download and compare files during package installation")
    parser.add_argument("--size", default=day.DEFAULT_SIZE)
    parser.add_argument("--memory")
    parser.add_argument("--clock-offset", type=int, default=317)
    parser.add_argument("--timeout", type=float, default=900, help="Seconds per boot")
    parser.add_argument("--package", default=NAME, help="A package of the seed")
    parser.add_argument("--version", default=VERSION)
    parser.add_argument("--run", default=RUN, help="A command of the package")
    parser.add_argument("--answer", default=ANSWER, help="Regular expression its output matches")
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
            installed(guest, args)
            finish(guest, args, disk, out)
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
            day.output(guest, args.run, args.answer, "still there after the reboot")
            finish(guest, args, disk, out)
            if args.load:
                for name in ("base", "copy"):
                    if day.on_disk(disk, f"/home/{day.USER}/{name}") != guest.peer.payload:
                        raise RuntimeError(f"{name} differs from the test server's payload after reboot")
            print(f"PASS scope=hardware arch={args.arch} package={args.package}-{args.version}", flush=True)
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
