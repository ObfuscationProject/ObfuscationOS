#!/usr/bin/env python3
"""Exercise daily desktop paths on a disposable x86_64 image, entirely offline.

QMP runs on stdio. The serial port is output only. All input goes through
the emulated keyboard and tablet, including the password prompts.
"""
from __future__ import annotations

import argparse
from datetime import timedelta
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import tempfile
import time

import desktop_session as ds
import test_desktop_shell as gate
import test_desktop_workflow as day
import test_removable_media as media
from test_display_input import Qmp


class Monitor(Qmp):
    """Use the same deadline and JSON decoder as the socket-based gates."""

    def __init__(self, process, deadline):
        self.process, self.deadline = process, deadline
        self.socket, self.buffer = self, b""
        self.limit()
        self.receive()
        self.command("qmp_capabilities")

    def settimeout(self, seconds):
        self.timeout = seconds

    def sendall(self, data):
        self.process.stdin.write(data)
        self.process.stdin.flush()

    def recv(self, size):
        if not select.select([self.process.stdout], [], [], self.timeout)[0]:
            raise TimeoutError
        return os.read(self.process.stdout.fileno(), size)


class Guest(media.Guest):
    def __init__(self, args, disk, out):
        self.args, self.out, self.label = args, out, "daily"
        self.reference, self.entries = args.reference.resolve(), gate.ROOT / "apps/gui/entries"
        self.mode, self.pointer_at = (0, 0), None
        self.converted, self.converted_to = "", 0
        self.serial, self.start = bytearray(), 0
        self.offset = timedelta()
        path = out / "serial.log"
        path.touch()
        self.port = path.open("rb")
        self.command = day.desktop_command(args.qemu.resolve(), "x86_64", args.kernel.resolve(), disk)
        self.command[self.command.index("-serial") + 1] = f"file:{path}"
        self.command += ["-qmp", "stdio", "-device", "qemu-xhci,id=sticks"]
        self.process = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.deadline = time.monotonic() + args.timeout
        try:
            self.qmp = Monitor(self.process, self.deadline)
        except BaseException:
            self.stop()
            raise

    def pump(self, timeout):
        data = self.port.read()
        if data:
            self.serial.extend(data)
            if b"OK_TEST_FAIL " in self.serial or b"OK_EDIT fail=" in self.serial:
                raise RuntimeError("guest failure marker in serial.log")
        elif self.process.poll() is not None:
            raise RuntimeError(f"QEMU exited ({self.process.returncode})")
        else:
            time.sleep(min(timeout, 0.05))

    def stop(self):
        self.port.close()
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait(timeout=10)


def full_disk(args, disk, out):
    """Boot a full, freshly made desktop image and inspect it offline before retrying."""
    boot = out / "full"
    boot.mkdir()
    original = day.on_disk(disk, "/etc/accounts.db")

    def free_space():
        data = subprocess.check_output(["dumpe2fs", "-h", disk], stderr=subprocess.PIPE, text=True,
                                       env=dict(os.environ, LC_ALL="C"))
        return int(re.search(r"Free blocks:\s+(\d+)", data)[1]) * int(re.search(r"Block size:\s+(\d+)", data)[1])

    size = free_space()
    if not original or not 0 < size <= 64 << 20:
        raise RuntimeError("expected a fresh desktop image with at most 64 MiB of free space")
    ds.add_root_file(disk, "/reserve", "x" * size)
    if free_space():
        raise RuntimeError("test image is not full")
    day.clean(disk, boot, "before")
    g = Guest(args, disk, boot)
    try:
        ready = g.expect(r"^OK_GREETER ready output=(\d+)x(\d+)", "the greeter on a full disk")
        g.mode = int(ready[1]), int(ready[2])
        g.expect(r"^OK_GREETER frame=\d+ .*mode=enroll ", "the first-account form")
        g.quiet()
        for value in (gate.USER, gate.PASSWORD, gate.PASSWORD):
            g.secret(value)
            g.tap("ret")
        g.expect(r"mode=enroll message=refused .*busy=0 .*users=0 ", "no account selected after failure")
        g.quiet()
        g.click(g.mode[0] - 70, g.mode[1] - 46)
        g.expect(r"mode=enroll .*confirm=[1-9]", "shutdown confirmation")
        g.quiet()
        g.tap("tab")
        g.tap("ret")
        g.expect(r"^OK_SHUTDOWN clean=1 action=poweroff", "clean shutdown on the full disk")
        if g.process.wait(timeout=30):
            raise RuntimeError("QEMU failed to power off")
    finally:
        g.stop()
    day.clean(disk, boot, "after")
    if day.on_disk(disk, "/etc/accounts.db") != original:
        raise RuntimeError("the administrator changed on a full disk")
    for path in ("/etc/users.db", "/etc/.users.next", "/etc/.users.tmp", "/etc/.accounts.next",
                 "/etc/.accounts.tmp", "/home/" + gate.USER):
        result = subprocess.run(["debugfs", "-R", "stat " + path, disk], capture_output=True, text=True,
                                check=True, env=dict(os.environ, LC_ALL="C"))
        if "File not found" not in result.stderr:
            raise RuntimeError(f"could not confirm absence of {path}")
    subprocess.run(["debugfs", "-w", "-R", "rm /reserve", disk], check=True, capture_output=True)
    if not free_space():
        raise RuntimeError("failed to release the test reserve")


