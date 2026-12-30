#!/usr/bin/env python3
"""Guest gate of USB keyboard and tablet hotplug (scope=hardware: QEMU
emulated devices; docs/DRIVER_MODULES.md, "USB input hotplug").

The desktop image (as scripts/test_desktop_apps.py) with a qemu-xhci. The only
input devices bound to a GPU console are the USB ones, so key and pointer
events that QMP sends there travel xHCI -> usb-hid -> seat0 -> the compositor
-> wledit, or nowhere. Each case boots its own guest and gives its own verdict:

  boot      a keyboard and a tablet present at boot type, point and click;
  replace   while wledit runs, the keyboard is removed and another one added,
            then the tablet; both work again;
  late      a machine that booted without USB devices gets a keyboard and a
            tablet while wledit runs, and both work;
  held      a repeating key, Shift and a tablet button are held while their
            device is removed: the window loses the keys, the key stops repeating,
            the button's press is cancelled and never released, and the
            replacement types lower case, drags nothing and clicks;
  rounds    twenty rounds of remove and add for each device, half of them
            without a pause, over all four ports: every round's device works
            and as much memory is free afterwards as before;
  unleased  between two sessions nobody holds the seat; eight keys typed, and
            a tablet moved and clicked, more than the driver's transfers hold,
            do not reach the next session, whose own keys arrive, and whose
            first click lands where the tablet lies;
  second    of two keyboards the first one types, also after the seat was
            released and taken again with keys typed in between; when it is
            removed the second one takes over without its earlier keys;
  full      twelve devices fill the host and one more waits: the keyboard
            keeps its place when the seat is taken again after such keys, and
            the waiting one is served when another device leaves.

A new device is configured by the guest at its own pace and no marker says
when. Until its first event arrives the harness repeats a probe (a letter, a
position); it never sends an event for a device that is not there. A press is
proof only as a client event, the text as the bytes wledit saved, and at the
end of a session no key or button may still be down. Every wait has a deadline
(--patience), so hotplug that does not work fails the case.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time
import traceback

import desktop_session as ds
from qemu_distro import command_for
import test_desktop_apps as desk
from test_display_input import USB
from test_tablet_input import EVENT, FRAME, axis_value

ROUNDS = 20
DEVICES = 12  # max_devices of drivers/usb/usb.hpp
# Free memory may be this much less after the rounds than before them.
MEMORY_SLACK_KIB = 64
MEMORY_LEVELS_KIB = 1024  # Two readings further apart are the two levels (case_rounds).
MEMORY_SESSIONS = 14
LETTERS = {code: letter for letter, code in ds.EVDEV.items() if len(letter) == 1} | {ds.EVDEV["spc"]: " "}
EDIT_KEY = re.compile(r"OK_EDIT ev=\d+ key=(\d+) mods=(\d+) pressed=(\d)\n")
EDIT_BUTTON = re.compile(r"OK_EDIT ev=\d+ button=(\d+) pressed=(\d) ")
SEAT_KEY = re.compile(r"OK_COMPOSITOR input=key code=(\d+) state=(\d) ")
SEAT_BUTTON = re.compile(r"OK_COMPOSITOR input=button code=(\d+) state=(\d) ")
SAVED = re.compile(r"OK_EDIT io=save path=[0-9a-f]+ result=(\d+) bytes=(\d+) fnv=0x([0-9a-f]{8})\n")
KEY_LOSS = re.compile(r"OK_COMPOSITOR input=loss device=usb-keyboard0 [^\n]*\n(?:[^\n]*\n)*?OK_COMPOSITOR focus=keyboard ")
LOSS = re.compile(r"OK_COMPOSITOR input=loss device=usb-tablet0 driver_dropped=\d+ seat_dropped=\d+\n")
CANCEL = re.compile(r"OK_EDIT ev=\d+ cancel\n")
MOTION = re.compile(r"OK_EDIT ev=\d+ motion ")


def usb_command(qemu: Path, arch: str, kernel: Path, disk: Path, qmp: Path, native_profile: bool,
                devices: tuple[str, ...]) -> list[str]:
    command = command_for(qemu, arch, kernel, disk, "none", native_profile=native_profile)
    command = ["ramfb,id=ramfb0" if item == "ramfb" else
               # A scratch copy: a flush on a busy host must not stop the guest.
               f"{item},cache=unsafe" if item.endswith(",id=fsdisk") else item for item in command]
    # The guest drives the first GPU only: the second is a console by which QMP
    # names a second keyboard.
    command += ["-device", "virtio-gpu-pci,id=gpu0,xres=640,yres=480", "-device", "virtio-gpu-pci,id=gpu1",
                "-device", f"qemu-xhci,id=xhci,p2={DEVICES + 1}"]
    for index, driver in enumerate(devices, 1):
        command += ["-device", f"{driver},bus=xhci.0,port={index},id=boot-{driver},display=gpu0"]
    return [*command, "-qmp", f"unix:{qmp},server=on,wait=off"]


def typed_text(view: str) -> str:
    """What wledit's key events typed, repeats included (letters, digits, spaces)."""
    text = ""
    for code, mods, pressed in EDIT_KEY.findall(view):
        if pressed != "0" and int(code) in LETTERS and int(mods) in (0, 1):
            letter = LETTERS[int(code)]
            text += letter.upper() if int(mods) else letter
    return text


