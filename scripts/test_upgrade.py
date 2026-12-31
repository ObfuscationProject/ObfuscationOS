#!/usr/bin/env python3
"""Import a used copy of the published x86_64 alpha 2 release, then boot it in QEMU."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import select
import shutil
import subprocess
import sys
from unittest.mock import patch
import zipfile

import test_desktop_workflow as day

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_release  # noqa: E402
import upgrade  # noqa: E402

ARCH = "x86_64"
BASE = json.loads((ROOT / f"config/upgrade/{ARCH}.json").read_bytes())


class Control(day.apps.Qmp):
    """Local FIFOs also work when the host forbids binding sockets."""

    def connect(self, path, deadline, process):
        self.reader = os.open(str(path) + ".out", os.O_RDWR)
        self.writer = os.open(str(path) + ".in", os.O_RDWR)
        return self

    def settimeout(self, seconds):
        self.timeout = seconds

    def recv(self, size):
        if not select.select([self.reader], [], [], self.timeout)[0]:
            raise TimeoutError
        return os.read(self.reader, size)

    def sendall(self, data):
        if os.write(self.writer, data) != len(data):
            raise OSError("short QMP command")

    def close(self):
        os.close(self.reader)
        os.close(self.writer)


class Guest(day.Guest):
    def machine(self, args, disk, path):
        command = day.desktop_command(args.qemu, ARCH, args.kernel, disk, restart=True)
        for suffix in (".in", ".out"):
            os.mkfifo(str(path) + suffix)
        return [*command, "-chardev", f"pipe,id=control,path={path}", "-mon", "chardev=control,mode=control"], ()

    def pump(self, timeout):
        day.apps.Guest.pump(self, timeout)

    def screen(self, name, at, context):
        # Two releases can paint different pixels. Check the actual terminal output below.
        self.picture(f"{self.label}-{name}")


def session(g, enroll):
    if enroll:
        day.gate.account(g)
    else:
        ready = g.expect(r"^OK_GREETER ready output=(\d+)x(\d+)", "the greeter")
        g.mode = (int(ready[1]), int(ready[2]))
        g.expect(r"mode=login message=none .*user=1 users=2 ", "the existing login")
        g.quiet()
        g.secret(day.PASSWORD)
        g.tap("ret")
    day.gate.desktop(g, 1)
    g.quiet()
    day.started(g, "terminal", "OK_TERM")
    if enroll:
        day.output(g, "echo cedar >notes; cat notes", "^cedar$", "saved a document")
        day.output(g, "mkdir -p .config/okgui; echo 'wallpaper = paper' >.config/okgui/settings.conf; "
                   "cat .config/okgui/settings.conf", "^wallpaper = paper$", "saved settings")
        g.type("admin pkg install lua\n", "terminal")
        day.admin_password(g, 1, day.PASSWORD)
        day.output(g, None, r"^Installed lua 5\.4\.9\.", "installed Lua")
    else:
        day.output(g, "echo $(id -u)-$HOME", "^1000-/home/ann$", "ordinary login and home")
        day.output(g, "cat notes", "^cedar$", "document")
        day.output(g, "cat .config/okgui/settings.conf", "^wallpaper = paper$", "settings")
        day.output(g, "pkg search", r"^lua 5\.4\.9 *$", "signed repository")
    day.output(g, "lua -v", r"^Lua 5\.4\.9", "Lua runs")
    day.output(g, "pkg verify lua", r"^lua 5\.4\.9: ok", "Lua verifies")
    version = 2 if enroll else 3
    day.output(g, "cat /etc/os-release", rf"^VERSION_ID=0\.1\.0-alpha\.{version}$", "release version")
    day.gate.power_off(g)


def boot(args, pair, label, cut=None):
    args.kernel = pair / "kernel.bin"
    disk = pair / "disk.img"
    print(f"Boot {label}", flush=True)
    with patch.object(day.apps, "Qmp", Control):
        g = Guest(args, disk, args.out / label, args.out, label)
    try:
        if cut:
            g.expect(cut, "cut power")
            g.process.kill()
            return
        session(g, label == "enroll")
    finally:
        g.stop()
        g.qmp.close()
    day.clean(disk, args.out, label)


def original(args):
    old = args.out / "original"
    old.mkdir()
    data = args.alpha2.read_bytes()
    upgrade.require(upgrade.sha(data) == BASE["zip_sha256"], "wrong published alpha 2 checksum")
    copy = args.out / "alpha2.zip"
    copy.write_bytes(data)
    with zipfile.ZipFile(copy) as archive:
        top = f"ObfuscationOS-{upgrade.OLD}-{ARCH}"
        record = json.loads(archive.read(f"{top}/BUILD.json"))
        for name in ("kernel.bin", "disk.img"):
            target = old / name
            target.write_bytes(archive.read(f"{top}/{name}"))
            upgrade.require(upgrade.digest(target) == record["images"][name], f"wrong {name}")
    disk = old / "disk.img"
    upgrade.require(upgrade.baseline(disk.read_bytes()) == {k: BASE[k] for k in ("version", "defaults", "system_sha256")},
                    "published system differs from baseline")
    day.ds.enable_reports(disk)
    boot(args, old, "enroll")
    return old


def interrupted(folder, pin, point):
    # Exit without running TemporaryDirectory cleanup, as on a host power cut.
    pid = os.fork()
    if pid == 0:
        def cut(name):
            if point == name:
                os._exit(77)
        try:
            upgrade.prepare(folder, ARCH, pin, cut)
        finally:
            os._exit(1)
    upgrade.require(os.waitpid(pid, 0)[1] == 77 << 8, f"missed {point}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("alpha2", "kernel", "rootfs", "qemu", "reference", "out"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=900)
    args = parser.parse_args()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True)
    args.clock_offset = 0
    folder = args.out / "candidate"
    folder.mkdir()
    shutil.copyfile(args.kernel, folder / "kernel.bin")
    shutil.copyfile(args.rootfs, folder / "disk.img")
    images = {name: upgrade.digest(folder / name) for name in ("kernel.bin", "disk.img")}
    files = build_release.upgrade_files({"arch": ARCH, "version": upgrade.NEW, "images": images},
                                        (folder / "disk.img").read_bytes())
    for name, data in files.items():
        (folder / name).write_bytes(data)
    pin = upgrade.sha(files["SYSTEM.json"])
    with patch.object(build_release, "VERSION", upgrade.NEW):
        (folder / "start.sh").write_text(build_release.start_sh(ARCH, pin))
    old = original(args)
    disk = old / "disk.img"
    original_hash = upgrade.digest(disk)
    shutil.copyfile(disk, folder / "alpha2.img")
    normal = args.out / "normal"
    shutil.copytree(folder, normal)
    subprocess.run([sys.executable, "-IB", "upgrade.pyz", ARCH, pin], cwd=normal, check=True)
    boot(args, normal / "upgraded", "uninterrupted")
    interrupted(folder, pin, "directory")
    upgrade.require(not (folder / "upgraded").exists(), "early switch")
    # The old machine is still usable. Give this power cut its own writable copy.
    fallback = args.out / "fallback"
    shutil.copytree(old, fallback)
    boot(args, fallback, "before", r"^OK_GREETER ready ")
    interrupted(folder, pin, "renamed")
    active = upgrade.prepare(folder, ARCH, pin)
    boot(args, active, "after", r"^OK_STORAGE scope=hardware .*filesystem=ext4 .*writer=durable")
    boot(args, upgrade.prepare(folder, ARCH, pin), "login")
    upgrade.require(upgrade.digest(disk) == upgrade.digest(folder / "alpha2.img")
                    == upgrade.digest(normal / "alpha2.img") == original_hash,
                    "alpha 2 disk changed")
    for label in ("uninterrupted", "login"):
        log = (args.out / f"serial-{label}.log").read_bytes().splitlines()
        upgrade.require(any(b"surface=background " in line and b"wallpaper=1" in line for line in log),
                        f"saved wallpaper did not appear in {label}")
    for path in ("/etc/accounts.db", "/etc/users.db", "/etc/okgui/settings.conf", "/var/pkg/serial",
                 "/var/pkg/repo/INDEX.sig", "/home/ann/notes", "/home/ann/.config/okgui/settings.conf"):
        value = day.on_disk(disk, path)
        for pair in (active, normal / "upgraded"):
            upgrade.require(value and value == day.on_disk(pair / "disk.img", path), f"changed {path}")
    print("PASS x86_64 alpha 2 import, cuts before and after publication, login and store")


if __name__ == "__main__":
    main()
