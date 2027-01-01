#!/usr/bin/env python3
"""The novice's day with the desktop image, from a cold boot (scope=hardware:
QEMU emulated devices; docs/RUNNING_THE_DESKTOP.md).

The disk is a copy of `rootfs-product` or `rootfs-desktop` with reports enabled. The machine is
the launcher's (scripts/qemu_desktop.py) with QMP and a test network;
only the programs of the image run. The network is the scripted peer
of tools/net_services_peer.py: DHCP, DNS, SNTP and an HTTP file server.

First boot
  account    the first account in the greeter, which logs it in; the
             administrator, root, is made with the same password
  network    the panel shows the network up and the machine's clock (QEMU's
             RTC runs --clock-offset ahead of the host)
  screenshot  the chooser against its reference, then a native PNG in Files and on disk
  administrator  `admin` in the terminal: a wrong password, then the right one;
             the command's exit status; a root shell; a client that is ended
             restores its terminal and takes its command along
  packages    launch Package Manager and compare its catalogue with the reference
  calculator  evaluate a decimal expression and check its window against the reference
  password   Settings changes the first user's password, passwd changes it
             again. The old password must fail at unlock
  fetch      in the terminal, a file from the HTTP server by name; a word of
             the terminal's output is copied
  chinese    in the editor, a sentence typed in pinyin, then the paste; saved,
             closed, opened again from the launcher
  viewer     open the sample, rotate it, check actual size and fit against the hosted renderer
  runaway    the task manager finds a busy loop and ends it
  fault      Files shows a new file from Terminal, stops on SIGSEGV and reopens from its notice
  lock       the lock screen follows the user's language, names and wallpaper.
             While locked, a program of the session that starts and maps a
             window is offered no clipboard and the greeter pastes nothing; a
             wrong password, then the right one; the clipboard is back
  accounts   a second, ordinary account, made on the serial console, which has
             a login of its own after an administrator reset
  ordinary   that account logs in after a log out. It cannot signal the
             administrator's program from a shell nor in the task manager, nor
             read the seat's input or display, nor the first user's files
  shut down  the first account logs in again and shuts down from the panel;
             QEMU exits by itself and e2fsck finds the root clean
Second boot, same disk
  document   after the login the editor shows the document; shut down, e2fsck

On the host debugfs reads the document and the fetched file. The pointer
is the same tablet as in the launcher. Every frame
of the greeter, desktop, calculator and editor is drawn again by the hosted
reference and compared by digest. The calculator and editor windows and
login screens are also checked pixel by pixel in a screendump. The candidate window is only pictured here
(scripts/test_input_method.py compares it). No password may appear on
the serial console.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timedelta, timezone
import json
import os
from pathlib import Path
import re
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import traceback

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import desktop_session as ds
import desktop_shell as shell
import test_desktop_apps as apps
import test_desktop_shell as gate
from net_services_peer import ServicesPeer  # noqa: E402
from qemu_desktop import SIZES, check_desktop_smp, desktop_command
from test_tablet_input import axis_value

USER, PASSWORD, WRONG = gate.USER, gate.PASSWORD, gate.WRONG
INTERMEDIATE, CHANGED, RESET = "Reed-8 red", "Lake-5 mud", "Rock-2 air"
ORDINARY, ORDINARY_PASSWORD = "bob", "Plain-4 tea"
USERS = [gate.ADMINISTRATOR, USER, ORDINARY]  # as the login screen lists them
SENTENCE = "我爱北京天安门"
WORD = "clip42"
DOCUMENT = f"{SENTENCE}\n{WORD}\n"
URL = "http://files.example.test/payload.bin"
DEFAULT_SIZE = "1024x768"
SYNC_CLOCK = ("loongarch64", "ppc")
LOG_GENERATIONS = 8
# Never before a line of the kernel: it may stand inside a program's line.
MARKED = re.compile(rb"\n(?=OK_(?:TERM|WINDOW_COMPOSITOR) )")


class Guest(gate.Guest):
    """The desktop's machine on the scripted network."""

    def __init__(self, args, disk: Path, qmp_path: Path, out: Path, label: str):
        self.peer, self.wire, self.frames = ServicesPeer(seed=0x574F524B), None, bytearray()
        self.offset = timedelta(minutes=args.clock_offset)
        self.converted, self.converted_to = "", 0
        super().__init__(args, disk, qmp_path, out, label)

    def use_tablet(self) -> None:
        # QEMU sends buttons to the first pointer. Some boards also have a mouse.
        tablet = "QEMU Virtio Tablet"
        mice = self.qmp.command("query-mice")
        if mice and mice[-1]["name"] == tablet:
            return
        for mouse in mice:
            if mouse["name"] == tablet:
                self.qmp.command("human-monitor-command", **{"command-line": f"mouse_set {mouse['index']}"})
                if self.qmp.command("query-mice")[-1]["name"] == tablet:
                    return
        raise RuntimeError("QEMU did not take the tablet")

    def machine(self, args, disk: Path, qmp_path: Path) -> tuple[list[str], tuple[int, ...]]:
        self.wire, backend = socket.socketpair()
        self.wire.setblocking(False)
        self.backend = backend  # open until QEMU has it
        size = tuple(int(value) for value in args.size.split("x"))
        command = desktop_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, size=size,
                                  network=f"socket,fd={backend.fileno()}", restart=True, memory=args.memory,
                                  cpus=args.smp)
        base = datetime.now(timezone.utc) + self.offset
        return [*command, "-rtc", f"base={base:%Y-%m-%dT%H:%M:%S}",
                "-qmp", f"unix:{qmp_path},server=on,wait=off"], (backend.fileno(),)

    def pump(self, timeout: float) -> None:
        self.backend.close()
        until = time.monotonic() + timeout
        while True:
            left = max(0.0, until - time.monotonic())
            readable, _, _ = select.select([self.process.stdout, self.wire], [], [], min(left, 0.05))
            self.network(self.wire in readable)
            if self.process.stdout in readable:
                return super().pump(0)
            if not left:
                return

    def network(self, readable: bool) -> None:
        replies, now = [], time.monotonic()
        if readable:
            try:
                self.frames += self.wire.recv(1 << 18)
            except (BlockingIOError, ConnectionResetError):
                pass
        while len(self.frames) >= 4 and len(self.frames) >= 4 + (size := struct.unpack("!I", self.frames[:4])[0]):
            frame = bytes(self.frames[4:4 + size])
            del self.frames[:4 + size]
            replies += self.peer.receive(frame, now)
        for reply in replies + self.peer.tick(now):
            try:
                self.wire.sendall(struct.pack("!I", len(reply)) + reply)
            except OSError:
                return  # QEMU is gone: the serial console says so

    def view(self) -> str:
        """The whole boot; only what is new is converted again."""
        cuts = [match.end() for match in MARKED.finditer(self.serial, self.converted_to)
                if b"OK_NATIVE scope=" not in self.serial[max(0, match.start() - 120):match.start()]]
        if cuts and cuts[-1] - self.converted_to > 1 << 15:
            self.converted += apps.client_view(bytes(self.serial[self.converted_to:cuts[-1]])).decode(
                errors="replace").replace("\r", "")
            self.converted_to = cuts[-1]
        return self.converted + apps.client_view(bytes(self.serial[self.converted_to:])).decode(
            errors="replace").replace("\r", "")

    def move(self, x: int, y: int) -> None:
        self.use_tablet()
        self.qmp.command("input-send-event", device="gpu0", events=[
            {"type": "abs", "data": {"axis": axis, "value": axis_value(pixel, extent)}}
            for axis, pixel, extent in zip("xy", (x, y), self.mode)])
        self.pointer_at = (x, y)

    def park(self) -> None:
        """Off every window, and off the panel: its task buttons open a preview."""
        self.move(2, self.mode[1] - 3)

    def since(self, marker: str) -> str:
        """From the last report of `marker`: the newest instance of a program."""
        text = self.text()
        return text[max(0, text.rfind(marker)):]

    def expect_since(self, marker: str, pattern: str, what: str) -> re.Match:
        found: list[re.Match] = []

        def seen() -> bool:
            found[:] = re.finditer(pattern, self.since(marker), re.M)
            return bool(found)
        self.until(seen, what)
        print(f"  {what}", flush=True)
        return found[-1]

    def picture(self, name: str) -> Path:
        self.quiet()
        dump = self.screendump(name)
        shell.write_png(dump, self.out / f"{name}.png")
        return dump

    def console(self, line: str) -> None:
        self.process.stdin.write(line.encode() + b"\n")
        self.process.stdin.flush()

    def powered_off(self) -> None:
        gate.power_off(self)
        self.wire.close()