def still_down(view: str) -> list[str]:
    """Keys and buttons whose last event, at the compositor or the client, is a press.
    A keyboard's loss ends its keys without an event for each."""
    last = {}
    for line in view.splitlines(keepends=True):
        if "input=loss device=usb-keyboard0 " in line:
            last = {name: state for name, state in last.items() if int(name.partition(":")[2]) >= 256}
        for layer, pattern in (("seat", SEAT_KEY), ("seat", SEAT_BUTTON), ("client", EDIT_KEY),
                               ("client", EDIT_BUTTON)):
            for match in pattern.findall(line):
                last[f"{layer}:{match[0]}"] = match[-1]
        # A cancelled press has no release: only the lost tablet held buttons.
        ended = "seat:272" if LOSS.fullmatch(line) else "client:272" if CANCEL.fullmatch(line) else None
        last.pop(ended, None)
    return sorted(name for name, state in last.items() if state != "0")


class UsbGuest(desk.Guest):
    def __init__(self, args, disk: Path, qmp_path: Path, out: Path, label: str, devices: tuple[str, ...]):
        self.at_boot = devices
        super().__init__(args, disk, qmp_path, out, label)
        self.ids = {("gpu0", driver): f"boot-{driver}" for driver in devices}
        self.added = 0
        self.window: dict = {}
        self.mode = (0, 0)

    def machine(self, args, disk: Path, qmp_path: Path) -> tuple[list[str], tuple[int, ...]]:
        return usb_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                           args.native_profile, self.at_boot), ()

    def until(self, predicate, what: str) -> None:
        """As the base class, but one wait ends after --patience seconds."""
        whole = self.deadline
        self.deadline = min(whole, time.monotonic() + self.args.patience)
        try:
            super().until(predicate, what)
        finally:
            self.deadline = whole

    # ---- the USB bus -----------------------------------------------------------------

    def unplug(self, driver: str, console: str = "gpu0") -> None:
        name = self.ids.pop((console, driver))
        self.qmp.command("device_del", id=name)
        self.until(lambda: name not in {item["name"] for item in
                                        self.qmp.command("qom-list", path="/machine/peripheral")}, f"QEMU to drop {name}")

    def plug(self, driver: str, port: int | None = None, console: str = "gpu0") -> None:
        self.added += 1
        name = f"added{self.added}-{driver}"
        # A usb-mouse has no console; it only takes a place and gets no events.
        self.qmp.command("device_add", driver=driver, bus="xhci.0", id=name,
                         **({} if driver == "usb-mouse" else {"display": console}),
                         **({"port": str(port)} if port else {}))
        self.ids[console, driver] = name

    def addressed(self, driver: str, console: str = "gpu0") -> bool:
        """The guest gave the device its USB address."""
        buses = self.qmp.command("human-monitor-command", **{"command-line": "info usb"})
        match = re.search(rf"Device \d+\.(\d+), [^\n]*ID: {re.escape(self.ids[console, driver])}\s", buses)
        if not match:
            raise RuntimeError(f"QEMU lists no {self.ids[console, driver]}: {buses!r}")
        return match.group(1) != "0"

    def events(self, driver: str, *events: dict, console: str = "gpu0") -> None:
        # Without a bound handler QEMU would give the event to the PS/2 devices.
        if (console, driver) not in self.ids:
            raise RuntimeError(f"harness: an event for a {driver} that is not plugged in")
        self.qmp.command("input-send-event", device=console, events=list(events))

    def key(self, qcode: str, down: bool, console: str = "gpu0") -> None:
        self.events("usb-kbd", {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}},
                    console=console)

    def button(self, down: bool) -> None:
        self.events("usb-tablet", {"type": "btn", "data": {"down": down, "button": "left"}})

    def point(self, x: int, y: int) -> None:
        self.events("usb-tablet", {"type": "abs", "data": {"axis": "x", "value": axis_value(x, self.mode[0])}},
                    {"type": "abs", "data": {"axis": "y", "value": axis_value(y, self.mode[1])}})

    # ---- sessions --------------------------------------------------------------------

    def open(self, path: str) -> None:
        self.shell(f"{desk.COMPOSITOR} /bin/wledit {path}")
        self.until(lambda: "OK_EDIT frame=" in self.view(), "wledit's first frame")
        self.settle()
        text = self.view()
        mode = re.search(r"OK_COMPOSITOR ready [^\n]* mode=(\d+)x(\d+)", text)
        self.mode = int(mode.group(1)), int(mode.group(2))
        self.window = desk.session_window(text, "editor")
        nodes = set(re.findall(r"OK_COMPOSITOR input index=\d+ device=(\S+) ", text))
        if not {"usb-keyboard0", "usb-tablet0"} <= nodes:
            raise RuntimeError(f"the compositor has no USB keyboard and tablet node: {sorted(nodes)}")

    def close(self) -> dict:
        """Saves, compares the file with the reported keys, and ends the session."""
        text = typed_text(self.view())
        self.chord("s", "ctrl")
        self.until(lambda: SAVED.search(self.view()) is not None, "the save")
        result, size, fnv = SAVED.search(self.view()).groups()
        if (int(result), int(size), int(fnv, 16)) != (0, len(text), ds.fnv1a(text.encode())):
            raise RuntimeError(f"wledit saved {size} bytes ({fnv}, result {result}), not {text!r}")
        # The chord's last event can still be on its way to the serial line.
        self.until(lambda: not still_down(self.view()), "every key and button up")
        self.tap("q", "ctrl")
        return {"text": text} | desk.end_session(self, "OK_EDIT exit=0")

    def expect_text(self, text: str) -> None:
        """Types `text`; only what a probe left on its way may come before it."""
        before = typed_text(self.view())
        self.type(text, "editor")
        self.until(lambda: typed_text(self.view()).endswith(text), f"the text {text!r}")
        seen = typed_text(self.view())
        if not seen.startswith(before) or set(seen[len(before):-len(text)]) - set(before[-1:]):
            raise RuntimeError(f"typed {text!r} after {before!r}, wledit has {seen!r}")

    def probe(self, send, arrived, what: str) -> int:
        """Repeats `send` until `arrived`; the number of attempts."""
        attempts, retry = 0, 0.0

        def step() -> bool:
            nonlocal attempts, retry
            if arrived():
                return True
            if time.monotonic() >= retry:
                send()
                attempts += 1
                retry = time.monotonic() + 1.0
            return False
        self.until(step, what)
        return attempts

    def keyboard_works(self, letter: str, console: str = "gpu0") -> int:
        def count() -> int:
            return typed_text(self.view()).count(letter)

        def tap() -> None:
            self.key(letter, True, console)
            self.key(letter, False, console)
        before = count()
        return self.probe(tap, lambda: count() > before, f"a key ({letter})")

    def tablet_works(self, x: int, y: int) -> int:
        """The pointer goes to (x, y), which must not be where it is."""
        pattern = FRAME.format(x=x, y=y)
        before = len(re.findall(pattern, self.view()))

        def move() -> None:
            # The compositor reports no frame whose vblank came a second late.
            # Only another motion makes it draw, and report, the position again.
            self.point(x ^ 1, y)
            self.point(x, y)
        return self.probe(move, lambda: len(re.findall(pattern, self.view())) > before,
                          f"the pointer at {x},{y}")

    def click_at(self, cx: int, cy: int) -> None:
        """A click without motion; wledit must get it at (cx, cy) of its window."""
        for down in (True, False):
            pattern = EVENT.format(down=int(down), x=cx, y=cy)
            before = len(re.findall(pattern, self.view()))
            self.button(down)
            self.until(lambda: len(re.findall(pattern, self.view())) > before, f"wledit's button at {cx},{cy}")

    def caret_to_end(self) -> None:
        """A click moved wledit's caret into the line."""
        self.tap("end", None, ("OK_EDIT ev=", 2))

    def inside(self, cx: int, cy: int) -> tuple[int, int]:
        return self.window["x"] + cx, self.window["y"] + cy

    def state(self) -> dict:
        """QEMU's view of a failed guest: whether it still runs, and its bus."""
        def ask(line: str) -> str:
            return self.qmp.command("human-monitor-command", **{"command-line": line})
        self.qmp.deadline = time.monotonic() + 30
        try:
            return {line: ask(line) for line in ("info usb", "info registers", "info pic")}
        except (OSError, RuntimeError) as error:
            return {"error": repr(error)}

    def free_kib(self) -> int:
        """The kernel's free memory once the ended session has given all of its back."""
        readings = [-1]

        def settled() -> bool:
            self.shell("cat /proc/meminfo")
            desk.Guest.until(self, lambda: re.search(r"MemFree:\s+\d+ kB\n(?:.*\n)*.*oksh> ", self.view()) is not None,
                             "/proc/meminfo")
            readings.append(int(re.search(r"MemFree:\s+(\d+) kB", self.view()).group(1)))
            self.pump(1.0)
            return readings[-3:] == readings[-1:] * 3
        self.until(settled, "steady free memory")
        return readings[-1]