def repeated_save(g):
    day.started(g, "terminal", "OK_TERM")
    day.output(g, "touch notes.txt && ln notes.txt twin && echo linked", r"^linked$", "hard links made")
    day.started(g, "editor", "OK_EDIT")
    key = rf"^OK_EDIT ev=\d+ key={ds.EVDEV['w']} mods=0 pressed="
    g.key("w", True)
    try:
        g.expect(key + "2$", "three repeats of one press", 3)
    finally:
        g.key("w", False)
    g.expect(key + "0$", "release")
    g.quiet()
    count = g.count(key + "2$") + 1
    g.chord("s", "ctrl")
    result = g.expect(r"^OK_EDIT io=save .* result=(\d+) bytes=(\d+)", "editor save")
    if (int(result[1]), int(result[2])) != (0, count) or g.count(key + "1$") != 1:
        raise RuntimeError(f"wrong repeat count or save failure, expected {count}, got {result[0]}")
    g.expect_since("OK_EDIT io=save", r"^OK_EDIT frame=.* dirty=0 ", "clean editor after save")
    g.quiet()  # allow an in-place write notification to finish reloading
    day.closed(g, "OK_EDIT")
    day.show(g, "terminal")
    day.output(g, 'test notes.txt -ef twin && echo alias=$(cat twin)', rf"^alias=w{{{count}}}$",
               "the other name still refers to the edited inode")


def logs(g):
    day.started(g, "logs", "OK_LOGS")
    g.expect(r"^OK_LOGS ev=\d+ complete", "initial log access")
    for password, result in ((gate.WRONG, "failed"), (gate.PASSWORD, "read")):
        g.tap("u", "ctrl", ("OK_LOGS private-frame=", 1))
        for key, shift in ds.key_strokes(password):
            g.tap(key, "shift" if shift else None, ("OK_LOGS private-frame=", 1))
        g.tap("ret")
        auth = "denied" if password == gate.WRONG else "ok"
        g.expect(rf"^OK_ADMIN event=authenticate uid=1000 result={auth}$", f"administrator authentication {auth}")
        g.expect(rf"^OK_LOGS snapshot={result}$", "wrong password refused" if auth == "denied" else "snapshot read")
        g.quiet()
    private = g.since("OK_LOGS ready").split("private-frame=", 1)[1]
    if re.search(r"^OK_LOGS (?:ev=.*key=|frame=|io=read)", private, re.M):
        raise RuntimeError("private log activity in replay")
    day.closed(g, "OK_LOGS")


