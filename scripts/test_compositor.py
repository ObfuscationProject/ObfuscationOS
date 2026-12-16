#!/usr/bin/env python3
"""Run the Wayland compositor (WT3.2) in a QEMU guest on seat0 and check
frames, input round trips and growing wl_shm pools end to end.

The guest boots the compositor fixture image (tools/package_compositor_fixture.py:
the distribution with /bin/compositor, /bin/wlprobe and /bin/wlgrow in its
boot archive) with a virtio-gpu, a seat keyboard and a seat mouse bound to
the GPU's console (so QMP events reach exactly them), and, as in
scripts/test_display_input.py, the board's other displays and input devices.
The compositor (static musl, Linux personality) takes the seat0 lease itself,
allocates the dumb buffer it composes into and runs libwayland's epoll event
loop. On the serial shell the harness runs two sessions:

    /bin/compositor --exit-with-client -- /bin/wlprobe
    /bin/compositor --exit-with-client -- /bin/wlgrow

Session 1 (wlprobe, a sealed pool): for patterns A, B and C, the client's
digest, the digest this script computes from the pattern and the
compositor's digest of the window in the frame it presented are equal, and
the QMP screendump shows the pattern inside the window and the background
outside; KEY_A (wl_keyboard), a pointer motion and BTN_LEFT (wl_pointer) and
KEY_ESC travel kernel -> compositor -> wlprobe.

Session 2 (wlgrow, an unsealed memfd pool that grows with ftruncate and
wl_shm_pool.resize, the compositor following with mremap): the same checks
for patterns D, E and F, each in a buffer of the grown part, advanced by
KEY_SPACE; the third pool size is no multiple of the page.

Both sessions must end with the client and the compositor exiting 0 and the
lease released. scope=hardware here means emulated QEMU devices driven by
the guest; no physical machine is involved.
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

SESSIONS = (b"/bin/compositor --exit-with-client -- /bin/wlprobe\n",
            b"/bin/compositor --exit-with-client -- /bin/wlgrow\n")
BACKGROUND = (0x20, 0x30, 0x40)  # apps/compositor/main.c default
BORDER = 0x00ffffff
# apps/wlprobe/pattern.h: quadrants TL, TR, BL, BR per pattern.
PATTERNS = {
    "A": (0x00ff0000, 0x0000ff00, 0x000000ff, 0x00ffff00),
    "B": (0x0000ffff, 0x00ff00ff, 0x00808080, 0x00ff8000),
    "C": (0x00800000, 0x00008000, 0x00000080, 0x00808000),
    "D": (0x00ff8080, 0x0080ff80, 0x008080ff, 0x00ffff80),
    "E": (0x00404040, 0x00c0c0c0, 0x00ff00c0, 0x0000c0ff),
    "F": (0x00a0a000, 0x0000a0a0, 0x00a000a0, 0x00602000),
}
FAILURES = (b"OK_TEST_FAIL ", b"OK_COMPOSITOR fail=", b"OK_WL_CLIENT fail=", b"OK_WL_GROW fail=", b"state=failed")


def pattern_pixel(pattern: str, x: int, y: int, width: int, height: int) -> int:
    if x < 4 or y < 4 or x + 4 >= width or y + 4 >= height:
        return BORDER
    quadrant = (0 if y < height // 2 else 2) + (0 if x < width // 2 else 1)
    return PATTERNS[pattern][quadrant]


def pattern_digest(pattern: str, width: int, height: int) -> int:
    """apps/seatbridge/protocol.h: FNV-1a over 0x00RRGGBB as four little-endian bytes."""
    hash_value = 0x811C9DC5
    for y in range(height):
        for x in range(width):
            pixel = pattern_pixel(pattern, x, y, width, height) & 0x00FFFFFF
            for shift in (0, 8, 16, 24):
                hash_value ^= (pixel >> shift) & 0xFF
                hash_value = (hash_value * 0x01000193) & 0xFFFFFFFF
    return hash_value


def rgb(pixel: int) -> tuple[int, int, int]:
    return ((pixel >> 16) & 0xFF, (pixel >> 8) & 0xFF, pixel & 0xFF)


def check_screendump(path: Path, pattern: str, window: dict, mode: tuple[int, int]) -> dict:
    width, height, pixels = read_ppm(path)
    if (width, height) != mode:
        raise RuntimeError(f"{path.name} is {width}x{height}, expected {mode[0]}x{mode[1]}")

    def at(x: int, y: int) -> tuple[int, int, int]:
        offset = (y * width + x) * 3
        return tuple(pixels[offset:offset + 3])

    x0, y0, w, h = window["x"], window["y"], window["width"], window["height"]
    samples = {"top_left": (x0 + w // 4, y0 + h // 4), "top_right": (x0 + 3 * w // 4, y0 + h // 4),
               "bottom_left": (x0 + w // 4, y0 + 3 * h // 4), "bottom_right": (x0 + 3 * w // 4, y0 + 3 * h // 4)}
    found = {name: at(*point) for name, point in samples.items()}
    expected = {name: rgb(colour) for name, colour in zip(samples, PATTERNS[pattern])}
    border = at(x0 + 1, y0 + 1)
    background = at(max(0, x0 // 2), max(0, y0 // 2))
    if found != expected:
        raise RuntimeError(f"{path.name}: window shows {found}, expected pattern {pattern} {expected}")
    if border != rgb(BORDER) or background != BACKGROUND:
        raise RuntimeError(f"{path.name}: border {border} / background {background} differ from "
                           f"{rgb(BORDER)} / {BACKGROUND}")
    return {"size": [width, height], "quadrants": found, "border": border, "background": background}


FRAME = re.compile(r"OK_COMPOSITOR frame=(\d+) sequence=(\d+) rect=(\d+),(\d+),(\d+)x(\d+) "
                   r"rect_digest=0x([0-9a-f]{8}) frame_digest=0x([0-9a-f]{8})")
CLIENT_FRAME = re.compile(r"OK_WL_(?:CLIENT|GROW) frame=(\d+) pattern=([A-F]) size=(\d+)x(\d+)"
                          r"(?: offset=(\d+))? digest=0x([0-9a-f]{8})")


def frame_checks(transcript: str, pattern: str, window: dict) -> dict:
    """The digest chain for the client frame that drew `pattern`."""
    client = [m for m in CLIENT_FRAME.finditer(transcript) if m.group(2) == pattern]
    if not client:
        raise RuntimeError(f"no client frame with pattern {pattern}")
    size = (int(client[-1].group(3)), int(client[-1].group(4)))
    if size != (window["width"], window["height"]):
        raise RuntimeError(f"client frame size {size} differs from the mapped window")
    client_digest = int(client[-1].group(6), 16)
    expected = pattern_digest(pattern, *size)
    if client_digest != expected:
        raise RuntimeError(f"client digest {client_digest:08x} differs from the pattern's {expected:08x}")
    frames = [m for m in FRAME.finditer(transcript) if int(m.group(7), 16) == expected]
    if not frames:
        raise RuntimeError(f"no presented frame shows pattern {pattern} (digest {expected:08x})")
    frame = frames[0]
    rect = tuple(int(frame.group(i)) for i in range(3, 7))
    if rect != (window["x"], window["y"], window["width"], window["height"]):
        raise RuntimeError(f"frame rectangle {rect} differs from the mapped window")
    record = {"pattern": pattern, "expected_digest": f"0x{expected:08x}", "client_digest": f"0x{client_digest:08x}",
              "compositor_frame": int(frame.group(1)), "vblank_sequence": int(frame.group(2)),
              "rect_digest": f"0x{frame.group(7)}", "frame_digest": f"0x{frame.group(8)}"}
    if client[-1].group(5) is not None:
        record["pool_offset"] = int(client[-1].group(5))
    return record


def guest_command(qemu: Path, arch: str, kernel: Path, disk: Path, qmp: Path, native_profile: bool) -> list[str]:
    command = command_for(qemu, arch, kernel, disk, "none", native_profile=native_profile)
    command = ["ramfb,id=ramfb0" if item == "ramfb" else item for item in command]
    bus = "device" if arch in MMIO else "pci"
    # The seat mouse is bound to the GPU console like the seat keyboard, so
    # QMP pointer events sent to gpu0 reach it and no other mouse.
    extra = [*seat_devices(arch), "-device", f"virtio-mouse-{bus},id=seatmouse,display=gpu0"]
    command = [command[0], *extra, *command[1:]] if arch in MMIO else [*command, *extra]
    return [*command, "-qmp", f"unix:{qmp},server=on,wait=off"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The compositor fixture's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New directory for the log, screendumps and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=360)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    serial = bytearray()
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running"}
    with tempfile.TemporaryDirectory(prefix="ok-comp-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        qmp_path = Path(directory) / "qmp.sock"
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                                args.native_profile)
        result["command"] = command
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        assert process.stdin is not None and process.stdout is not None
        deadline = time.monotonic() + args.timeout

        def receive_until(predicate, what: str):
            while not predicate():
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"timeout waiting for {what}")
                readable, _, _ = select.select([process.stdout], [], [], 0.1)
                if not readable:
                    continue
                chunk = os.read(process.stdout.fileno(), 4096)
                if not chunk:
                    raise RuntimeError(f"QEMU exited while waiting for {what}")
                serial.extend(chunk)
                for bad in FAILURES:
                    if bad in serial:
                        raise RuntimeError(f"guest failure marker {bad.decode().strip()}")

        start = 0

        def view() -> str:
            return client_view(bytes(serial[start:])).decode(errors="replace").replace("\r", "")

        def client_line(pattern: str):
            # A whole line: the serial console delivers it in pieces.
            return re.search(rf"OK_WL_(?:CLIENT|GROW) frame=\d+ pattern={pattern} size=\d+x\d+(?: offset=\d+)? "
                             rf"digest=0x[0-9a-f]{{8}}\n", view())

        try:
            qmp = Qmp(qmp_path, deadline)
            receive_until(lambda: b"OK_SYSTEM_GUI boot=complete" in serial and b"oksh> " in serial, "the shell")
            result["sessions"] = []
            for index, command_line in enumerate(SESSIONS):
                start = len(serial)
                process.stdin.write(command_line)
                process.stdin.flush()
                session = {"command": command_line.decode().strip(), "frames": {}, "screendumps": {}}
                result["sessions"].append(session)
                grow = index == 1
                first = "D" if grow else "A"
                receive_until(lambda: client_line(first) is not None, f"the first frame of session {index + 1}")
                transcript = view()
                lease = re.search(r"OK_COMPOSITOR seat lease=pass generation=(\d+) display=(\S+) node=(\S+) "
                                  r"mode=(\d+)x(\d+) pitch=\d+ refresh_mhz=\d+ inputs=(\d+)", transcript)
                if not lease or lease.group(2) != "virtio-gpu0":
                    raise RuntimeError(f"the compositor did not lease virtio-gpu0: {lease.group(0) if lease else 'no lease line'}")
                mode = (int(lease.group(4)), int(lease.group(5)))
                inputs = re.findall(r"OK_COMPOSITOR input index=\d+ device=(\S+) node=(\S+) capabilities=0x[0-9a-f]+",
                                    transcript)
                mapped = re.search(r"OK_COMPOSITOR toplevel=mapped surface=\d+ title=(wlprobe|wlgrow) app_id=\S+ "
                                   r"x=(\d+) y=(\d+) width=(\d+) height=(\d+)", transcript)
                if not mapped:
                    raise RuntimeError("the compositor did not map the client's toplevel")
                window = dict(zip(("x", "y", "width", "height"), map(int, mapped.groups()[1:])))
                session.update({"lease": {"display": lease.group(2), "node": lease.group(3), "mode": list(mode),
                                          "generation": int(lease.group(1))},
                                "inputs": [{"device": d, "node": n} for d, n in inputs], "window": window})
                if not {"virtio-input0", "virtio-input1"} <= {d for d, _ in inputs}:
                    raise RuntimeError(f"the seat keyboard and mouse (virtio-input0/1) are not both open: {inputs}")

                def verify(pattern: str):
                    session["frames"][pattern] = frame_checks(view(), pattern, window)
                    time.sleep(0.3)  # the flush has completed; let QEMU refresh the console surface
                    dump = out / f"virtio-gpu0-{pattern}.ppm"
                    qmp.command("screendump", filename=str(dump), device="gpu0")
                    session["screendumps"][pattern] = check_screendump(dump, pattern, window, mode)

                def key(qcode, down):
                    return {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}

                def tap(qcode):
                    for down in (True, False):
                        qmp.command("input-send-event", device="gpu0", events=[key(qcode, down)])

                verify(first)
                if not grow:
                    tap("a")
                    receive_until(lambda: client_line("B") is not None, "wlprobe's pattern B after KEY_A")
                    text = view()
                    if "OK_COMPOSITOR input=key code=30 state=1" not in text or "OK_WL_CLIENT key=30 state=1" not in text:
                        raise RuntimeError("KEY_A did not travel compositor -> wlprobe")
                    session["keyboard"] = {"code": 30}
                    verify("B")
                    qmp.command("input-send-event", device="gpu0",
                                events=[{"type": "rel", "data": {"axis": "x", "value": 6}},
                                        {"type": "rel", "data": {"axis": "y", "value": 4}}])
                    receive_until(lambda: "OK_WL_CLIENT pointer=motion" in view(), "wl_pointer motion at wlprobe")
                    for down in (True, False):
                        qmp.command("input-send-event", device="gpu0",
                                    events=[{"type": "btn", "data": {"down": down, "button": "left"}}])
                    receive_until(lambda: client_line("C") is not None, "wlprobe's pattern C after BTN_LEFT")
                    text = view()
                    motion = re.search(r"OK_WL_CLIENT pointer=motion x=(-?\d+) y=(-?\d+)", text)
                    if not re.search(r"OK_COMPOSITOR input=button code=272 state=1 focus=[1-9]", text) or \
                            not re.search(r"OK_WL_CLIENT button=272 state=1", text) or not motion:
                        raise RuntimeError("the pointer motion and BTN_LEFT did not travel compositor -> wlprobe")
                    session["pointer"] = {"button": 272, "motion": [int(motion.group(1)), int(motion.group(2))]}
                    verify("C")
                else:
                    for pattern in ("E", "F"):
                        tap("spc")
                        receive_until(lambda: client_line(pattern) is not None, f"wlgrow's pattern {pattern}")
                        verify(pattern)
                    text = view()
                    sizes = [int(size) for size in re.findall(r"OK_WL_GROW pool=(?:created|grown) size=(\d+)", text)]
                    if "sealed=no" not in text or len(sizes) != 3 or sizes[2] % 4096 == 0 or sizes != sorted(sizes):
                        raise RuntimeError(f"wlgrow's pool did not grow unsealed in three steps: {sizes}")
                    session["pool_sizes"] = sizes
                tap("esc")
                receive_until(lambda: re.search(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n", view())
                              is not None, f"the end of session {index + 1}")
                text = view()
                release = re.search(r"OK_COMPOSITOR release=(\S+) presents=(\d+)", text)
                client_exit = "OK_WL_GROW exit=0" if grow else "OK_WL_CLIENT exit=0"
                if not release or release.group(1) != "pass" or client_exit not in text or \
                        not re.search(r"OK_COMPOSITOR exit=0 client_exit=0 frames=\d+", text):
                    raise RuntimeError(f"unclean end of session {index + 1}: {release.group(0) if release else 'no release'}")
                session["presents"] = int(release.group(2))
                receive_until(lambda: view().rfind("oksh> ") > view().find("OK_COMPOSITOR exit="), "the prompt")
            result["status"] = "passed"
            first, second = result["sessions"]
            print(f"PASS scope=hardware arch={args.arch} display=virtio-gpu0 mode={first['lease']['mode'][0]}x"
                  f"{first['lease']['mode'][1]} frames=A,B,C,D,E,F keyboard=pass pointer=pass "
                  f"pool_sizes={','.join(map(str, second['pool_sizes']))} presents={first['presents']}+{second['presents']}",
                  flush=True)
            return 0
        except BaseException as error:
            result["status"] = "failed"
            result["error"] = repr(error)
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            end = time.monotonic() + 1.0
            while process.poll() is None and time.monotonic() < end:
                readable, _, _ = select.select([process.stdout], [], [], 0.1)
                if readable:
                    chunk = os.read(process.stdout.fileno(), 4096)
                    if not chunk:
                        break
                    serial.extend(chunk)
            if process.poll() is not None:
                serial.extend(process.stdout.read() or b"")
                result["qemu_exit"] = process.returncode
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            (out / "serial.log").write_bytes(serial)
            (out / "result.json").write_text(json.dumps(result, indent=2, default=list) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