BOTH = ("usb-kbd", "usb-tablet")


def case_boot(guest: UsbGuest) -> dict:
    if not re.search(rb"OK_USB host=xhci0 devices=2 hid=bound", guest.serial):
        raise RuntimeError("the USB host did not configure both devices at boot")
    guest.open("/root/usb-boot.txt")
    guest.keyboard_works("k")
    guest.expect_text("Usb 42 Keys")
    guest.tablet_works(*guest.inside(97, 171))
    guest.click_at(97, 171)
    return guest.close()


def case_replace(guest: UsbGuest) -> dict:
    guest.open("/root/usb-replace.txt")
    guest.keyboard_works("k")
    guest.expect_text("before ")
    guest.tablet_works(31, 41)
    guest.unplug("usb-kbd")
    # The tablet goes on without the keyboard, and the other way round.
    guest.tablet_works(43, 53)
    guest.plug("usb-kbd")
    keyboard = guest.keyboard_works("k")
    guest.expect_text(" After 1 ")
    guest.unplug("usb-tablet")
    guest.expect_text("alone ")
    guest.plug("usb-tablet")
    tablet = guest.tablet_works(*guest.inside(97, 171))
    guest.click_at(97, 171)
    guest.caret_to_end()
    guest.expect_text("done")
    return {"probes": {"keyboard": keyboard, "tablet": tablet}} | guest.close()