def zone(g):
    day.clock(g, timedelta())
    day.started(g, "settings", "OK_PREFS")
    x, y, width, _ = ds.window_of(g.text(), "settings")
    g.click(x + width - 60, y + 276)  # System
    g.quiet()
    g.tap("down")
    g.tap("ret")
    g.expect(r"^OK_PREFS local=.* \+0000$", "Settings on UTC")
    g.quiet()
    g.tap("tab")  # the search field
    g.tap("down")  # the list
    g.tap("down")  # Beijing
    g.tap("ret")  # administrator password
    g.quiet()
    for key, shift in ds.key_strokes(gate.PASSWORD):
        g.tap(key, "shift" if shift else None, ("OK_PREFS password-frame=", 1))
    g.tap("ret")
    g.expect(r"^OK_PREFS control=changed$", "zone saved through admind")
    g.expect(r"^OK_PREFS local=.* \+0800$", "the running Settings clock changed")
    day.clock(g, timedelta(hours=8))
    day.closed(g, "OK_PREFS")
    day.show(g, "terminal")
    day.output(g, "date +%z", r"^\+0800$", "new process reads the saved zone")
    day.output(g, "TZ=UTC0 date +%z", r"^\+0000$", "an explicit zone still wins")


def removable(g, directory):
    stick = directory / "stick.img"
    media.make_stick(stick, "PORTABLE", {"hello.txt": b"mounted from Disks\n"})
    gate.launch(g, "disks")
    g.until_tasks(lambda tasks: ("org.obfuscationos.disks", 1) in tasks, "Disks in front")
    g.expect(r"^OK_DISKS rows=\d+ selected=0 ", "inventory before hotplug")
    g.plug("first", stick)
    g.quiet()
    day.show(g, "disks")
    g.expect(r"^OK_DISKS rows=[3-9] selected=", "new disk and partition")
    g.tap("end")
    g.expect(r"^OK_DISKS .*removable=1 part=1 fs=1 mounted=0", "removable FAT32 partition selected")
    for action in (1, 2):
        day.show(g, "disks")
        x, y, _, _ = ds.window_of(g.text(), "disks")
        g.click(x + 250, y + 212)
        g.expect(rf"^OK_DISKS action={action} result=0$", "mount" if action == 1 else "unmount")
        g.expect_since(f"OK_DISKS action={action} result=0",
                       rf"^OK_DISKS .*removable=1 part=1 fs=1 mounted={2 - action}$", "inventory refreshed")
        if action == 1:
            day.show(g, "terminal")
            day.output(g, "cat /media/*/hello.txt", "^mounted from Disks$", "file on the mounted disk")
    original = r"^OK_DISKS rows=1 selected=0 "
    before = g.count(original)
    g.pull("first")
    g.expect(original, "inventory after removal", before + 1)


def language(g):
    gate.settings(g)
    gate.log_out(g)
    g.tap("tab", "shift")
    for key, index, locale in (("up", 0, 0), ("down", 1, 1)):
        g.tap(key)
        g.expect_since("OK_GREETER frame=", rf"user={index} users=2 .*locale={locale} style=0",
                       "selection changes language")
    g.tap("ret")
    g.quiet()
    gate.shut_down(g)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("qemu", "kernel", "rootfs", "reference", "out"):
        parser.add_argument("--" + field, type=Path, required=True)
    parser.add_argument("--full", action="store_true", help="first attempt enrollment with zero blocks free")
    parser.add_argument("--timeout", type=float, default=1200)
    parser.add_argument("--checks", nargs="+", choices=("repeat", "logs", "zone", "disks", "language"),
                        default=["repeat", "logs", "zone", "disks", "language"])
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        disk = Path(tmp) / "root.img"
        shutil.copyfile(args.rootfs, disk)
        ds.enable_reports(disk)
        if args.full:
            full_disk(args, disk, out)
        g = Guest(args, disk, out)
        try:
            gate.account(g)
            gate.desktop(g, 1)
            if "repeat" in args.checks:
                repeated_save(g)
            elif set(args.checks) & {"zone", "disks"}:
                day.started(g, "terminal", "OK_TERM")
            if "logs" in args.checks:
                logs(g)
            if "zone" in args.checks:
                zone(g)
            if "disks" in args.checks:
                removable(g, Path(tmp))
            if "language" in args.checks:
                language(g)
            else:
                gate.power_off(g)
        except BaseException:
            if g.process.poll() is None:
                g.screendump("failure")
            raise
        finally:
            g.stop()
        day.clean(disk, out, "daily")
        if "language" in args.checks:
            for name in ("login-1000", "login-last"):
                if day.on_disk(disk, "/etc/okgui/" + name) != b"zh":
                    raise RuntimeError(f"bad public language hint {name}")
    print("PASS x86_64", *args.checks)


if __name__ == "__main__":
    main()
