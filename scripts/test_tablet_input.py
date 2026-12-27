#!/usr/bin/env python3
"""Guest gate of absolute pointers (scope=hardware: QEMU emulated devices).

The desktop image (as scripts/test_desktop_apps.py) with a virtio-tablet next
to the seat's virtio-mouse and, on profiles whose drivers reach PCI, a
usb-tablet behind qemu-xhci. The compositor runs wledit; the gate then sends
QMP absolute events and requires, for each tablet:

  axes      the compositor learned both ranges (OK_INPUT_IOC_GET_AXIS);
  pixels    every position moves the pointer to exactly the pixel its value
            scales to: the compositor's presented frame names it and the
            screendump shows the arrow there, corners included;
  click     a button sent before the position of the same event frame presses
            at that position (the compositor's and the client's coordinates);
  wheel     a detent reaches the client;
  relative  the virtio-mouse moves on from the tablet's position and the
            tablet takes over again.

The rescue console keeps the board's first keyboard and mouse, as in the
other seat gates.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile
import traceback

import desktop_session as ds
from qemu_distro import command_for
import test_desktop_apps as desk
from test_display_input import MMIO, USB, read_ppm, seat_devices

AXIS_POSITIONS = 32768  # QEMU's tablets report 0..32767
FRAME = r"OK_COMPOSITOR frame=\d+ [^\n]* pointer={x},{y}\n"
EVENT = r"OK_EDIT ev=\d+ button=272 pressed={down} x={x} y={y}\n"


def tablet_command(qemu: Path, arch: str, kernel: Path, disk: Path, qmp: Path, native_profile: bool) -> list[str]:
    command = command_for(qemu, arch, kernel, disk, "none", native_profile=native_profile)
    command = ["ramfb,id=ramfb0" if item == "ramfb" else item for item in command]
    bus = "device" if arch in MMIO else "pci"
    extra = [*seat_devices(arch), "-device", f"virtio-mouse-{bus},id=seatmouse,display=gpu0",
             "-device", f"virtio-tablet-{bus},id=seattablet,display=gpu0"]
    if arch in USB:
        extra += ["-device", "usb-tablet,bus=xhci.0,id=usbtablet,display=gpu1"]
    command = [command[0], *extra, *command[1:]] if arch in MMIO else [*command, *extra]
    return [*command, "-qmp", f"unix:{qmp},server=on,wait=off"]


def axis_value(pixel: int, extent: int) -> int:
    """The smallest axis value that lands in `pixel` of `extent`."""
    return -(-pixel * AXIS_POSITIONS // extent)


def arrow_errors(image: tuple, x: int, y: int) -> list[str]:
    """The compositor's arrow (hot spot (1,1)) drawn at exactly (x, y)."""
    width, height, pixels = image

    def at(px: int, py: int) -> tuple | None:
        if not (0 <= px < width and 0 <= py < height):
            return None
        offset = (py * width + px) * 3
        return tuple(pixels[offset:offset + 3])

    errors = []
    for (dx, dy), colour in {(-1, -1): (0, 0, 0), (-1, 0): (0, 0, 0), (0, 0): (0, 0, 0), (0, 1): (255, 255, 255),
                             (-1, 1): (0, 0, 0), (1, 1): (0, 0, 0)}.items():
        seen = at(x + dx, y + dy)
        if seen is not None and seen != colour:
            errors.append(f"({x + dx},{y + dy}) is {seen}, not {colour}")
    if at(x - 2, y - 1) == (0, 0, 0) or at(x - 1, y - 2) == (0, 0, 0):
        errors.append("the arrow starts before its tip")
    return errors