def started(g: Guest, name: str, marker: str) -> None:
    """A program from the launcher, with its window and the focus."""
    before = g.count(rf"^{marker} ready ")
    gate.launch(g, name)
    g.expect(rf"^{marker} ready ", f"{name} ready", before + 1)
    if marker == "OK_EDIT":
        g.expect(r"^OK_EDIT io=load ", "editor load", before + 1)
    g.until_tasks(lambda tasks: (f"org.obfuscationos.{name}", 1) in tasks, name)
    g.quiet()


def show(g: Guest, name: str) -> None:
    """An open window by its button in the panel, if it is not in front."""
    app = f"org.obfuscationos.{name}"
    if (app, 1) not in g.tasks():
        g.press_panel("task", [task for task, _ in g.tasks()].index(app))
        g.until_tasks(lambda tasks: (app, 1) in tasks, f"{name} in front")
    g.quiet()


def output(g: Guest, command: str | None, pattern: str, what: str) -> str:
    """A command in the newest terminal, or what runs there, until a row matches."""
    if command is not None:
        g.type(command + "\n", "terminal")

    def row() -> str | None:
        rows = ds.terminal_script(g.since("OK_TERM ready"))[1]["screen"].values()
        return next((r["text"] for r in rows if re.search(pattern, r["text"])), None)
    g.until(lambda: row() is not None, what)
    print(f"  {what}", flush=True)
    return row()


def closed(g: Guest, marker: str) -> None:
    before, open_windows = g.count(rf"^{marker} exit=0"), len(g.tasks())
    g.tap("q", "ctrl")
    g.expect(rf"^{marker} exit=0", f"{marker} closed", before + 1)
    g.until_tasks(lambda tasks: len(tasks) == open_windows - 1, "one window less")


def network(g: Guest) -> dict:
    g.expect(r"^netd: configured eth0 (?:dhcp|static) \S+ .* applied", "the network configured")
    lease = g.expect(r"^netd: configured eth0 (\w+) (\S+)", "its address")
    g.expect(r"^OK_DESKTOP frame=\d+ surface=panel .* net=2 ", "the network up in the panel")
    g.picture("desktop")
    return {"method": lease.group(1), "address": lease.group(2)}


def clock(g: Guest, offset: timedelta) -> str:
    """The panel's clock against the machine's, to two minutes."""
    def shown() -> datetime | None:
        now = datetime.now(timezone.utc) + offset
        fields = re.search(r" time=(\d+)-(\d+)-(\d+)-(\d+)-(\d+) ", g.state())
        month, day, weekday, hour, minute = map(int, fields.groups())
        moment = datetime(now.year, month + 1, day, hour, minute, tzinfo=timezone.utc)
        if moment - now > timedelta(days=300):
            moment = moment.replace(year=now.year - 1)
        good = abs(moment - now) <= timedelta(minutes=2) and weekday == moment.isoweekday() % 7
        return moment if good else None
    limit = time.monotonic() + 90
    while shown() is None:
        if time.monotonic() > limit:
            raise RuntimeError(f"the panel's clock is wrong: {g.state()[:80]}, "
                               f"the machine's {datetime.now(timezone.utc) + offset:%m-%d %H:%M}")
        g.pump(0.5)
    print("  the panel's clock agrees with the machine's", flush=True)
    return f"{shown():%m-%d %H:%M}"