def case_late(guest: UsbGuest) -> dict:
    if not re.search(rb"OK_USB host=xhci0 devices=0 hid=bound", guest.serial):
        raise RuntimeError("the USB host did not report an empty bus at boot")
    guest.open("/root/usb-late.txt")
    guest.plug("usb-kbd")
    keyboard = guest.keyboard_works("k")
    guest.expect_text(" Late 7 ")
    guest.plug("usb-tablet")
    tablet = guest.tablet_works(*guest.inside(97, 171))
    guest.click_at(97, 171)
    guest.caret_to_end()
    guest.expect_text("done")
    return {"probes": {"keyboard": keyboard, "tablet": tablet}} | guest.close()


def case_held(guest: UsbGuest) -> dict:
    code = ds.EVDEV["w"]
    guest.open("/root/usb-held.txt")
    guest.keyboard_works("a")

    def client_presses(pressed: int) -> int:
        return guest.view().count(f" key={code} mods=0 pressed={pressed}\n")

    def lost(count: int) -> bool:
        """The compositor gave the window the focus afresh, which ends every key it held."""
        return len(KEY_LOSS.findall(guest.view())) == count

    # A letter that repeats.
    guest.key("w", True)
    guest.until(lambda: client_presses(2) >= 3, "the held key's repeats")
    guest.unplug("usb-kbd")
    guest.until(lambda: lost(1), "the end of the removed keyboard's key")
    repeats = client_presses(2)
    guest.plug("usb-kbd")
    guest.keyboard_works("k")
    guest.expect_text(" one ")
    # Shift.
    shift = ds.EVDEV["shift"]
    guest.key("shift", True)
    guest.until(lambda: re.search(rf"OK_EDIT ev=\d+ key={shift} mods=\d+ pressed=1\n", guest.view()) is not None, "Shift")
    guest.unplug("usb-kbd")
    guest.until(lambda: lost(2), "the end of the removed keyboard's Shift")
    guest.plug("usb-kbd")
    guest.keyboard_works("k")
    guest.expect_text(" two ")
    # The left button over the text: motion while it is down selects.
    guest.tablet_works(*guest.inside(97, 171))
    guest.button(True)
    guest.until(lambda: re.search(EVENT.format(down=1, x=97, y=171), guest.view()) is not None, "wledit's button")
    guest.unplug("usb-tablet")
    guest.until(lambda: LOSS.search(guest.view()) and CANCEL.search(guest.view()) is not None, "the cancelled press")
    drags = len(MOTION.findall(guest.view()))
    guest.plug("usb-tablet")
    guest.tablet_works(*guest.inside(130, 180))
    presses = [state for _, state in EDIT_BUTTON.findall(guest.view())]
    if presses != ["1"]:
        raise RuntimeError(f"the removed tablet's button went on as {presses}")
    guest.click_at(130, 180)
    guest.caret_to_end()
    guest.expect_text("three")
    text = typed_text(guest.view())
    if client_presses(2) != repeats:
        raise RuntimeError(f"the released key repeated {client_presses(2) - repeats} more times")
    if len(MOTION.findall(guest.view())) != drags:
        raise RuntimeError("the replaced tablet still drags")
    if not re.fullmatch(r"a+w{4,}k+ one k+ two three", text):
        raise RuntimeError(f"wledit has {text!r}")
    return {"repeats": repeats} | guest.close()