def tablet_session(guest: desk.Guest, arch: str) -> dict:
    guest.shell(f"{desk.COMPOSITOR} /bin/wledit /root/tablet.txt")
    guest.until(lambda: "OK_EDIT frame=" in guest.view(), "wledit's first frame")
    guest.settle()
    text = guest.view()
    mode = re.search(r"OK_COMPOSITOR ready [^\n]* mode=(\d+)x(\d+)", text)
    width, height = int(mode.group(1)), int(mode.group(2))
    devices = dict(re.findall(r"OK_COMPOSITOR input index=(\d+) device=(\S+) ", text))
    axes = {(name, int(code)): (int(low), int(high)) for name, code, low, high in re.findall(
        r"OK_COMPOSITOR axis device=(\S+) code=(\d) minimum=(-?\d+) maximum=(-?\d+)\n", text)}
    tablets = sorted({name for name, _ in axes})
    virtio = [name for name in tablets if name.startswith("virtio-input")]
    if len(virtio) != 1 or ("usb-tablet0" in tablets) != (arch in USB) or \
            any(axes.get((name, code)) != (0, AXIS_POSITIONS - 1) for name in tablets for code in (0, 1)):
        raise RuntimeError(f"absolute devices {tablets} with axes {axes} among {devices}")
    window = desk.session_window(text, "editor")
    result = {"mode": [width, height], "devices": sorted(devices.values()), "tablets": tablets, "points": {}}

    def abs_events(x: int, y: int) -> list[dict]:
        return [{"type": "abs", "data": {"axis": "x", "value": axis_value(x, width)}},
                {"type": "abs", "data": {"axis": "y", "value": axis_value(y, height)}}]

    def button(name: str, down: bool) -> dict:
        return {"type": "btn", "data": {"down": down, "button": name}}

    def expect(pattern: str, count: int, what: str) -> None:
        guest.until(lambda: len(re.findall(pattern, guest.view())) > count, what)

    def seen(pattern: str) -> int:
        return len(re.findall(pattern, guest.view()))

    for console, device in [("gpu0", virtio[0])] + ([("gpu1", "usb-tablet0")] if arch in USB else []):
        for index, (x, y) in enumerate(((1, 1), (width - 1, 1), (1, height - 1), (width - 1, height - 1),
                                        (width // 3, 7), (window["x"] + 11, window["y"] - 9))):
            pattern = FRAME.format(x=x, y=y)
            before = seen(pattern)
            guest.qmp.command("input-send-event", device=console, events=abs_events(x, y))
            expect(pattern, before, f"{device}: the pointer at {x},{y}")
            dump = guest.screendump(f"{device}-{index}")
            errors = arrow_errors(read_ppm(dump), x, y)
            if errors:
                raise RuntimeError(f"{device} at {x},{y}: {errors}")
            result["points"].setdefault(device, []).append([x, y])
        # The button first, then the position, in one device frame.
        cx, cy = 97, 171
        x, y = window["x"] + cx, window["y"] + cy
        for down in (1, 0):
            pattern = EVENT.format(down=down, x=cx, y=cy)
            before = seen(pattern)
            guest.qmp.command("input-send-event", device=console, events=[button("left", bool(down)), *abs_events(x, y)])
            expect(pattern, before, f"{device}: the client's button at {cx},{cy}")
            if not re.search(rf"OK_COMPOSITOR input=button code=272 state={down} focus=\d+ x={x} y={y}\n", guest.view()):
                raise RuntimeError(f"{device}: the compositor pressed elsewhere")
        wheel = rf"OK_EDIT ev=\d+ wheel=-?\d+ x={cx} y={cy}\n"
        before = seen(wheel)
        guest.qmp.command("input-send-event", device=console, events=[button("wheel-down", True)])
        guest.qmp.command("input-send-event", device=console, events=[button("wheel-down", False)])
        expect(wheel, before, f"{device}: the wheel")
        # The relative mouse goes on from the tablet's position.
        pattern = FRAME.format(x=x - 7, y=y + 5)
        before = seen(pattern)
        guest.pointer(-7, 5)
        expect(pattern, before, f"the mouse after {device}")
    guest.tap("q", "ctrl")
    return result | desk.end_session(guest, "OK_EDIT exit=0")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The distribution's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.ext4.img with the desktop staged")
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs, screendumps and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=600)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running"}
    guest = None
    status = 1
    desk.guest_command = tablet_command
    with tempfile.TemporaryDirectory(prefix="ok-tablet-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        try:
            guest = desk.Guest(args, disk, Path(directory) / "qmp.sock", out, "tablet")
            result["command"] = guest.command
            result["storage"] = desk.boot(guest)
            result["session"] = tablet_session(guest, args.arch)
            result["status"] = "passed"
            session = result["session"]
            print(f"PASS scope=hardware arch={args.arch} tablets={','.join(session['tablets'])} "
                  f"pixels={sum(map(len, session['points'].values()))} click=frame wheel=pass relative=pass", flush=True)
            status = 0
        except BaseException as error:
            result.update(status="failed", error=repr(error), traceback=traceback.format_exc())
            print(f"FAIL arch={args.arch}: {error}", flush=True)
        finally:
            if guest is not None:
                guest.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
    return status


if __name__ == "__main__":
    sys.exit(main())