def fetch(g: Guest) -> dict:
    started(g, "terminal", "OK_TERM")
    result = {}
    if g.args.arch in SYNC_CLOCK:
        g.type("admin sntp\n", "terminal")
        admin_password(g, 1, PASSWORD)
        output(g, None, r"^sntp: clock set to \d+", "the clock set from the network")
        result["clock"] = clock(g, timedelta(0))
    line = output(g, f"fetch -o payload.bin {URL}", r"^fetch: HTTP 200 OK, 49152 bytes", "the file fetched")
    output(g, "echo clip$((6*7))", rf"^{WORD}$", "a word to copy")
    g.quiet()
    summary = ds.terminal_script(g.since("OK_TERM ready"))[1]
    row = next(r for r, t in summary["screen"].items() if t["text"].strip() == WORD)
    window = ds.window_of(g.text(), "terminal")
    x, y = ds.cell_point(summary, row, 0)
    g.click(window[0] + x, window[1] + y)
    for down in (True, False):  # the second click of a double click
        g.qmp.command("input-send-event", device="gpu0",
                      events=[{"type": "btn", "data": {"down": down, "button": "left"}}])
    g.expect_since("OK_TERM ready", r"^OK_TERM frame=.* select=(?!- )", "the word selected")
    for name, down in (("ctrl", True), ("shift", True), ("c", True), ("c", False), ("shift", False), ("ctrl", False)):
        g.key(name, down)
    g.expect(rf"^OK_TERM copy bytes={len(WORD)} fnv=0x\w+ result=0$", "the word copied")
    g.picture("terminal")
    return result | {"fetch": line}


def spoken(g: Guest) -> bytes:
    """What the newest terminal's programs wrote."""
    return bytes.fromhex("".join(found.group(2) for found in ds.TERM_PTY.finditer(g.since("OK_TERM ready"))))


def admin_password(g: Guest, prompt: int, password: str) -> None:
    g.until(lambda: spoken(g).count(b"Administrator's password: ") >= prompt, "the prompt for the administrator's password")
    g.type(password + "\n", "terminal")


def administrator(g: Guest) -> dict:
    started(g, "terminal", "OK_TERM")
    output(g, "cat /etc/accounts.db; echo own=$?", r"^own=[1-9]", "the account store refused")
    g.type("admin sh -c 'id -u; exit 7'; echo status=$?\n", "terminal")
    admin_password(g, 1, WRONG)
    g.until(lambda: b"Wrong password." in spoken(g), "the wrong password refused")
    admin_password(g, 2, PASSWORD)
    output(g, None, r"^status=7$", "the command's status")
    if not re.search(rb"\n0\r\nstatus=7", spoken(g)):
        raise RuntimeError(f"the command did not run as the administrator: {spoken(g)[-300:]}")
    g.type("admin\n", "terminal")
    admin_password(g, 3, PASSWORD)
    g.until(lambda: re.search(rb"# $", spoken(g)) is not None, "the administrator's shell")
    output(g, "echo $USER-$(id -u)-$HOME", r"^root-0-/root$", "its account")
    output(g, "exit 3", r"\$ *$", "its exit")
    output(g, "echo left=$?", r"^left=3$", "the shell left")
    g.type("(until [ -s /tmp/up ]; do sleep 1; done; kill $(pidof admin)) & "
           "admin sh -c 'echo $$ >/tmp/up; exec sleep 66666'; echo ended=$?\n", "terminal")
    admin_password(g, 4, PASSWORD)
    g.expect(r"^OK_ADMIN event=ended uid=1000 by=client", "the end of the abandoned command")
    output(g, None, r"^ended=143$", "the client's own end, in a terminal that is as before")
    output(g, "[ -d /proc/$(cat /tmp/up) ]; echo there=$?", r"^there=1$", "nothing of it left")
    g.picture("administrator")
    g.type("exit\n", "terminal")
    g.until_tasks(lambda tasks: not tasks, "the terminal gone")
    return {"prompts": spoken(g).count(b"Administrator's password: ")}


def terminal_change(g: Guest, new: str, current: str | None = None) -> None:
    """Only type into a hidden prompt, never a shell command."""
    prompts = [(b"New password: ", new), (b"Repeat new password: ", new)]
    before = spoken(g)
    if current is not None:
        prompts.insert(0, (b"Current password: ", current))
        g.type("passwd; echo changed=$?\n", "terminal")
    else:
        g.type(f"admin passwd {ORDINARY}; echo changed=$?\n", "terminal")
        admin_password(g, before.count(b"Administrator's password: ") + 1, PASSWORD)
    for prompt, answer in prompts:
        g.until(lambda: prompt in spoken(g)[len(before):], "a password prompt")
        g.type(answer + "\n", "terminal")
    output(g, None, r"^changed=0$", "password saved")


def password(g: Guest) -> None:
    started(g, "settings", "OK_PREFS")
    g.tap("tab", "shift")
    g.tap("ret", delivered=("OK_PREFS password-frame=", 1))
    for value in (PASSWORD, INTERMEDIATE, INTERMEDIATE):
        for qcode, shift in ds.key_strokes(value + "\n"):
            g.tap(qcode, "shift" if shift else None, ("OK_PREFS password-frame=", 1))
    g.expect(r"^OK_PREFS password=changed$", "password saved from Settings")
    if re.search(r"^OK_PREFS ev=.* key=", g.since("OK_PREFS ready").split("digest=-", 1)[-1], re.M):
        raise RuntimeError("Settings reported password keys")
    closed(g, "OK_PREFS")
    started(g, "terminal", "OK_TERM")
    terminal_change(g, CHANGED, INTERMEDIATE)
    g.type("exit\n", "terminal")
    g.until_tasks(lambda tasks: not tasks, "the terminal gone")


def reset_password(g: Guest) -> None:
    show(g, "terminal")
    terminal_change(g, RESET)


def compose(g: Guest, text: str) -> None:
    """Typed into a composition: each key changes the text the editor shows."""
    for qcode, _ in ds.key_strokes(text):
        g.tap(qcode, None, ("OK_EDIT ev=", 1))


