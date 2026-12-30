#!/usr/bin/env python3
"""Run the window compositor (docs/WINDOW_COMPOSITOR.md) in a QEMU guest and
check what is on the screen.

The guest boots the window compositor fixture (tools/package_window_compositor_fixture.py)
with a virtio-gpu, a seat keyboard and a seat mouse. /bin/window-probe
(tests/window_compositor/probe.c) is the manager of two desktops, starts
/bin/window-compositor --trace and three programs: A and B for uid 1000, G on
the greeter's desktop. This script moves the pointer, clicks and types through
QMP, and compares screenshots with the programs' patterns at the places the
trace names; the background around the windows must be exact as well.

Checked: two overlapping windows with frames and titles; the pointer's shape
over content and edges; a click that redraws 40x24 pixels damages just those;
dragging by the title, raising by a click, resizing by the corner, maximizing
and restoring by the title bar's button, closing; thirty frames told at the
display's pace; a compositor that is killed and started again shows the same
pixels; a lock shows the greeter before LOCKED is told; with the compositor
stopped the kernel blanks the screen after a second and says so.

Then `window-probe limits` (tests/window_compositor/limits.h) runs under a new
compositor: 300 windows one after the other, one connection per window up to the
process's last, and programs that take all the windows and picture memory a
process may have. A refusal is ENOSPC and takes nothing, a second program is
still shown with 247 program windows on the desktop, and a program that ends or is
killed gives everything back.

scope=hardware here means emulated QEMU devices driven by the guest; no physical
machine is involved.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import tempfile
import time

from qemu_distro import command_for
from test_display_input import MMIO, Qmp, client_view, read_ppm, seat_devices

FAILURES = (b"OK_TEST_FAIL ", b"OK_WINDOW_COMPOSITOR fail=", b"state=failed", b"KERNEL PANIC", b"ASSERTION FAILED")
# What drivers/display/virtio_gpu.cpp starts in for a host window that has no size yet.
MODE = (1024, 768)
THEME = {name: int(value, 16) for name, value in re.findall(
    r"#define OK_THEME_(\w+) 0x([0-9a-f]+)u",
    (Path(__file__).resolve().parents[1] / "lib/gui/theme.h").read_text())}
# apps/window-compositor/scene.hpp.
BORDER, TITLE, BUTTON, SHADOW = 2, 30, 32, 5
CROSS, DIAGONAL = 4, 8
MARK = (10, 10, 40, 24)
FRAME = re.compile(r"OK_WINDOW_COMPOSITOR frame=(\d+) desktop=(\d+) cursor=(\d+) pointer=(-?\d+),(-?\d+) "
                   r"damage=(\d+) windows=(\S*) end\n")
WINDOW = re.compile(r"(\d+):(-?\d+),(-?\d+),(\d+)x(\d+)(f?)(k?)(m?)(e?);")


def parse_frame(match: re.Match) -> dict:
    windows = [{"window": int(w[1]), "x": int(w[2]), "y": int(w[3]), "width": int(w[4]), "height": int(w[5]),
                "framed": bool(w[6]), "focused": bool(w[7]), "maximized": bool(w[8]), "empty": bool(w[9])}
               for w in WINDOW.finditer(match[7])]
    return {"frame": int(match[1]), "desktop": int(match[2]), "cursor": int(match[3]),
            "pointer": (int(match[4]), int(match[5])), "damage": int(match[6]), "windows": windows}


def pattern_row(program: dict, y: int, width: int, height: int) -> list[int]:
    """One row of tests/window_compositor/probe.c's pattern()."""
    if y in (0, height - 1):
        return [0xFFFFFF] * width
    base = program["base"]
    row = [base ^ (0x202020 if ((x // 16) ^ (y // 16)) & 1 else 0) for x in range(width)]
    if MARK[1] <= y < MARK[1] + MARK[3]:
        colour = program["mark"] * 0x3B5D79 & 0xFFFFFF
        for x in range(MARK[0], min(MARK[0] + MARK[2], width)):
            row[x] = colour
    row[0] = row[-1] = 0xFFFFFF
    return row


def check_screen(pixels: bytes, frame: dict, programs: dict[int, dict]) -> int:
    """Every pixel that is background or a window's picture; returns how many."""
    width, height = MODE
    expected: list[list[int | None]] = [[THEME["INK"]] * width for _ in range(height)]

    def paint(x: int, y: int, wide: int, high: int, row_of) -> None:
        for line in range(max(y, 0), min(y + high, height)):
            row = row_of(line - y)
            first, last = max(x, 0), min(x + wide, width)
            if first < last:
                expected[line][first:last] = row[first - x:last - x]

    for item in frame["windows"]:
        x, y, wide, high = item["x"], item["y"], item["width"], item["height"]
        if item["framed"]:
            extra = 0 if item["maximized"] else SHADOW
            around = [None] * (wide + 2 * BORDER + extra)
            paint(x - BORDER, y - TITLE - BORDER, len(around), high + TITLE + 2 * BORDER + extra, lambda _: around)
        program = programs[item["window"]]
        if (program["width"], program["height"]) != (wide, high):
            raise RuntimeError(f"window {item['window']} is {wide}x{high}, its program drew "
                               f"{program['width']}x{program['height']}")
        paint(x, y, wide, high, lambda line: pattern_row(program, line, wide, high))
    px, py = frame["pointer"]
    paint(px - 12, py - 12, 32, 32, lambda _: [None] * 32)
    checked = 0
    for y, row in enumerate(expected):
        offset = y * width * 3
        for x, colour in enumerate(row):
            if colour is None:
                continue
            at = offset + 3 * x
            if pixels[at] << 16 | pixels[at + 1] << 8 | pixels[at + 2] != colour:
                raise RuntimeError(f"pixel {x},{y} is {pixels[at:at + 3].hex()}, expected {colour:06x}")
            checked += 1
    return checked


def pixel(pixels: bytes, x: int, y: int) -> int:
    at = (y * MODE[0] + x) * 3
    return pixels[at] << 16 | pixels[at + 1] << 8 | pixels[at + 2]


def check_title(pixels: bytes, item: dict) -> int:
    """The title bar of a window on top; returns how many of its pixels are ink."""
    bar = THEME["AGED" if item["focused"] else "TITLE_INACTIVE"]
    right, top = item["x"] + item["width"], item["y"] - TITLE
    if pixel(pixels, item["x"] + 4, top + 15) != bar:
        raise RuntimeError(f"window {item['window']} has no title bar in {bar:06x}")
    if pixel(pixels, right - BUTTON + 7, top + 10) != THEME["CINNABAR"]:
        raise RuntimeError(f"window {item['window']} has no close box")
    return sum(pixel(pixels, x, y) != bar for y in range(top + 6, top + 26)
               for x in range(item["x"] + 12, item["x"] + 90))


def guest_command(qemu: Path, arch: str, kernel: Path, disk: Path, qmp: Path, native_profile: bool,
                  cpus: int) -> list[str]:
    command = command_for(qemu, arch, kernel, disk, "none", native_profile=native_profile, cpus=cpus)
    command = ["ramfb,id=ramfb0" if item == "ramfb" else item for item in command]
    bus = "device" if arch in MMIO else "pci"
    extra = [*seat_devices(arch, MODE), "-device", f"virtio-mouse-{bus},id=seatmouse,display=gpu0"]
    command = [command[0], *extra, *command[1:]] if arch in MMIO else [*command, *extra]
    return [*command, "-qmp", f"unix:{qmp},server=on,wait=off"]


class Guest:
    def __init__(self, process: subprocess.Popen, out: Path, deadline: float):
        self.process, self.out, self.deadline = process, out, deadline
        self.serial = bytearray()
        self.start = 0
        self.qmp: Qmp | None = None

    def pump(self, seconds: float) -> bool:
        assert self.process.stdout is not None
        readable, _, _ = select.select([self.process.stdout], [], [], seconds)
        if not readable:
            return False
        chunk = os.read(self.process.stdout.fileno(), 65536)
        if not chunk:
            raise RuntimeError("QEMU exited")
        self.serial.extend(chunk)
        for bad in FAILURES:
            if bad in self.serial:
                raise RuntimeError(f"guest failure marker {bad.decode().strip()}")
        return True

    def view(self) -> str:
        return client_view(bytes(self.serial[self.start:])).decode(errors="replace").replace("\r", "")

    def wait(self, predicate, what: str, timeout: float = 60.0):
        """Until the predicate of the transcript is true; returns its value."""
        end = min(self.deadline, time.monotonic() + timeout)
        while True:
            value = predicate(self.view())
            if value:
                return value
            if time.monotonic() >= end:
                raise RuntimeError(f"timeout waiting for {what}")
            self.pump(0.1)

    def say(self, word: str) -> None:
        """One command to the probe; returns when it is done."""
        count = self.view().count(f"OK_WINDOW_PROBE done={word}\n")
        assert self.process.stdin is not None
        self.process.stdin.write(word.encode() + b"\n")
        self.process.stdin.flush()
        self.wait(lambda text: text.count(f"OK_WINDOW_PROBE done={word}\n") > count, f"the probe's {word}")

    def events(self, *events: dict) -> None:
        assert self.qmp is not None
        self.qmp.command("input-send-event", device="gpu0", events=list(events))

    def frames(self) -> list[dict]:
        return [parse_frame(match) for match in FRAME.finditer(self.view())]

    def settled(self, predicate, what: str) -> dict:
        """The newest frame, once it is as wanted and nothing follows it."""
        def newest(text: str):
            found = None
            for found in FRAME.finditer(text):
                pass
            return parse_frame(found) if found else None

        end = min(self.deadline, time.monotonic() + 60)
        frame = None
        while time.monotonic() < end:
            frame = newest(self.view())
            matches = frame and predicate(frame)
            left = end - time.monotonic()
            if left <= 0:
                break
            if matches:
                if not self.pump(min(0.6, left)) and left >= 0.6:
                    return frame
            else:
                self.pump(min(0.1, left))
        raise RuntimeError(f"timeout waiting for {what}; the newest frame is {frame}")

    def click_redraw(self, before: dict) -> dict:
        """The release changes the mark once. Unchanged scenes may surround it."""
        self.click()
        mark = self.wait(lambda text: re.search(r"program=B presented=\d+x\d+ mark=1\n", text), "B's first mark")
        buttons = re.findall(r"program=B button=272 state=([01]) at=100,80\n", mark.string[:mark.start()])
        if buttons != ["1", "0"]:
            raise RuntimeError(f"B changed its mark after button states {buttons}")
        area = MARK[2] * MARK[3]
        self.wait(lambda text: any(int(m[1]) > before["frame"] and int(m[6]) == area
                                   for m in FRAME.finditer(text)), "B's mark damage")
        clicked = self.settled(lambda f: f["frame"] > before["frame"], "B's redraw")
        damage = [f["damage"] for f in self.frames() if f["frame"] > before["frame"] and f["damage"]]
        if damage != [area]:
            raise RuntimeError(f"a redraw of {area} pixels damaged {damage}")
        return clicked

    def move_to(self, x: int, y: int) -> dict:
        at = self.settled(lambda _: True, "a frame")["pointer"]
        if at != (x, y):
            self.events({"type": "rel", "data": {"axis": "x", "value": x - at[0]}},
                        {"type": "rel", "data": {"axis": "y", "value": y - at[1]}})
        return self.settled(lambda frame: frame["pointer"] == (x, y), f"the pointer at {x},{y}")

    def button(self, down: bool) -> None:
        self.events({"type": "btn", "data": {"down": down, "button": "left"}})

    def click(self) -> None:
        self.button(True)
        self.button(False)

    def tap(self, key: str) -> None:
        for down in (True, False):
            self.events({"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": key}}})

    def screen(self, name: str) -> bytes:
        assert self.qmp is not None
        dump = self.out / f"{name}.ppm"
        self.qmp.command("screendump", filename=str(dump), device="gpu0")
        width, height, pixels = read_ppm(dump)
        if (width, height) != MODE:
            raise RuntimeError(f"{dump.name} is {width}x{height}, expected {MODE[0]}x{MODE[1]}")
        return pixels

    def programs(self) -> dict[int, dict]:
        text = self.view()
        result = {}
        for name, window, base in re.findall(r"OK_WINDOW_PROBE program=(\w) window=(\d+) base=([0-9a-f]+)\n", text):
            drawn = re.findall(rf"OK_WINDOW_PROBE program={name} presented=(\d+)x(\d+) mark=(\d+)\n", text)[-1]
            result[int(window)] = {"name": name, "base": int(base, 16), "width": int(drawn[0]),
                                   "height": int(drawn[1]), "mark": int(drawn[2])}
        return result


def run_checks(guest: Guest) -> dict:
    result: dict = {"screens": {}}

    def check(name: str, frame: dict) -> bytes:
        pixels = guest.screen(name)
        result["screens"][name] = {"frame": frame, "pixels": check_screen(pixels, frame, guest.programs())}
        return pixels

    def item(frame: dict, name: str) -> dict | None:
        numbers = {window: program["name"] for window, program in guest.programs().items()}
        return next((each for each in frame["windows"] if numbers.get(each["window"]) == name), None)

    def order(frame: dict) -> str:
        """The windows bottom to top; the one with the focus is followed by a star."""
        numbers = {window: program["name"] for window, program in guest.programs().items()}
        return "".join(numbers.get(each["window"], "?") + ("*" if each["focused"] else "") for each in frame["windows"])

    ready = guest.wait(lambda text: re.search(r"OK_WINDOW_COMPOSITOR ready display=(\S+) mode=(\d+)x(\d+)\n",
                                              text), "the compositor", 120)
    if ready.group(1) != "virtio-gpu0" or tuple(map(int, ready.group(2, 3))) != MODE:
        raise RuntimeError(f"unexpected start: {ready.group(0)}")
    guest.wait(lambda text: text.count(" base=") == 3, "the programs")
    frame = guest.settled(lambda f: order(f) == "AB*", "A below B")
    guest.wait(lambda text: "OK_WINDOW_COMPOSITOR fonts=2\n" in text, "both title fonts", 120)
    pixels = check("start", frame)
    desktop = frame["desktop"]
    ink = check_title(pixels, item(frame, "B"))
    if ink < 60:
        raise RuntimeError(f"B's title has {ink} pixels")

    # A click that redraws a small part.
    b = item(frame, "B")
    frame = guest.move_to(b["x"] + 100, b["y"] + 80)
    if frame["cursor"] != CROSS:
        raise RuntimeError(f"cursor {frame['cursor']} over B's content")
    check("click", guest.click_redraw(frame))

    # Dragged by its title.
    guest.move_to(b["x"] + 60, b["y"] - 14)
    guest.button(True)
    frame = guest.move_to(b["x"] + 190, b["y"] + 76)
    guest.button(False)
    moved = item(frame, "B")
    if (moved["x"] - b["x"], moved["y"] - b["y"]) != (130, 90):
        raise RuntimeError(f"B moved from {b} to {moved}")
    check("drag", frame)

    # A click raises A; its corner resizes it.
    a = item(frame, "A")
    guest.move_to(a["x"] + 20, a["y"] + 150)
    guest.click()
    guest.wait(lambda text: re.search(r"program=A presented=\d+x\d+ mark=1\n", text), "A's first mark")
    frame = guest.settled(lambda f: order(f) == "BA*", "A above B")
    check_title(check("raise", frame), item(frame, "A"))
    frame = guest.move_to(a["x"] + a["width"] + 3, a["y"] + a["height"] + 3)
    if frame["cursor"] != DIAGONAL:
        raise RuntimeError(f"cursor {frame['cursor']} over A's corner")
    guest.button(True)
    guest.move_to(a["x"] + a["width"] + 43, a["y"] + a["height"] + 23)
    guest.button(False)
    frame = guest.settled(lambda f: (item(f, "A")["width"], item(f, "A")["height"]) ==
                          (a["width"] + 40, a["height"] + 20), "A's new size")
    check("resize", frame)

    # The pace of frames: thirty at 60 Hz last about half a second, or longer.
    guest.tap("f")
    pace = guest.wait(lambda text: re.search(r"program=A frames=30 ms=(\d+)\n", text), "thirty frames")
    if int(pace.group(1)) < 450:
        raise RuntimeError(f"thirty frames in {pace.group(1)} ms")
    result["thirty_frames_ms"] = int(pace.group(1))

    # Another compositor shows the same.
    frame = guest.settled(lambda f: order(f) == "BA*", "rest")
    before = check("before-restart", frame)
    guest.say("restart")
    guest.wait(lambda text: text.count("OK_WINDOW_COMPOSITOR ready ") == 2, "the second compositor")
    again = guest.settled(lambda f: f["frame"] > frame["frame"] and f["damage"] == MODE[0] * MODE[1], "its first frame")
    if {**again, "frame": 0, "damage": 0} != {**frame, "frame": 0, "damage": 0}:
        raise RuntimeError(f"the scene changed with the compositor: {frame} {again}")
    if check("after-restart", again) != before:
        raise RuntimeError("the second compositor drew other pixels")

    # Maximized and back by the button in the middle.
    a = item(again, "A")
    guest.move_to(a["x"] + a["width"] - 3 * BUTTON // 2, a["y"] - 14)
    guest.click()
    frame = guest.settled(lambda f: item(f, "A")["maximized"] and item(f, "A")["width"] == MODE[0] - 2 * BORDER,
                          "A maximized")
    check("maximized", frame)
    big = item(frame, "A")
    guest.move_to(big["x"] + big["width"] - 3 * BUTTON // 2, big["y"] - 14)
    guest.click()
    frame = guest.settled(lambda f: item(f, "A") == a, "A restored")
    check("restored", frame)

    # The lock: the greeter is on the screen when LOCKED is told.
    guest.say("lock")
    locked = guest.screen("locked-at-once")
    text = guest.view()
    if not re.search(r"OK_WINDOW_PROBE locked blanked=0 ms=\d+\n", text):
        raise RuntimeError("the lock blanked the screen under a compositor that runs")
    frame = guest.settled(lambda f: order(f) == "G*", "the greeter")
    if frame["desktop"] in (0, desktop):
        raise RuntimeError(f"the locked desktop is still shown: {frame}")
    check_screen(locked, frame, guest.programs())
    check("locked", frame)
    guest.say("unlock")
    check("unlocked", guest.settled(lambda f: order(f) == "BA*", "the desktop again"))

    # A compositor that does not answer: the kernel blanks the screen.
    guest.say("stop")
    guest.say("lock")
    blank = guest.wait(lambda text: re.search(r"OK_WINDOW_PROBE locked blanked=1 ms=(\d+)\n", text), "the blanking")
    if int(blank.group(1)) < 900:
        raise RuntimeError(f"blanked after {blank.group(1)} ms")
    result["blanked_ms"] = int(blank.group(1))
    if any(guest.screen("blanked")):
        raise RuntimeError("the screen is not black")
    guest.say("continue")
    check("continued", guest.settled(lambda f: order(f) == "G*", "the greeter after the blanking"))
    guest.say("unlock")
    frame = guest.settled(lambda f: order(f) == "BA*", "the desktop after the blanking")
    check("unblanked", frame)

    # The close box asks A, which ends; B is whole again.
    a = item(frame, "A")
    guest.move_to(a["x"] + a["width"] - BUTTON // 2, a["y"] - 14)
    guest.click()
    guest.wait(lambda text: "OK_WINDOW_PROBE program=A closed\n" in text, "A's end")
    check("closed", guest.settled(lambda f: order(f).rstrip("*") == "B", "B alone"))
    assert guest.process.stdin is not None
    guest.process.stdin.write(b"quit\n")
    guest.process.stdin.flush()
    guest.wait(lambda text: text.rfind("oksh> ") > text.find("OK_WINDOW_PROBE exit=0\n") >= 0, "the probe's end")
    result["frames"] = len(guest.frames())
    return result


def run_limits(guest: Guest) -> dict:
    """The programs check themselves; a failure is OK_TEST_FAIL with its step."""
    guest.start = len(guest.serial)
    assert guest.process.stdin is not None
    guest.process.stdin.write(b"/bin/window-probe limits\n")
    guest.process.stdin.flush()
    found = guest.wait(lambda text: re.search(r"OK_WINDOW_PROBE limits ((?:\w+=\w+ )+)exit=0\n[^\0]*oksh> ", text),
                       "the limits", 600)
    return dict(field.split("=") for field in found.group(1).split())


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The window compositor fixture's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New directory for the log, screenshots and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--smp", type=int, default=1, help="QEMU vCPUs")
    parser.add_argument("--timeout", type=float, default=600)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "smp": args.smp,
                    "status": "running"}
    with tempfile.TemporaryDirectory(prefix="ok-winc-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        qmp_path = Path(directory) / "qmp.sock"
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                                args.native_profile, args.smp)
        result["command"] = command
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        guest = Guest(process, out, time.monotonic() + args.timeout)
        try:
            guest.qmp = Qmp(qmp_path, guest.deadline, process)
            guest.wait(lambda text: "OK_DISTRIBUTION boot=complete" in text and "oksh> " in text, "the shell",
                       args.timeout)
            guest.start = len(guest.serial)
            assert process.stdin is not None
            process.stdin.write(b"/bin/window-probe\n")
            process.stdin.flush()
            result.update(run_checks(guest))
            result["limits"] = run_limits(guest)
            result["status"] = "passed"
            smallest = min(screen["pixels"] for screen in result["screens"].values())
            print(f"PASS scope=hardware arch={args.arch} smp={args.smp} display=virtio-gpu0 "
                  f"screens={len(result['screens'])} pixels>={smallest} frames={result['frames']} "
                  f"thirty_frames_ms={result['thirty_frames_ms']} restart=same lock=greeter "
                  f"blanked_ms={result['blanked_ms']} windows={result['limits']['process']}/"
                  f"{result['limits']['desktop']} memory={result['limits']['memory']}", flush=True)
            return 0
        except BaseException as error:
            result["status"] = "failed"
            result["error"] = repr(error)
            if guest.qmp is not None and process.poll() is None:
                try:
                    guest.screen("failed")
                except Exception:  # the first error is the one to report
                    pass
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            (out / "serial.log").write_bytes(guest.serial)
            (out / "result.json").write_text(json.dumps(result, indent=2, default=list) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