def case_rounds(guest: UsbGuest) -> dict:
    def session(path: str, rounds: int) -> dict:
        guest.open(path)
        guest.keyboard_works("k")
        attempts = []
        for index in range(rounds):
            letter = chr(ord("a") + index % 10)
            # The first of each pair leaves the port empty until the other device worked.
            for driver, port in (("usb-kbd", 1 + index // 2 % 2 * 2), ("usb-tablet", 2 + index // 2 % 2 * 2)):
                guest.unplug(driver)
                if index % 2 == 0:
                    if driver == "usb-kbd":
                        guest.tablet_works(300 + index, 20)
                    else:
                        guest.expect_text("s")
                guest.plug(driver, port)
                attempts.append(guest.keyboard_works(letter) if driver == "usb-kbd"
                                else guest.tablet_works(20 + 11 * index, 60 + 7 * index))
        guest.expect_text(" End")
        return {"attempts": attempts} | guest.close()

    # Free memory moves between levels, up to about 2 MiB apart, from session to
    # session also without hotplug, and the first sessions give back up to 1.5 MiB
    # that the boot had left in use. Only high levels compare: sessions run until
    # a low one and twice the highest were seen, and after the rounds until the
    # high one is back. A leak keeps it from coming back.
    session("/root/usb-warm.txt", 2)
    before = [guest.free_kib()]

    def known() -> bool:
        highest = sum(level >= max(before) - MEMORY_SLACK_KIB for level in before)
        return highest >= 2 and max(before) - min(before) >= MEMORY_LEVELS_KIB
    while not known() and len(before) < MEMORY_SESSIONS:
        session(f"/root/usb-before{len(before)}.txt", 0)
        before.append(guest.free_kib())
    result = session("/root/usb-rounds.txt", ROUNDS)
    after = [guest.free_kib()]
    while max(after) < max(before) - MEMORY_SLACK_KIB and len(after) < MEMORY_SESSIONS:
        session(f"/root/usb-after{len(after)}.txt", 0)
        after.append(guest.free_kib())
    result.update(rounds=ROUNDS, free_kib={"before": before, "after": after})
    if max(after) < max(before) - MEMORY_SLACK_KIB:
        raise RuntimeError(f"free memory: {before} KiB before {ROUNDS} rounds, {after} KiB after them")
    if max(after) > max(before) + MEMORY_SLACK_KIB:
        raise RuntimeError(f"inconclusive: free memory reached {after} KiB, but only {before} KiB before the rounds")
    return result


def type_unheld(guest: UsbGuest) -> None:
    """Without a holder: more keys than the driver has transfers posted."""
    for letter in "bcdefghi":
        for down in (True, False):
            guest.key(letter, down)


def move_unheld(guest: UsbGuest) -> None:
    """The same for the tablet, which ends where a session's window has its text."""
    for step in range(12):
        guest.point(20 * step, 10 * step)
        guest.button(step % 2 == 0)
    guest.point(*guest.inside(97, 171))


def case_unleased(guest: UsbGuest) -> dict:
    guest.open("/root/usb-first.txt")
    guest.keyboard_works("k")
    guest.expect_text("first")
    guest.tablet_works(200, 200)
    first = guest.close()  # the lease is released and the prompt is back
    type_unheld(guest)
    move_unheld(guest)
    guest.open("/root/usb-second.txt")
    stale = [LETTERS.get(int(code), code) for code, state in SEAT_KEY.findall(guest.view()) if state == "1"]
    stale += [f"button {code}" for code, _ in SEAT_BUTTON.findall(guest.view())]
    if stale:
        raise RuntimeError(f"the next holder got input made without a holder: {stale}")
    guest.click_at(97, 171)
    guest.keyboard_works("z")
    guest.expect_text(" Second")
    text = typed_text(guest.view())
    if not re.fullmatch(r"z+ Second", text):
        raise RuntimeError(f"the next holder got {text!r}")
    return {"first": first["text"]} | guest.close()


def case_second(guest: UsbGuest) -> dict:
    guest.open("/root/usb-second-1.txt")
    guest.keyboard_works("o")
    guest.expect_text("ne ")
    # The tablet's place, which the driver looks at before the first keyboard's.
    guest.unplug("usb-tablet")
    guest.plug("usb-kbd", console="gpu1")
    guest.until(lambda: guest.addressed("usb-kbd", "gpu1"), "the second keyboard's address")
    guest.plug("usb-tablet")
    guest.tablet_works(31, 41)
    for down in (True, False):
        guest.key("v", down, "gpu1")
    guest.expect_text("still one")
    if not re.fullmatch("o+ne still one", typed_text(guest.view())):
        raise RuntimeError(f"wledit has {typed_text(guest.view())!r}")
    guest.close()
    type_unheld(guest)
    guest.open("/root/usb-second-2.txt")
    guest.keyboard_works("z")
    guest.expect_text(" again")
    guest.unplug("usb-kbd")
    attempts = guest.keyboard_works("x", "gpu1")
    # The helpers type on gpu0's keyboard.
    guest.unplug("usb-kbd", "gpu1")
    guest.plug("usb-kbd")
    guest.keyboard_works("k")
    guest.expect_text(" end")
    if not re.fullmatch(r"z+ againx+k+ end", typed_text(guest.view())):
        raise RuntimeError(f"wledit has {typed_text(guest.view())!r}")
    return {"probes": {"second": attempts}} | guest.close()


def case_full(guest: UsbGuest) -> dict:
    guest.open("/root/usb-full-1.txt")
    # In this order the driver's next look at the ports begins with port 1.
    devices = [("usb-kbd", "gpu0"), ("usb-tablet", "gpu0"), ("usb-mouse", "gpu0"), ("usb-kbd", "gpu1")]
    devices += [("usb-mouse", f"filler{i}") for i in range(DEVICES - len(devices))]
    for port, (driver, console) in enumerate(devices, 2):
        guest.plug(driver, port, console)
        guest.until(lambda: guest.addressed(driver, console), f"the address of the {driver} on port {port}")
    guest.plug("usb-mouse", 1, "gpu1")
    guest.keyboard_works("k")
    guest.tablet_works(31, 41)
    guest.expect_text(" full")
    if guest.addressed("usb-mouse", "gpu1"):
        raise RuntimeError("the last device did not have to wait")
    guest.close()
    type_unheld(guest)
    guest.open("/root/usb-full-2.txt")
    guest.keyboard_works("z")
    guest.expect_text(" still")
    if guest.addressed("usb-mouse", "gpu1"):
        raise RuntimeError("the waiting device took a place")
    guest.unplug("usb-mouse")
    guest.until(lambda: guest.addressed("usb-mouse", "gpu1"), "the waiting device's address")
    guest.expect_text(" there")
    if not re.fullmatch(r"z+ still there", typed_text(guest.view())):
        raise RuntimeError(f"wledit has {typed_text(guest.view())!r}")
    return guest.close()


CASES = {"boot": (case_boot, BOTH), "replace": (case_replace, BOTH), "late": (case_late, ()),
         "held": (case_held, BOTH), "rounds": (case_rounds, BOTH), "unleased": (case_unleased, BOTH),
         "second": (case_second, ("usb-tablet", "usb-kbd")), "full": (case_full, ())}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=sorted(USB))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The distribution's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.ext4.img with the desktop staged")
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--case", action="append", choices=tuple(CASES), help="Repeatable; all without it")
    parser.add_argument("--timeout", type=float, default=1800, help="Seconds per case")
    parser.add_argument("--patience", type=float, default=180, help="Seconds for one expected event")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)",
                    "kernel_sha256": ds.sha256_file(args.kernel), "rootfs_sha256": ds.sha256_file(args.rootfs),
                    "cases": {}}
    for name in args.case or CASES:
        run, devices = CASES[name]
        record: dict = {"status": "running"}
        result["cases"][name] = record
        guest = None
        with tempfile.TemporaryDirectory(prefix="ok-usb-") as directory:
            disk = Path(directory) / "rootfs.img"
            shutil.copy2(args.rootfs, disk)
            ds.enable_reports(disk)
            try:
                guest = UsbGuest(args, disk, Path(directory) / "qmp.sock", out, name, devices)
                record["command"] = guest.command
                record["storage"] = desk.boot(guest)
                record.update(run(guest), status="passed")
                print(f"PASS scope=hardware arch={args.arch} case={name}", flush=True)
            except Exception as error:  # the other cases still run
                record.update(status="failed", error=repr(error), traceback=traceback.format_exc())
                if guest is not None:
                    record["machine"] = guest.state()
                print(f"FAIL arch={args.arch} case={name}: {error}", flush=True)
            finally:
                if guest is not None:
                    guest.stop()
                (out / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
    return 0 if all(record["status"] == "passed" for record in result["cases"].values()) else 1


if __name__ == "__main__":
    sys.exit(main())