def window_picture(g: Guest, name: str, program: str) -> tuple[str, Path]:
    """What the newest `program` reported and a picture of the same frame: one
    drawn while the screen was read (a new window's first frame with the focus,
    on a slow host) is another try."""
    for _ in range(10):
        g.quiet()
        report = g.since(f"{program} ready")
        dump = g.picture(name)
        if g.since(f"{program} ready").count(f"{program} frame=") == report.count(f"{program} frame="):
            return report, dump
    raise RuntimeError(f"{name}: {program} never stopped drawing")


def screenshot(g: Guest) -> dict:
    """Compare the chooser, then save the whole native desktop and reveal the file."""
    started(g, "screenshot", "OK_SHOT")
    g.park()
    report, dump = window_picture(g, "screenshot", "OK_SHOT")
    script, _ = ds.app_script(report, "OK_SHOT")
    replay = ds.run_reference(g.reference / "stage/bin/reference", g.tools()["fonts"], script, g.out, "chooser")
    if replay["status"] or replay["mismatched"] or not replay["frames"]:
        raise RuntimeError(f"chooser reference replay failed: {replay['output'][-800:]}")
    x, y, _, _ = ds.window_of(g.text(), "screenshot")
    if ds.compare_window(shell.read_ppm(dump), shell.read_ppm(replay["ppm"]), x, y):
        raise RuntimeError("the screenshot chooser differs from the reference")
    if not g.native():
        closed(g, "OK_SHOT")
        return {"frames": replay["frames"]}
    g.tap("ret")
    saved = g.expect_since("OK_SHOT ready", r"^OK_SHOT saved=(\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d(?:-\d+)?\.png) "
                           r"width=(\d+) height=(\d+) copied=([01])$", "the whole screen saved")
    if tuple(map(int, saved.group(2, 3))) != tuple(g.mode):
        raise RuntimeError("the PNG dimensions differ from the screen mode")
    g.expect_since("OK_SHOT ready", r"^OK_SHOT notice", "the saved name on screen")
    g.until_tasks(lambda tasks: ("org.obfuscationos.screenshot", 1) in tasks, "the focused save notice")
    g.tap("ret")
    name = saved[1]
    g.expect_since("OK_SHOT ready", rf"^OK_FILES io=list .* result=0 .*data=.*{name.encode().hex()}",
                   "the new PNG in Pictures")
    g.until_tasks(lambda tasks: tasks == [("org.obfuscationos.files", 1)], "Files in front")
    closed(g, "OK_FILES")
    return {"frames": replay["frames"], "picture": name, "copied": int(saved[4])}


def packages(g: Guest) -> dict:
    started(g, "pkg", "OK_PACKAGES")
    g.expect_since("OK_PACKAGES ready", r"^OK_PACKAGES frame=.* browse=1 ", "the package list")
    g.park()
    report, dump = window_picture(g, "packages", "OK_PACKAGES")
    script, _ = ds.app_script(report, "OK_PACKAGES")
    replay = ds.run_reference(g.reference / "stage/bin/reference", g.tools()["fonts"], script, g.out, "packages")
    if replay["status"] or replay["mismatched"] or not replay["frames"]:
        raise RuntimeError(f"package manager replay failed: {replay['output'][-800:]}")
    x, y, _, _ = ds.window_of(g.text(), "pkg")
    if ds.compare_window(shell.read_ppm(dump), shell.read_ppm(replay["ppm"]), x, y):
        raise RuntimeError("package manager differs from the reference")
    closed(g, "OK_PACKAGES")
    return {"frames": replay["frames"]}


def calculator(g: Guest) -> dict:
    started(g, "calc", "OK_CALC")
    for key, shift in ds.key_strokes("0.1+0.2\n"):
        g.tap(key, "shift" if shift else None, ("OK_CALC ev=", 4 if shift else 2))
    g.expect_since("OK_CALC ready", r"^OK_CALC frame=\d+ events=\d+ result=0\.3 error=0 base=0 history=1 ",
                   "the sum of 0.1 and 0.2")
    g.park()
    report, dump = window_picture(g, "calculator", "OK_CALC")
    script, summary = ds.app_script(report, "OK_CALC")
    replay = ds.run_reference(g.reference / "stage/bin/reference", g.tools()["fonts"], script, g.out, "calculator")
    if replay["status"] or replay["mismatched"] or not replay["frames"]:
        raise RuntimeError(f"calculator replay: {replay['output'][-800:]}")
    x, y, _, _ = ds.window_of(g.text(), "calc")
    differing = ds.compare_window(shell.read_ppm(dump), shell.read_ppm(replay["ppm"]), x, y)
    if differing:
        raise RuntimeError(f"calculator differs from the reference in {differing} pixels")
    closed(g, "OK_CALC")
    return {"frames": replay["frames"], "last": summary["frames"][-1]}


def editor_window(g: Guest, name: str) -> dict:
    """The newest editor's frames again on the host, and its window's pixels."""
    g.park()
    report, dump = window_picture(g, name, "OK_EDIT")
    script, summary = ds.editor_script(report)
    replay = ds.run_reference(g.reference / "stage/bin/reference", g.tools()["fonts"], script, g.out, name)
    if replay["status"] or replay["mismatched"] or not replay["frames"]:
        raise RuntimeError(f"{name}: reference replay: {replay['output'][-800:]}")
    x, y, _, _ = ds.window_of(g.text(), "editor")
    differing = ds.compare_window(shell.read_ppm(dump), shell.read_ppm(replay["ppm"]), x, y)
    if differing:
        raise RuntimeError(f"{name}: the window differs from the reference in {differing} pixels")
    return {"frames": replay["frames"], "last": summary["frames"][-1]}


def opened(g: Guest, name: str) -> dict:
    """The editor from the launcher shows the document as it was saved."""
    started(g, "editor", "OK_EDIT")
    g.until(lambda: re.search(rf"OK_EDIT io=load .* data={DOCUMENT.encode().hex()}\n", g.text()[g.loaded:]) is not None,
            "the document loaded")
    return editor_window(g, name)


def chinese(g: Guest) -> dict:
    started(g, "editor", "OK_EDIT")
    g.tap("spc", "ctrl", ("OK_EDIT ev=", 2))  # Control; the space is the engine's
    g.expect(r"^OK_IME mode=chinese$", "the input method in Chinese")
    g.expect(rf"^OK_DESKTOP frame=\d+ surface=panel .* im={'中'.encode().hex()} ", "中 in the panel")
    compose(g, "woaibeijingtiananmen")
    g.picture("candidates")
    compose(g, " ")
    g.expect(rf"^OK_EDIT ev=\d+ text .* commit={SENTENCE.encode().hex()} ", "the sentence committed")
    g.type("\n", "editor")
    g.tap("v", "ctrl", ("OK_EDIT ev=", 4))
    g.expect(rf"^OK_EDIT ev=\d+ paste={WORD.encode().hex()} ", "the copied word pasted")
    g.type("\n", "editor")
    g.tap("s", "ctrl", ("OK_EDIT ev=", 4))
    g.expect(rf"^OK_EDIT io=save path=\w+ result=0 bytes={len(DOCUMENT.encode())} ", "saved")
    g.tap("spc", "ctrl", ("OK_EDIT ev=", 2))  # Control; the space is the engine's
    g.expect_since("OK_IME mode=chinese", r"^OK_IME mode=english$", "the input method in English")
    editor_window(g, "editor")
    closed(g, "OK_EDIT")
    g.loaded = len(g.text())
    return opened(g, "reopened")


def picture_viewer(g: Guest) -> dict:
    started(g, "viewer", "OK_VIEWER")
    g.expect_since("OK_VIEWER ready", r"^OK_VIEWER frame=.* image=16x12 turns=0 ", "the ridge picture")
    g.tap("r")
    g.expect_since("OK_VIEWER ready", r"^OK_VIEWER frame=.* turns=1 ", "a quarter turn")
    g.tap("1")
    g.expect_since("OK_VIEWER ready", r"^OK_VIEWER frame=.* turns=1 zoom=65536 ", "actual size")
    g.tap("f")
    g.expect_since("OK_VIEWER ready", r"^OK_VIEWER frame=.* turns=1 zoom=([1-9]\d{5,}) ", "fit to window")
    g.park()
    report, dump = window_picture(g, "viewer", "OK_VIEWER")
    script, summary = ds.viewer_script(report, (ROOT / "apps/gui/samples/ridge.ppm").read_bytes())
    replay = ds.run_reference(g.reference / "stage/bin/reference", g.tools()["fonts"], script, g.out, "viewer")
    if replay["status"] or replay["mismatched"] or not replay["frames"]:
        raise RuntimeError(f"viewer replay failed: {replay['output'][-800:]}")
    x, y, _, _ = ds.window_of(g.text(), "viewer")
    if ds.compare_window(shell.read_ppm(dump), shell.read_ppm(replay["ppm"]), x, y):
        raise RuntimeError("picture viewer differs from its reference")
    closed(g, "OK_VIEWER")
    return {"frames": replay["frames"], "last": summary["frames"][-1]}


def tasks_state(g: Guest) -> dict:
    found = re.findall(r"OK_TASKS frame=\d+ events=(\d+) tasks=(\d+) shown=(\d+) selected=(\d+) step=(\d+) ",
                       g.since("OK_TASKS ready"))
    return dict(zip(("events", "tasks", "shown", "selected", "step"), map(int, found[-1])))


def tasks_tap(g: Guest, name: str, modifier: str | None = None) -> None:
    """A key, and a frame that shows it."""
    g.tap(name, modifier, ("OK_TASKS ev=", 4 if modifier else 2))
    last = int(re.findall(r"OK_TASKS ev=(\d+) ", g.text())[-1])
    g.until(lambda: ds.caught_up(g.since("OK_TASKS ready"), "OK_TASKS", tasks_state(g)["events"], last), "a frame showing the key")


def samples(g: Guest) -> list[dict]:
    from test_desktop_clipboard import samples as parsed
    return parsed(g.since("OK_TASKS ready"))


def choose(g: Guest, pid: int) -> None:
    """The process by its number in the search field. The rows are sorted by
    load: a sample on the way down can move it above the selection, and then
    the way down starts again."""
    tasks_tap(g, "f", "ctrl")
    tasks_tap(g, "a", "ctrl")
    for qcode, _ in ds.key_strokes(str(pid)):
        tasks_tap(g, qcode)
    tasks_tap(g, "down")
    for _ in range(4):
        tasks_tap(g, "home")
        for _ in range(tasks_state(g)["shown"]):
            if tasks_state(g)["selected"] == pid:
                return
            tasks_tap(g, "down")
    raise RuntimeError(f"process {pid} cannot be selected: {tasks_state(g)}")


def runaway(g: Guest) -> dict:
    g.use_tablet()
    show(g, "terminal")
    output(g, "while :; do :; done &", r"\$ *$", "a busy loop in the background")
    started(g, "tasks", "OK_TASKS")
    # The first samples still have the task manager's own start in them, and on
    # a slow machine it takes its whole share beside the loop.
    seen, limit = 2, time.monotonic() + 60
    while True:
        g.until(lambda: len(samples(g)) > seen, "a sample")
        first, last = samples(g)[-2:]
        spent = {pid: row["ticks"] - first["rows"].get(pid, row)["ticks"] for pid, row in last["rows"].items()}
        pid = max((pid for pid in spent if last["rows"][pid]["name"] != "wltasks"), key=spent.get)
        if (last["rows"][pid]["name"], last["rows"][pid]["uid"]) == ("sh", 1000):
            break
        if time.monotonic() > limit:
            raise RuntimeError(f"the busiest process is not the loop: {spent} {last['rows']}")
        seen = len(samples(g))
    choose(g, pid)
    tasks_tap(g, "delete")
    g.until(lambda: tasks_state(g)["step"] == 1, "the question")
    g.picture("tasks")
    tasks_tap(g, "tab", "shift")
    g.tap("ret")
    g.expect_since("OK_TASKS ready", rf"^OK_TASKS io=kill pid={pid} signal=15 result=0$", "the loop told to end")

    def gone() -> bool:
        row = samples(g)[-1]["rows"].get(pid)
        return row is None or row["state"] == "Z"
    g.until(gone, "the loop gone")
    print("  the loop gone", flush=True)
    closed(g, "OK_TASKS")
    return {"pid": pid, "ticks": spent[pid]}


def fault(g: Guest) -> None:
    started(g, "files", "OK_FILES")
    title = g.expect(r"^OK_FILES ready .* title=([0-9a-f]+)$", "the Files display name")[1]
    g.expect_since("OK_FILES ready", r"^OK_FILES io=list .* result=0 ", "the home directory")
    show(g, "terminal")
    g.type("echo live > watch.txt\n", "terminal")
    g.expect_since("OK_FILES ready", rf"^OK_FILES io=list .* result=0 .*data=.*{b'f 5 watch.txt'.hex()}",
                   "the terminal's new file in Files without input")
    g.expect_since("OK_FILES io=list", r"^OK_FILES frame=.* entries=[1-9]", "the refreshed Files window")
    g.type("kill -11 $(pidof wlfiles)\n", "terminal")
    g.until_tasks(lambda rows: all(app != "org.obfuscationos.files" for app, _ in rows), "Files gone")
    g.expect_since("OK_FILES ready", rf"^OK_DESKTOP frame=\d+ surface=notice .* title={title} body=[0-9a-f]+ fault=1 pressed=0$",
                   "the fault notice names Files")
    x, y = g.popup_at("notice")
    g.screen("files-fault", {"notice": (x, y)}, [])
    before = g.count(r"^OK_FILES ready ")
    g.click(x + 220, y + 79)
    g.expect(r"^OK_FILES ready ", "Files opened again", before + 1)
    g.until_tasks(lambda rows: ("org.obfuscationos.files", 1) in rows, "Files in front")
    g.quiet()
    closed(g, "OK_FILES")
    g.quiet()
    if " fault=1 " in g.since("OK_FILES ready"):
        raise RuntimeError("a normal close produced a fault notice")


def lock(g: Guest) -> dict:
    """The clipboard still holds the word."""
    gate.settings(g)
    show(g, "terminal")
    output(g, "(sleep 45; wledit late.txt) &", r"\$ *$", "an editor that starts later")
    editors, menus = g.count(r"^OK_EDIT ready "), g.count(r"^OK_DESKTOP frame=1 surface=power ")
    g.press_panel("power")
    g.expect(r"^OK_DESKTOP frame=1 surface=power ", "the power menu", menus + 1)
    g.quiet()
    g.tap("ret")
    if not g.native():
        g.expect(r"^OK_COMPOSITOR selection=withheld$", "the clipboard withheld")
    g.expect(r"mode=lock message=none .* locale=1 style=1 wallpaper=1 ", "the user's lock screen")
    if g.count(r"^OK_EDIT ready ") != editors:
        raise RuntimeError("the later editor started before the lock; this host is too slow for its delay")
    g.tap("v", "ctrl")
    g.quiet()
    g.screen("lock", {"greeter": (0, 0)}, ["users -", f"lock {USER}", "dots 0 0"])
    if g.native():
        # The compositor shows nothing of it; the editor's own report went to its terminal.
        g.until(lambda: b"OK_EDIT ready " in bytes.fromhex("".join(
            found.group(2) for found in ds.TERM_PTY.finditer(g.since("OK_TERM ready")))), "a window of the locked session")
        if re.search(r"^OK_WINDOW_COMPOSITOR frame=\d+ desktop=(?!1 )", g.since("mode=lock message=none "), re.M):
            raise RuntimeError("a picture of the locked session's desktop")
    else:
        g.expect(r"^OK_COMPOSITOR toplevel=mapped .* app_id=org\.obfuscationos\.editor ", "a window of the locked session",
                 editors + 1)
    g.secret(PASSWORD)
    g.tap("ret")
    g.expect(r"mode=lock message=denied", "the previous password refused")
    if g.count(g.unlocked()):
        raise RuntimeError("a wrong password unlocked the session")
    g.quiet()
    if not g.native():
        locked = g.since("OK_COMPOSITOR selection=withheld")
        spoken = re.findall(r"^OK_COMPOSITOR selection=(?!withheld).*", locked, re.M)
        if spoken:
            raise RuntimeError(f"the clipboard moved while the session was locked: {spoken}")
    g.secret(CHANGED)
    g.tap("ret")
    g.expect(g.unlocked(), "the unlock")
    if not g.native():
        g.expect_since("OK_COMPOSITOR selection=available", r"^OK_COMPOSITOR selection=offered pid=\d+ ",
                       "the clipboard offered again")
    g.quiet()
    show(g, "terminal")
    return {"late_window": True}


def ordinary_account(g: Guest) -> None:
    """On the serial console; it leaves an administrator's program behind."""
    at = 0  # Graphical enrolment should already have refreshed the serial login.

    def wait(pattern: str, what: str) -> None:
        nonlocal at
        g.until(lambda: re.search(pattern.encode(), bytes(g.serial[at:])) is not None, what)
        at += re.search(pattern.encode(), bytes(g.serial[at:])).end()
        print(f"  console: {what}", flush=True)
    wait(r"Login: ", "the automatic login prompt")
    for answer, pattern, what in ((":useradd", r"Login: ", "the administrator's name"),
                                  (gate.ADMINISTRATOR, r"Password: ", "the administrator's password"),
                                  (PASSWORD, r"New account name: ", "the new name"),
                                  (ORDINARY, r"New password: ", "a new password"),
                                  (ORDINARY_PASSWORD, r"Repeat new password: ", "again"),
                                  (ORDINARY_PASSWORD, r"oksh> ", "the account made, the console's shell")):
        g.console(answer)
        wait(pattern, what)
    g.console("sleep 77777 &")
    wait(r"oksh> ", "an administrator's program in the background")


def log_out(g: Guest, locale: int) -> None:
    login = rf"mode=login message=none .*users=3 .* locale={locale} style=0 wallpaper=0 "
    ended = r"^OK_SESSIOND event=ended id=\d+ leader=\d+ runtime="
    before, ends = g.count(login), g.count(ended)
    gate.power(g, 1, "log out", True)
    g.expect(ended, "the end of the session", ends + 1)
    g.expect(login, "the login screen", before + 1)


def log_in(g: Guest, name: str, password: str, session: int) -> None:
    g.quiet()
    if f" user={USERS.index(name)} users=3 " not in g.since("OK_GREETER frame="):
        g.tap("tab", "shift")
        g.quiet()
        g.tap("down" if name == ORDINARY else "up")
        g.tap("ret")  # to the password
        g.expect_since("OK_GREETER frame=", rf" user={USERS.index(name)} users=3 focus=1 ", f"{name} chosen")
        g.quiet()
    g.secret(password)
    g.tap("ret")
    gate.desktop(g, session)
    g.quiet()


def ordinary(g: Guest) -> dict:
    log_out(g, 1)
    g.screen("login", {"greeter": (0, 0)}, [f"users {','.join(USERS)}", "dots 0 0"])
    log_in(g, ORDINARY, RESET, 2)
    started(g, "terminal", "OK_TERM")
    output(g, "echo $USER-$(id -u)", rf"^{ORDINARY}-1001$", "the ordinary account's shell")
    tries = {"signal": "kill $(pidof sleep)", "input": "head -c1 /dev/input/event0", "display": "head -c1 /dev/display0",
             "files": f"cat /home/{USER}/notes.txt"}
    for number, (name, command) in enumerate(tries.items(), 1):
        output(g, f"{command}; echo {number}=$?", rf"{number}=[1-9]\d*$", f"refused: {name}")
    output(g, "pidof sleep; echo 5=$?", r"5=0$", "the administrator's program still runs")
    g.picture("refused")
    rows = [row["text"] for row in ds.terminal_script(g.since("OK_TERM ready"))[1]["screen"].values()]
    denied = sum(bool(re.search(r"[Pp]ermission denied|not permitted", row)) for row in rows)
    if denied != len(tries):
        raise RuntimeError(f"refused for another reason than the permission: {rows}")
    started(g, "tasks", "OK_TASKS")
    g.until(lambda: bool(samples(g)), "a sample")
    pid, row = next((pid, row) for pid, row in samples(g)[-1]["rows"].items() if row["name"] == "sleep")
    if row["may"] or row["uid"]:
        raise RuntimeError(f"the administrator's program in the ordinary user's list: {row}")
    choose(g, pid)
    tasks_tap(g, "delete")
    if tasks_state(g)["step"] or "io=kill" in g.since("OK_TASKS ready"):
        raise RuntimeError("the task manager offers to end another user's task")
    print("  the task manager refuses the administrator's program", flush=True)
    g.picture("tasks-refused")
    closed(g, "OK_TASKS")
    return {"tried": sorted(tries), "task": row}


def again(g: Guest) -> None:
    log_out(g, 0)
    log_in(g, USER, CHANGED, 3)
    g.powered_off()


def recovery(g: Guest) -> None:
    """The windows are the kernel's: they outlive the compositor, the shell and
    the input method, and each of the three is started again."""
    started(g, "terminal", "OK_TERM")
    before = ds.native_window(g.text(), "editor"), ds.native_window(g.text(), "terminal")
    for program, marker in (("window-compositor", "OK_WINDOW_COMPOSITOR ready "), ("pinyin", "OK_IME ready "),
                            ("wldesktop", "OK_DESKTOP ready ")):
        count = g.count("^" + marker)
        if program == "window-compositor":  # a service, and not this user's
            g.type(f"admin sh -c 'kill -9 $(pidof {program})'\n", "terminal")
            admin_password(g, 1, PASSWORD)
        else:
            g.type(f"kill -9 $(pidof {program})\n", "terminal")
        g.expect("^" + marker, f"{program} killed and started again", count + 1)
        g.quiet()
        if program == "wldesktop":
            g.expect_since(marker, r"^OK_DESKTOP frame=\d+ surface=panel .* tasks=2 .*", "both windows in the new panel")
        if (ds.native_window(g.text(), "editor"), ds.native_window(g.text(), "terminal")) != before:
            raise RuntimeError(f"the windows moved when {program} was started again")
    g.use_tablet()
    output(g, "echo still-$((6*7))", r"^still-42$", "the terminal still works")
    output(g, "sessionctl list", r"^SESSION id=\d+ .* seat=1 *$", "the session is listed as the seat's owner")
    # The shell took its terminal back from sessionctl. That ended the window's
    # text field, and it is asked for again 50 ms later.
    g.quiet()
    g.tap("spc", "ctrl")
    g.expect_since("OK_IME ready ", r"^OK_IME mode=chinese$", "the new input method answers")
    g.tap("spc", "ctrl")
    g.expect_since("OK_IME mode=chinese", r"^OK_IME mode=english$", "and again")
    g.picture("recovered")


def second_boot(g: Guest) -> dict:
    ready = g.expect(r"^OK_GREETER ready output=(\d+)x(\d+)", "the greeter")
    g.mode = (int(ready.group(1)), int(ready.group(2)))
    g.expect(r"mode=login message=none .*users=3 .* locale=1 style=0 wallpaper=0 ", "the login screen")
    g.use_tablet()
    log_in(g, USER, CHANGED, 1)
    g.loaded = 0
    result = opened(g, "second-boot")
    if g.native():
        recovery(g)
    g.powered_off()
    return result


def replays(g: Guest, name: str) -> dict:
    """Every frame of the greeter and the desktop."""
    text = g.text()
    terminal = bytes.fromhex("".join(match[2] for match in ds.TERM_PTY.finditer(text)))
    if re.search(r"^OK_TERM key=\d", text, re.M):
        raise RuntimeError("the terminal reported key codes")
    for secret in (PASSWORD, WRONG, ORDINARY_PASSWORD, INTERMEDIATE, CHANGED, RESET):
        if secret in text or secret.encode().hex() in text or secret.encode() in terminal:
            raise RuntimeError("a password is on the serial console")
    return shell.replay(g.tools(), shell.frames(text, None, g.mode), g.entries, g.out / f"{name}-replay.txt",
                        [f"users {','.join(USERS)}", f"lock {USER}"])


def clean(disk: Path, out: Path, name: str) -> None:
    fsck = subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True, text=True)
    (out / f"e2fsck-{name}.txt").write_text(fsck.stdout + fsck.stderr)
    if fsck.returncode:
        raise RuntimeError(f"e2fsck -fn exits with {fsck.returncode} after {name}")


def on_disk(disk: Path, path: str) -> bytes:
    return subprocess.run(["debugfs", "-R", f"cat {path}", str(disk)], capture_output=True).stdout


def first_session(step) -> None:
    step("account", gate.account)
    step("desktop", lambda g: gate.desktop(g, 1))
    step("network", network)
    step("screenshot", screenshot)
    step("packages", packages)
    step("clock", lambda g: {"shown": clock(g, g.offset)})
    for name, action in (("administrator", administrator), ("calculator", calculator), ("viewer", picture_viewer), ("password", password),
                         ("fetch", fetch), ("chinese", chinese), ("runaway", runaway), ("fault", fault), ("lock", lock),
                         ("ordinary-account", ordinary_account), ("reset-password", reset_password),
                         ("ordinary", ordinary), ("shut-down", again)):
        step(name, action)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--smp", type=int, default=1, help="Number of guest CPUs (default 1)")
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path, help="pristine disk.img or rootfs.desktop.img")
    parser.add_argument("--reference", required=True, type=Path, help="tools/build_desktop.py host build")
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs, pictures and the result")
    parser.add_argument("--size", default=DEFAULT_SIZE, choices=SIZES)
    parser.add_argument("--memory", help="RAM as QEMU takes it, such as 1024M (default: the profile's)")
    parser.add_argument("--clock-offset", type=int, default=317, help="Minutes the machine's clock is ahead of the host's")
    parser.add_argument("--native-profile", action="store_true", help="Accepted; the machine is always ppc's native one")
    parser.add_argument("--timeout", type=float, default=3000, help="Seconds per boot")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    apps.FAILURES += (b"OK_CALC fail=", b"OK_PACKAGES fail=")
    apps.FAILURES += (b"OK_WINDOW_COMPOSITOR fail=", b"OK_GREETER fail=", b"OK_DESKTOP fail=", b"OK_IME fail=", b"OK_TASKS fail=", b"result=errno=")
    result: dict = {"architecture": args.arch, "cpus": args.smp, "scope": "hardware (QEMU emulated devices)", "status": "running",
                    "size": args.size, "rootfs_sha256": ds.sha256_file(args.rootfs),
                    "kernel_sha256": ds.sha256_file(args.kernel), "steps": {}}
    guest = None

    def step(name: str, action) -> None:
        began = time.monotonic()
        print(f"{name}:", flush=True)
        details = action(guest)
        result["steps"][name] = {"seconds": round(time.monotonic() - began, 1)} | (
            details if isinstance(details, dict) else {})

    def finish(name: str) -> None:
        guest.stop()
        if args.smp > 1:
            result[f"{name}_smp"] = check_desktop_smp(guest.serial, args.arch, args.smp)
        result[f"{name}_replay"] = replays(guest, name)
        clean(disk, out, name)

    with tempfile.TemporaryDirectory(prefix="ok-day-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        # The steps after the fault can fill the default two generations on a slow machine.
        ds.add_root_file(disk, "/etc/logd.conf", f"OK_LOGD_CONFIG 1\nkeep {LOG_GENERATIONS}\n")
        try:
            guest = Guest(args, disk, Path(directory) / "qmp1.sock", out, "boot1")
            result["command"] = guest.command
            first_session(step)
            finish("boot1")
            record = b"desktop fault app=files signal=11".hex().encode()
            names = ["log", "prev", *(f"prev.{index}" for index in range(2, LOG_GENERATIONS + 1))]
            if not any(b" " + record + b" #" in on_disk(disk, "/var/log/system." + name) for name in names):
                raise RuntimeError("missing Files fault record in the system log")
            name = result["steps"]["screenshot"].get("picture")
            if name and not on_disk(disk, f"/home/{USER}/Pictures/{name}").startswith(b"\x89PNG\r\n\x1a\n"):
                raise RuntimeError("the PNG did not survive shutdown")
            if on_disk(disk, f"/home/{USER}/payload.bin") != guest.peer.payload:
                raise RuntimeError("the fetched file on the disk is not the server's")
            guest = Guest(args, disk, Path(directory) / "qmp2.sock", out, "boot2")
            step("second-boot", second_boot)
            finish("boot2")
            if on_disk(disk, f"/home/{USER}/notes.txt") != DOCUMENT.encode():
                raise RuntimeError(f"the document on the disk: {on_disk(disk, f'/home/{USER}/notes.txt')!r}")
            result["status"] = "passed"
            print(f"PASS scope=hardware arch={args.arch} size={args.size} {','.join(result['steps'])} "
                  f"frames={result['boot1_replay']['frames'] + result['boot2_replay']['frames']} "
                  f"seconds={sum(s['seconds'] for s in result['steps'].values()):.0f}", flush=True)
            return 0
        except BaseException as error:
            result["status"], result["error"], result["traceback"] = "failed", repr(error), traceback.format_exc()
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            if guest is not None and guest.process.poll() is None:
                try:
                    shell.write_png(guest.screendump("failure"), out / "failure.png")
                except Exception:  # the first error is the one to report
                    pass
            return 1
        finally:
            if guest is not None:
                guest.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    sys.exit(main())
