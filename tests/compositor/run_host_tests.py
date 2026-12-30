#!/usr/bin/env python3
"""Hosted model test of the WT3.2 Wayland stack (scope=model).

  run_host_tests.py --archives DIR --output NEW_DIR [--cc CC] [--sanitize]
                    [--scanner DIR] [--fonts DIR] [--musl-x86_64 BUILD_DIR] [--seeds N]

Builds wayland-scanner, libwayland, pixman, libxkbcommon, the compositor
(linked with the in-memory seat backend, tests/compositor/backend_fake.c),
wlprobe and wlgrow with the host C compiler, from the pinned archives, stages
the xkeyboard-config subset, then runs:

  repaint     tests/compositor/repaint_tests.c: random clients, input, locks
              and task list actions on the compositor in one process; the
              repaint of the damage must equal a repaint of everything. The
              seeds are fixed; --seeds N runs N of them (40), and a failed one
              alone with `repaint_tests XKB_ROOT FONT_DIR --first SEED --seeds 1
              --trace`;
  session     compositor -> wlprobe with scripted input (KEY_A, motion,
              BTN_LEFT, wheel): the digest chain and the dumped frames for
              patterns A, B and C, then the feature sequence the guest gate
              runs (scripts/compositor_features.py: keymap, Shift+A, key
              repeat, cursor surface, decorations, partial damage, popup,
              subsurface, move, resize), then KEY_ESC and clean exits;
  grow        compositor -> wlgrow: an unsealed pool grown twice (the third
              size no multiple of the page) with wl_shm_pool.resize, which
              libwayland's server follows with mremap; patterns D, E and F;
  tablet      an absolute device next to the relative mouse: every position
              hits the pixel its value scales to (the marker's pointer and
              the arrow in the dumped frame), a button reported before the
              position of its frame lands at that position, a press that
              an unplugged tablet leaves is cancelled, the wheel,
              relative motion continuing from the tablet's position, and a
              window drag that ends with the device that started it;
  title       (with --fonts, a tools/build_desktop.py fonts output) the title
              in the server-side frame, in the space between its border and its
              boxes; a frame without fonts has none;
  lost        the vblank of wlgrow's second frame never comes: the present
              watchdog's repaint delivers the frame's callback;
  revocation  a revoked lease: the compositor stops with status 3 and
              reports release=revoked;
  text-input  two applications and an input-method engine
              (tests/compositor/text_client.c): activation with the focus,
              never for a password, preedit, commit and deletion, the keyboard
              grab and virtual keyboard, the candidate popup's place;
  clipboard   several raw clients (tests/compositor/clip_client.c) on one
              compositor: offers follow the keyboard focus, text passes
              between two clients, forged, stale and other clients' serials
              are refused, a replaced source is cancelled and its offers die,
              a source that stalls, hangs, exits on request or is destroyed
              leaves the others and the compositor working, protocol errors
              for reused sources and drag-and-drop requests on selections, a
              refused drag, and a withheld (locked) selection;
  sessions    the session mode (tests/compositor/hosted_session.py): a fake
              sessiond runs scripts/compositor_session.py's scenario (greeter,
              peers of a wrong uid, layers, task list, overlay, LOCK, a lost
              control connection, a second session, END, idle time), and LOCK
              waits for a frame without the session to be presented;
  descriptors a flood of connections beyond the compositor's descriptor limit;
  seatd       the session mode against a scripted seatd: a late start, ENABLE,
              DISABLE with a key held, a busy seat, the rescue chord, a new
              seatd, malformed input;
  musl        (with --musl-x86_64) the session and grow scenarios again with
              the cross-built static musl x86_64 wlprobe and wlgrow from
              tools/build_compositor.py, which the host kernel can execute
              (the musl compositor needs seat0 and runs only in a guest).

This runs no guest and no kernel code; QEMU evidence is the guest gate's.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import select
import shutil
import signal
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from compositor_features import (KNOWN_REPORT, Driver, Image, check_window_image, frame_checks,  # noqa: E402
                                 MAPPED, run_features)
import hosted_lock_input
import hosted_session  # noqa: E402

MODE = (640, 480)
BACKGROUND = (0x20, 0x30, 0x40)
NO_FONTS = Path("/nonexistent")
XKB_ROOT = Path("/nonexistent")  # set from the host build's staged share/X11/xkb in main()


def run(command: list[str], log: Path, **kwargs) -> None:
    with log.open("a") as stream:
        stream.write("$ " + " ".join(map(str, command)) + "\n")
        stream.flush()
        subprocess.run(command, check=True, stdout=stream, stderr=subprocess.STDOUT, **kwargs)


def read_ppm(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    fields = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
    if not fields:
        raise ValueError(f"{path} is not an 8-bit PPM")
    return int(fields.group(1)), int(fields.group(2)), data[fields.end():]


def dump_image(path: Path) -> Image:
    width, height, pixels = read_ppm(path)
    if (width, height) != MODE:
        raise AssertionError(f"{path.name} is {width}x{height}")
    return Image(width, height, pixels)


def check_dump(path: Path, pattern: str, window: dict, decorated: bool, pointer: list | None) -> dict:
    cursor = (pointer[0] - 5, pointer[1] - 5, pointer[0] + 20, pointer[1] + 20) if pointer else None
    record = check_window_image(dump_image(path), pattern, window, decorated, cursor)
    if dump_image(path).at(0, 0) != BACKGROUND:
        raise AssertionError(f"{path.name}: background {dump_image(path).at(0, 0)}")
    return record


class Host(Driver):
    """The feature sequence's input and images through the fake backend."""

    def __init__(self, session: "Session"):
        self.session = session

    def key(self, name: str, down: bool) -> None:
        from compositor_features import KEY
        self.session.send(f"key {KEY[name]} {1 if down else 0}")

    def rel(self, dx: int, dy: int) -> None:
        self.session.send(f"rel {dx} {dy}")

    def button(self, down: bool) -> None:
        self.session.send(f"button 272 {1 if down else 0}")

    def view(self) -> str:
        return self.session.text()

    def wait(self, pattern: str, what: str, timeout: float = 30.0):
        try:
            return self.session.until(pattern, timeout)
        except AssertionError as error:
            raise AssertionError(f"{what}: {error}") from None

    def image(self, name: str, sequence):
        if sequence is None:
            return None
        path = self.session.work / "dump" / f"frame-{sequence}.ppm"
        deadline = time.monotonic() + 5
        while not path.is_file() and time.monotonic() < deadline:
            time.sleep(0.05)
        return dump_image(path)


class Session:
    """The compositor with the fake seat, a FIFO for input and a dump directory."""

    def __init__(self, work: Path, compositor: Path, client: Path, env_extra: dict | None = None,
                 fonts: Path = NO_FONTS):
        self.work = work
        work.mkdir(parents=True)
        (work / "dump").mkdir()
        self.fifo = work / "input"
        os.mkfifo(self.fifo)
        self.keep = os.open(self.fifo, os.O_RDWR | os.O_NONBLOCK)  # the FIFO never reports EOF
        env = dict(os.environ, COMPOSITOR_FAKE_INPUT=str(self.fifo), COMPOSITOR_FAKE_DUMP=str(work / "dump"),
                   COMPOSITOR_FAKE_MODE=f"{MODE[0]}x{MODE[1]}", **(env_extra or {}))
        env.pop("WAYLAND_DISPLAY", None)
        self.process = subprocess.Popen(
            [str(compositor), "--runtime-dir", str(work / "xdg"), "--xkb-root", str(XKB_ROOT),
             "--font-dir", str(fonts), "--exit-with-client", "--", str(client)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=work)
        self.output = bytearray()

    def text(self) -> str:
        return self.output.decode(errors="replace")

    def until(self, pattern: str, timeout: float = 20) -> re.Match:
        deadline = time.monotonic() + timeout
        while True:
            match = re.search(pattern, self.text())
            if match:
                return match
            if time.monotonic() > deadline:
                raise AssertionError(f"timeout waiting for {pattern!r}")
            readable, _, _ = select.select([self.process.stdout], [], [], 0.1)
            if readable:
                chunk = os.read(self.process.stdout.fileno(), 65536)
                if not chunk and self.process.poll() is not None:
                    raise AssertionError(f"session ended while waiting for {pattern!r}")
                self.output.extend(chunk)

    def send(self, *lines: str) -> None:
        os.write(self.keep, "".join(line + "\n" for line in lines).encode())

    def finish(self, timeout: float = 20) -> int:
        try:
            code = self.process.wait(timeout=timeout)
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait()
            self.output.extend(self.process.stdout.read() or b"")
            os.close(self.keep)
            (self.work / "output.txt").write_bytes(self.output)
        return code


def scenario_session(work: Path, compositor: Path, client: Path) -> dict:
    session = Session(work, compositor, client)
    try:
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=A size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        mapped = session.until(MAPPED.pattern + r"\n")
        window = {"surface": int(mapped.group(1)), "x": int(mapped.group(3)), "y": int(mapped.group(4)),
                  "width": int(mapped.group(5)), "height": int(mapped.group(6))}
        if mapped.group(7) != "server":
            raise AssertionError("wlprobe's window is not decorated by the compositor")
        frames = {"A": frame_checks(session.text(), "A", window)}
        session.send("key 30 1", "key 30 0")
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=B size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        frames["B"] = frame_checks(session.text(), "B", window)
        # The next command releases present only once wlprobe has the motion.
        session.send("block-present", "rel 6 4")
        session.until(r"OK_FAKE presenting")
        session.until(r"OK_WL_CLIENT pointer=motion x=166 y=124")
        session.send("button 272 1", "button 272 0")
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=C size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        frames["C"] = frame_checks(session.text(), "C", window)
        session.send("wheel 1")
        session.until(r"OK_WL_CLIENT axis=0 value=-10")
        features = run_features(Host(session), window, [MODE[0] // 2 + 6, MODE[1] // 2 + 4])
        session.send("key 1 1", "key 1 0")
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        code = session.finish()
    text = session.text()
    for required in ("OK_WL_CLIENT key=30 state=1 sym=0x61", "OK_COMPOSITOR input=key code=30 state=1 focus=1",
                     "OK_WL_CLIENT button=272 state=1", "OK_WL_CLIENT keyboard=enter",
                     "OK_WL_CLIENT pointer=enter x=160 y=120", "OK_WL_CLIENT exit=0",
                     "OK_COMPOSITOR exit=0 client_exit=0", "OK_COMPOSITOR release=pass"):
        if required not in text:
            raise AssertionError(f"missing marker: {required}")
    check_reaped(text)
    if code != 0:
        raise AssertionError(f"the compositor exited {code}")
    for pattern, record in frames.items():
        record["image"] = check_dump(work / "dump" / f"frame-{record['vblank_sequence']}.ppm", pattern, window, True,
                                     record["pointer"])
    return {"window": window, "frames": frames, "features": features}


def check_reaped(text: str) -> None:
    spawned = re.search(r"OK_COMPOSITOR client=spawned pid=(\d+)", text)
    if not spawned or not re.search(rf"OK_COMPOSITOR sigchld=signalfd pid={spawned.group(1)} status=0\n", text):
        raise AssertionError("the client was not reaped through the signalfd SIGCHLD source")


def scenario_grow(work: Path, compositor: Path, client: Path) -> dict:
    session = Session(work, compositor, client)
    frames = {}
    try:
        line = r"OK_WL_GROW frame=\d+ pattern={} size=\d+x\d+ offset=\d+ digest=0x[0-9a-f]{{8}}\n"
        session.until(line.format("D"))
        mapped = session.until(MAPPED.pattern + r"\n")
        window = {"surface": int(mapped.group(1)), "x": int(mapped.group(3)), "y": int(mapped.group(4)),
                  "width": int(mapped.group(5)), "height": int(mapped.group(6))}
        if mapped.group(7) != "client":
            raise AssertionError("wlgrow asked for no decorations")
        frames["D"] = frame_checks(session.text(), "D", window)
        session.send("retire")
        for pattern in ("E", "F"):
            session.send("key 57 1", "key 57 0")
            session.until(line.format(pattern))
            frames[pattern] = frame_checks(session.text(), pattern, window)
        session.send("key 1 1", "key 1 0")
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        code = session.finish()
    text = session.text()
    refused = re.findall(r"OK_FAKE refused frame=(\d+) pending=(\d+)", text)
    if (len(refused) != 2 or refused[0] != refused[1] or refused[0][1] != "0" or
            "present=watchdog" in text or "fail=present" in text):
        raise AssertionError(f"refused presents must leave the frame idle: {refused}")
    sizes = [int(size) for size in re.findall(r"OK_WL_GROW pool=(?:created|grown) size=(\d+)", text)]
    if "sealed=no" not in text or len(sizes) != 3 or sizes[2] % 4096 == 0:
        raise AssertionError(f"pool did not grow unsealed in three steps: {sizes}")
    if "OK_WL_GROW exit=0" not in text or "OK_COMPOSITOR exit=0 client_exit=0" not in text or code != 0:
        raise AssertionError(f"unclean wlgrow session (exit {code})")
    check_reaped(text)
    for pattern, record in frames.items():
        record["image"] = check_dump(work / "dump" / f"frame-{record['vblank_sequence']}.ppm", pattern, window, False,
                                     record["pointer"])
    return {"window": window, "frames": frames, "pool_sizes": sizes}


def tablet_value(pixel: int, extent: int) -> int:
    """The smallest value of a 0..32767 axis that lands in `pixel`."""
    return -(-pixel * 32768 // extent)


def arrow_tip(path: Path, x: int, y: int) -> None:
    """The built-in arrow with its hot spot (1,1) at (x, y): its tip is black
    and the pixels above and left of the tip are not."""
    image = dump_image(path)
    x, y = x - 1, y - 1
    if image.at(x, y) != (0, 0, 0):
        raise AssertionError(f"{path.name}: no cursor tip at {x},{y}: {image.at(x, y)}")
    for ox, oy in ((-1, 0), (0, -1)):
        if x + ox >= 0 and y + oy >= 0 and image.at(x + ox, y + oy) == (0, 0, 0):
            raise AssertionError(f"{path.name}: the cursor starts before {x},{y}")


def scenario_tablet(work: Path, compositor: Path, client: Path) -> dict:
    session = Session(work, compositor, client)
    points = {}

    def pointer_at(x: int, y: int) -> int:
        frame = session.until(rf"OK_COMPOSITOR frame=\d+ sequence=(\d+) [^\n]* pointer={x},{y}\n")
        return int(frame.group(1))

    def move(x: int, y: int) -> None:
        session.send(f"abs {tablet_value(x, MODE[0])} {tablet_value(y, MODE[1])}")

    try:
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=A size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        mapped = session.until(MAPPED.pattern + r"\n")
        left, top = int(mapped.group(3)), int(mapped.group(4))
        # Outside the window, where the compositor's own arrow shows.
        for x, y in ((1, 1), (37, 411), (639, 1), (1, 479), (639, 479), (100, 37)):
            move(x, y)
            points[f"{x},{y}"] = pointer_at(x, y)
        # One frame with the button first: the press lands in the window.
        x, y = left + 41, top + 57
        session.send(f"absbutton {tablet_value(x, MODE[0])} {tablet_value(y, MODE[1])} 272 1")
        session.until(rf"OK_COMPOSITOR input=button code=272 state=1 focus=\d+ x={x} y={y}\n")
        session.until(r"OK_WL_CLIENT pointer=enter x=41 y=57")
        session.until(r"OK_WL_CLIENT button=272 state=1")
        session.send(f"absbutton {tablet_value(x, MODE[0])} {tablet_value(y, MODE[1])} 272 0")
        session.until(r"OK_WL_CLIENT button=272 state=0")
        # The tablet is unplugged with the button down: the client gets the
        # pointer taken away, never a release, and the next click is whole.
        press = f"absbutton {tablet_value(x, MODE[0])} {tablet_value(y, MODE[1])} 272"
        session.send(f"{press} 1", "unplug", f"{press} 0", f"{press} 1", f"{press} 0")
        session.until(r"OK_COMPOSITOR input=loss device=fake-tablet0 driver_dropped=\d+ seat_dropped=0\n")
        session.until(r"(?s)(?:OK_WL_CLIENT button=272 state=1.*){3}OK_WL_CLIENT button=272 state=0")
        seen = re.findall(r"OK_WL_CLIENT (?:pointer=(enter)|button=272 state=([01]))", session.text())
        if [enter or state for enter, state in seen][-6:] != ["1", "0", "1", "enter", "1", "0"]:
            raise AssertionError(f"an unplugged tablet's press ended as {seen}")
        session.send("abswheel -1")
        session.until(r"OK_WL_CLIENT axis=0 value=10")
        # The relative mouse goes on from there, then the tablet takes over again.
        session.send("rel -3 9")
        session.until(r"OK_WL_CLIENT pointer=motion x=38 y=66")
        move(left + 5, top + 6)
        session.until(r"OK_WL_CLIENT pointer=motion x=5 y=6")
        # A digitizer's contact is the primary button, its tool codes nothing.
        presses = session.text().count("OK_WL_CLIENT button=272 state=1")
        session.send("button 325 1", "button 330 1", "button 330 0", "button 325 0")
        session.until(rf"(?s)(?:OK_WL_CLIENT button=272 state=1.*){{{presses + 1}}}OK_WL_CLIENT button=272 state=0")
        if "button=325" in session.text() or "button=330" in session.text():
            raise AssertionError("a digitizer tool code reached the client")
        # A window drag is its first press': the mouse holds the same button,
        # and still the drag ends with the tablet, but not one of the mouse's.
        x, y = left + 41, top - 10
        press = f"absbutton {tablet_value(x, MODE[0])} {tablet_value(y, MODE[1])} 272"
        session.send(f"{press} 1", "button 272 1", "rel 8 4", "unplug", "rel 8 4", "button 272 0")
        session.until(rf"OK_COMPOSITOR toplevel=moved surface=\d+ x={left + 8} y={top + 4}\n")
        session.send(f"{press} 0", "button 272 1", f"{press} 1", "unplug", "rel 5 6", "button 272 0")
        session.until(rf"OK_COMPOSITOR toplevel=moved surface=\d+ x={left + 13} y={top + 10}\n")
        session.send("revoke")  # wlprobe leaves on KEY_ESC only after its features
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        code = session.finish()
    if code != 3:
        raise AssertionError(f"the compositor exited {code}, expected 3")
    for name, sequence in points.items():
        arrow_tip(work / "dump" / f"frame-{sequence}.ppm", *map(int, name.split(",")))
    return {"points": points}


def scenario_title(work: Path, compositor: Path, client: Path, fonts: Path) -> dict:
    """The columns of the title bar that hold ink, with and without the fonts."""
    def columns(name: str, directory: Path) -> list[int]:
        session = Session(work / name, compositor, client, fonts=directory)
        try:
            session.until(r"OK_WL_CLIENT frame=\d+ pattern=A size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
            mapped = session.until(MAPPED.pattern + r"\n")
            frame = session.until(r"(?s)toplevel=mapped.*?OK_COMPOSITOR frame=\d+ sequence=(\d+) ")
            session.send("revoke")
            session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
        finally:
            session.finish()
        x, y, width = (int(mapped.group(index)) for index in (3, 4, 5))
        image = dump_image(work / name / "dump" / f"frame-{frame.group(1)}.ppm")
        # From the border to the minimize box; the bar's own colour is light.
        return [column for column in range(x, x + width - 2 * 24 - 8 - 6 - 8)
                if any(sum(image.at(column, y - row)) < 300 for row in range(6, 26))]

    bare, titled = columns("bare", NO_FONTS), columns("fonts", fonts)
    if bare:
        raise AssertionError(f"a title bar without fonts has ink at {bare[0]}")
    # "wlprobe" at 15 pixels, from the 12 pixels of padding on.
    left, right = min(titled, default=0), max(titled, default=0)
    left -= (MODE[0] - 320) // 2
    right -= (MODE[0] - 320) // 2
    if not (10 <= left <= 14 and 50 <= right - left <= 80 and len(titled) > 30):
        raise AssertionError(f"the title spans {left}..{right} ({len(titled)} columns)")
    return {"left": left, "right": right, "columns": len(titled)}


def scenario_lost_vblank(work: Path, compositor: Path, client: Path) -> dict:
    """wlgrow's second frame loses its vblank while nothing else changes. Its
    frame callback must come with the watchdog's repaint: a client waits for
    it before it draws again."""
    session = Session(work, compositor, client)
    line = r"OK_WL_GROW frame=\d+ pattern={} size=\d+x\d+ offset=\d+ digest=0x[0-9a-f]{{8}}\n"
    try:
        session.until(line.format("D"))
        session.send("lose", "key 57 1", "key 57 0")
        session.until(r"OK_COMPOSITOR present=watchdog frame=\d+\n")
        session.until(line.format("E"))
        session.send("key 57 1", "key 57 0")
        session.until(line.format("F"))
        session.send("key 1 1", "key 1 0")
        session.until(r"OK_COMPOSITOR exit=0 client_exit=0 frames=\d+\n")
    finally:
        code = session.finish()
    if code != 0:
        raise AssertionError(f"the compositor exited {code}")
    return {"exit": code}


def scenario_revocation(work: Path, compositor: Path, client: Path) -> dict:
    session = Session(work, compositor, client)
    try:
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=A size=\d+x\d+ digest=0x[0-9a-f]{8}\n")
        session.send("revoke")
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        code = session.finish()
    text = session.text()
    for required in ("OK_COMPOSITOR revoked=pass", "OK_COMPOSITOR release=revoked", "OK_COMPOSITOR exit=3"):
        if required not in text:
            raise AssertionError(f"missing marker: {required}")
    if code != 3:
        raise AssertionError(f"the compositor exited {code}, expected 3")
    return {"exit": code}


class Clip:
    """One raw test client (clip_client, text_client) with its command pipe and its own output."""

    prefix = "OK_CLIP"

    def __init__(self, session: Session, program: Path, name: str, size: tuple):
        self.session, self.name = session, name
        env = dict(os.environ, XDG_RUNTIME_DIR=str(session.work / "xdg"), WAYLAND_DISPLAY="wayland-0",
                   ASAN_OPTIONS="detect_leaks=0")  # the test client frees nothing at exit; the compositor is checked
        self.process = subprocess.Popen([str(program), name, *map(str, size)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
        self.output, self.mark = "", 0
        self.expect("ready")

    def send(self, line: str) -> None:
        self.process.stdin.write(line.encode() + b"\n")
        self.process.stdin.flush()

    def expect(self, wanted: str, timeout: float = 15) -> None:
        """The next report equal to `wanted` after the last one found."""
        line = f"{self.prefix} {self.name} {wanted}\n"
        deadline = time.monotonic() + timeout
        while True:
            at = self.output.find(line, self.mark)
            if at >= 0:
                self.mark = at + len(line)
                return
            if time.monotonic() > deadline:
                raise AssertionError(f"{self.name}: no {wanted!r} after:\n{self.output[self.mark:]}")
            readable, _, _ = select.select([self.process.stdout], [], [], 0.1)
            if readable:
                chunk = os.read(self.process.stdout.fileno(), 65536)
                if not chunk and f"{self.name} {wanted}" not in self.output:
                    raise AssertionError(f"{self.name} ended without {wanted!r}:\n{self.output}")
                self.output += chunk.decode()

    def end(self) -> int:
        try:
            return self.process.wait(timeout=10)
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait()
            self.output += self.process.stdout.read().decode()
            self.process.stdin.close()
            self.process.stdout.close()


class Text(Clip):
    prefix = "OK_TEXT"

    def quiet(self, unwanted: str) -> None:
        """No report starting with `unwanted` since the last one found: checked
        after a round trip through the compositor, which `expect` made."""
        if f"{self.prefix} {self.name} {unwanted}" in self.output[self.mark:]:
            raise AssertionError(f"{self.name}: unexpected {unwanted!r} after:\n{self.output[self.mark:]}")


def scenario_text_input(work: Path, compositor: Path, probe: Path, program: Path) -> dict:
    """Two applications and the engine: activation follows the focus and the
    content type, edits come back with the text input's serial, the grab takes
    keys only while active and returns them through the virtual keyboard, the
    popup sits at the caret; a second engine, a foreign virtual keyboard and
    stale edits are refused."""
    session = Session(work, compositor, probe)
    clients: list[Text] = []
    pointer = [MODE[0] // 2, MODE[1] // 2]

    def start(name: str, *arguments) -> Text:
        clients.append(Text(session, program, name, arguments))
        clients[-1].mark = 0  # what it reported before `ready` counts
        return clients[-1]

    def click(x: int, y: int) -> None:
        session.send(f"rel {x - pointer[0]} {y - pointer[1]}", "button 272 1", "button 272 0")
        pointer[:] = [x, y]

    def popup(kind: str, x: int, y: int, width: int, height: int) -> None:
        session.until(rf"OK_COMPOSITOR input_popup={kind} surface=\d+ x={x} y={y} width={width} height={height} ")

    def frame_after(mark: int) -> Path:
        """A frame presented after offset `mark` of the compositor's output."""
        session.until(rf"(?s)\A.{{{mark}}}.*?OK_COMPOSITOR frame=\d+ sequence=(\d+) ")
        time.sleep(0.2)
        while select.select([session.process.stdout], [], [], 0.1)[0]:
            session.output.extend(os.read(session.process.stdout.fileno(), 65536))
        sequence = re.findall(r"OK_COMPOSITOR frame=\d+ sequence=(\d+) ", session.text())[-1]
        return work / "dump" / f"frame-{sequence}.ppm"

    try:
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=A")
        a = start("a", 300, 200)
        if a.output.index("focus=1") > a.output.index("ti-enter"):
            raise AssertionError("the text input was entered before the keyboard")
        ax, ay = map(int, session.until(r"OK_COMPOSITOR toplevel=mapped surface=\d+ title=a [^\n]*?x=(\d+) y=(\d+) ").groups())
        a.send("enable 0 0 20 30 1 16 5 5 hello")
        im = start("im", "engine")
        im.expect("activate")
        im.expect("surrounding=hello cursor=5 anchor=5")
        im.expect("content=0,0")
        im.expect("imdone=1")
        # Without a grab the application gets the keys.
        session.send("key 30 1", "key 30 0")
        a.expect("key=30 state=0")
        im.send("grab")
        im.expect("grab-keymap=ok")
        im.expect("grab-mods=0")
        a.output, a.mark = "", 0
        session.send("key 42 1", "key 30 1", "key 30 0", "key 42 0")
        im.expect("grab-key=42 state=1")
        im.expect("grab-mods=1")
        im.expect("grab-key=30 state=1")
        im.expect("grab-key=30 state=0")
        im.expect("grab-key=42 state=0")
        im.expect("grab-mods=0")
        # Edits: preedit, then commit with a deletion; both with the serial of a's commits.
        im.send("edit 0 0 2 2 - ni")
        a.expect("preedit=ni begin=2 end=2")
        a.quiet("commit=")
        a.expect("done=1")
        im.send("edit 2 1 0 0 \u4f60\u597d -")
        a.expect("preedit= begin=0 end=0")
        a.expect("commit=\u4f60\u597d")
        a.expect("delete=2,1")
        a.expect("done=1")
        a.send("update 60 30 1 16 6 6 \u4f60\u597d")
        im.expect("surrounding=\u4f60\u597d cursor=6 anchor=6")
        im.expect("imdone=2")
        im.send("stale 1")          # the activation's own serial is still valid
        a.expect("commit=stale")
        im.send("stale 2")          # older than the activation: dropped
        session.until(r"OK_COMPOSITOR input_method=stale serial=0\n")
        for client in (a,):
            for unwanted in ("key=", "mods="):
                if unwanted in client.output:
                    raise AssertionError(f"the grab let {unwanted} through")
        # The virtual keyboard gives a key and its modifiers back.
        im.send("keyboard")
        im.send("keymap")
        im.send("mods 4")
        im.send("key 31 1")
        im.send("key 31 0")
        im.send("mods 0")
        a.expect("mods=4")
        a.expect("key=31 state=1")
        a.expect("key=31 state=0")
        a.expect("mods=0")
        # A key given back while it is held: its release is the grab's first.
        session.send("key 42 1")
        im.expect("grab-key=42 state=1")
        im.send("key 42 1")
        a.expect("key=42 state=1")
        session.send("key 42 0")
        im.expect("grab-key=42 state=0")
        im.expect("grab-mods=0")
        a.quiet("key=42 state=0")
        im.send("key 42 0")
        a.expect("key=42 state=0")
        # The popup: under the caret, drawn there, not moving the focus; moved
        # with the caret; above it at the output's lower edge.
        mark = len(session.text())
        im.send("popup 120 90")
        im.expect("rect=0,-16,1,16")
        popup("mapped", ax + 60, ay + 46, 120, 90)
        image = dump_image(frame_after(mark))
        for px, py, inside in ((0, 0, 1), (119, 89, 1), (-1, 0, 0), (0, -1, 0), (120, 0, 0)):
            if (image.at(ax + 60 + px, ay + 46 + py) == (255, 0, 0)) != bool(inside):
                raise AssertionError(f"popup pixel {px},{py}: {image.at(ax + 60 + px, ay + 46 + py)}")
        click(ax + 60 + 7, ay + 46 + 9)
        im.expect("button=272 state=1 x=7 y=9")
        im.expect("button=272 state=0 x=7 y=9")
        a.quiet("focus=0")
        a.send("update 299 199 1 1 0 0 -")
        popup("placed", ax + 299, ay + 200, 120, 90)
        a.send("update 0 199 1 1 0 0 -")
        im.send(f"popup 120 {MODE[1] - ay - 200 + 1}")
        popup("placed", ax, ay + 199 - (MODE[1] - ay - 200 + 1), 120, MODE[1] - ay - 200 + 1)
        im.send("unpopup")
        session.until(r"OK_COMPOSITOR input_popup=unmapped surface=\d+\n")
        im.send("popup 120 90")
        # Another window takes the focus: the engine goes inactive, keys flow.
        b = start("b", 100, 80)
        a.expect("ti-leave")
        im.expect("deactivate")
        session.until(r"(?s)input_popup=unmapped.*input_popup=mapped.*input_popup=unmapped")
        session.send("key 32 1", "key 32 0")
        b.expect("key=32 state=1")
        b.expect("key=32 state=0")
        im.send("edit 0 0 0 0 lost -")
        session.until(r"(?s)input_method=stale.*input_method=stale")
        # A password field never activates the engine: by purpose and by hint.
        for purpose, hint in ((8, 0), (9, 0), (0, 0x40), (0, 0x80)):
            b.send(f"enable {purpose} {hint} 5 5 1 16 0 0 -")
            session.until(rf"OK_COMPOSITOR text_input=refused surface=\d+ purpose={purpose} hint=0x{hint:x}\n")
        session.send("key 33 1", "key 33 0")
        b.expect("key=33 state=1")
        im.quiet("activate")
        im.quiet("grab-key=32")
        # The same field as ordinary text does; a press the client got releases there.
        session.send("key 34 1")
        b.expect("key=34 state=1")
        b.send("enable 0 0 5 5 1 16 0 0 -")
        im.expect("activate")
        activated = im.mark
        session.send("key 34 0", "key 35 1")
        b.expect("key=34 state=0")
        im.expect("grab-key=35 state=1")
        # No new popup buffer has been committed for this field.
        if "OK_TEXT im rect=" in im.output[activated:im.mark]:
            raise AssertionError("reactivated the previous field's candidates")
        im.quiet("grab-key=34")
        b.send("disable")
        im.expect("deactivate")
        session.send("key 35 0")
        im.expect("grab-key=35 state=0")   # the grab had the press
        b.quiet("key=35")
        # One engine per session; no virtual keyboard for others.
        second = start("second", "engine")
        second.expect("unavailable")
        second.send("rogue")
        second.expect("error=zwp_virtual_keyboard_manager_v1:0")
        second.end()
        # An engine that dies takes its composition with it and frees the keys.
        b.send("enable 0 0 5 5 1 16 0 0 -")
        im.expect("activate")
        im.send("edit 0 0 3 3 - abc")
        b.expect("preedit=abc begin=3 end=3")
        im.send("die")
        b.expect("preedit= begin=0 end=0")
        im.end()
        session.send("key 36 1", "key 36 0")
        b.expect("key=36 state=0")
        # The next engine finds the active text input.
        third = start("third", "engine")
        third.expect("activate")
        b.send("drop")
        third.expect("deactivate")
        third.send("quit")
        third.expect("exit")
        # One popup for a surface: the second would outlive it.
        twice = start("twice", "engine")
        twice.send("popup 20 20")
        twice.send("popup-again")
        twice.expect("error=zwp_input_method_v2:0")
        twice.end()
        b.send("quit")
        b.expect("exit")
        a.expect("ti-enter")
        # Keys around a focus change: each reaches one window, once and in
        # order, with its release, though the engine still has the first.
        def keys(client: Text) -> list[str]:
            return re.findall(r"^OK_TEXT \w+ (key=.*)$", client.output[client.mark:], re.M)

        last = start("last", "engine")
        for line in ("grab", "keyboard", "keymap"):
            last.send(line)
        last.expect("grab-keymap=ok")
        for early, late, acknowledged in ((108, 28, True), (105, 15, False)):
            a.send("enable 0 0 20 30 1 16 0 0 -")
            last.expect("activate")
            session.send(f"key {early} 1")
            last.expect(f"grab-key={early} state=1")
            menu = start(f"menu{early}", 100, 80)  # a new window takes the focus
            last.expect("deactivate")
            session.send(f"key {late} 1", f"key {late} 0", f"key {early} 0")
            if acknowledged:
                time.sleep(0.3)
                last.send(f"key {early} 1")
                last.send("ack")
                wanted = [f"key={early} state=1", f"key={late} state=1", f"key={late} state=0", f"key={early} state=0"]
            else:  # an engine that never answers holds up nothing for long, and is too late then
                wanted = [f"key={late} state=1", f"key={late} state=0"]
            before = menu.mark
            menu.expect(wanted[-1])
            last.expect(f"grab-key={early} state=0")
            last.send(f"key {early} {0 if acknowledged else 1}")
            session.send("key 57 1", "key 57 0")
            menu.expect("key=57 state=0")
            menu.mark = before
            if keys(menu) != wanted + ["key=57 state=1", "key=57 state=0"]:
                raise AssertionError(f"keys around the focus change: {keys(menu)}, expected {wanted}")
            a.expect("focus=0")
            a.quiet("key=")
            menu.send("quit")
            menu.expect("exit")
            a.expect("focus=1")
        last.send("quit")
        last.expect("exit")
        a.send("quit")
        a.expect("exit")
        session.send("revoke")
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        for client in clients:
            if client.process.poll() is None:
                client.process.kill()
                client.end()
            (work / f"client-{client.name}.txt").write_text(client.output)
        code = session.finish()
    text = session.text()
    if code != 3:
        raise AssertionError(f"the compositor exited {code}, expected 3 (revoked)")
    if "\u4f60" in text or "hello" in text:
        raise AssertionError("the compositor logged text")
    return {kind: len(re.findall(rf"OK_COMPOSITOR {kind}", text))
            for kind in ("text_input=active", "input_method=edit", "input_method=stale", "input_popup=")}


OFFERED = "selection=text/plain;charset=utf-8,text/plain"


def scenario_clipboard(work: Path, compositor: Path, probe: Path, program: Path) -> dict:
    session = Session(work, compositor, probe)
    clients: list[Clip] = []

    def start(name: str, size: tuple[int, int]) -> Clip:
        clients.append(Clip(session, program, name, size))
        clients[-1].expect("focus=1")
        return clients[-1]

    # The windows are centred and stacked: a point left of the small one is
    # on the large one, the centre on the small one.
    pointer = [MODE[0] // 2, MODE[1] // 2]

    def click(x: int, client: Clip | None) -> None:
        session.send(f"rel {x - pointer[0]} 0", "button 272 1", "button 272 0")
        pointer[0] = x
        if client:
            client.expect("focus=1")

    def tap(client: Clip) -> None:
        session.send("key 46 1", "key 46 0")
        client.expect("key=46 state=0")

    try:
        session.until(r"OK_WL_CLIENT frame=\d+ pattern=A")
        a = start("a", (300, 200))
        if "manager=3" not in a.output:
            raise AssertionError("wl_data_device_manager is not version 3")
        a.send("paste")
        a.expect("paste=no-offer")
        # A forged serial is refused, the event's own is not.
        a.send("copy-serial 0x7fffff0 forged")
        a.expect("cancelled=forged")
        tap(a)
        a.send("copy alpha")
        a.expect(OFFERED)
        a.expect("send=text/plain;charset=utf-8")  # the session's copy
        a.send("paste")
        a.expect("send=text/plain;charset=utf-8")  # the source is the paster: served after its deadline
        # The other client gets it with the focus, before wl_keyboard.enter.
        b = start("b", (100, 80))
        if b.output.index(OFFERED) > b.output.index("focus=1"):
            raise AssertionError("the selection was announced after the focus")
        b.send("paste")
        b.expect("paste=alpha")
        b.send("paste text/plain")
        b.expect("paste=alpha")
        b.send("paste image/png")
        b.expect("paste=empty")
        # b replaces it: a's source is cancelled; a, without the focus, hears nothing.
        tap(b)
        b.send("copy beta")
        b.expect(OFFERED)
        b.expect("send=text/plain;charset=utf-8")
        a.expect("cancelled=alpha")
        b.send("paste-kept")
        b.expect("paste=empty")
        # a's last event is older than the one that set beta.
        a.send("copy stale")
        a.expect("cancelled=stale")
        a.send("copy-serial enter first")
        a.expect("cancelled=first")
        a.send("paste")          # its offer died with its focus
        a.expect("paste=empty")
        click(200, a)
        a.send("paste")
        a.expect("paste=beta")
        # A source that stalls holds only its paster, until the paster's deadline.
        b.send("stall")
        a.send("paste")
        b.expect("send=text/plain;charset=utf-8")
        a.expect("paste=timeout")
        tap(a)                   # the compositor still routes input
        # A client that stops serving its connection altogether.
        b.send("hang")
        a.send("paste")
        a.expect("paste=timeout")
        tap(a)
        b.process.kill()
        a.expect("selection=text/plain;charset=utf-8")
        b.end()
        a.send("paste")
        a.expect("paste=beta")
        # A source that dies before supplying anything leaves no previous item.
        c = start("c", (100, 80))
        c.send("die-on-send")
        tap(c)
        c.send("copy gamma")
        c.end()
        a.expect("focus=1")
        a.send("paste")
        a.expect("paste=no-offer")
        # Killing a writer closes its pipe before the rest of the item arrives.
        writer = start("writer", (100, 80))
        writer.send("partial")
        tap(writer)
        writer.send("copy incomplete")
        writer.expect("partial")
        writer.process.kill()
        if writer.end() != -signal.SIGKILL:
            raise AssertionError("partial writer did not die from SIGKILL")
        a.expect("focus=1")
        a.send("paste")
        a.expect("paste=no-offer")
        # Destroying the source preserves its copy. Only an explicit clear removes it.
        tap(a)
        a.send("copy delta")
        a.expect(OFFERED)
        a.expect("send=text/plain;charset=utf-8")
        a.send("forget")
        a.expect("selection=text/plain;charset=utf-8")
        # One slow reader cannot hold up another. The ninth is refused.
        a.send("block-paste")
        a.send("paste")
        a.expect("paste=delta")
        for _ in range(7):
            a.send("block-paste")
        a.send("paste")
        a.expect("paste=empty")
        a.send("check-blocked")
        a.expect("blocked=8")
        a.send("clear")
        a.expect("selection=none")
        a.send("check-closed")
        a.expect("closed")
        # Locked: withheld from everyone, no new selection; then offered again.
        tap(a)
        a.send("copy secret")
        a.expect(OFFERED)
        session.send("withhold 1")
        a.expect("selection=none")
        a.send("paste-kept")
        a.expect("paste=empty")
        tap(a)
        a.send("copy while-locked")
        a.expect("cancelled=while-locked")
        d = start("d", (100, 80))
        if OFFERED in d.output:
            raise AssertionError("a withheld selection was offered")
        session.send("withhold 0")
        d.expect(OFFERED)
        d.send("paste")
        d.expect("paste=secret")
        # A drag is refused, not an error.
        d.send("drag")
        d.expect("cancelled=drag")
        # Protocol errors end the offending client only.
        d.send("finish")
        d.expect("error=wl_data_offer:0")
        d.end()
        e = start("e", (100, 80))
        e.send("actions")
        e.expect("error=wl_data_offer:3")
        e.end()
        f = start("f", (100, 80))
        tap(f)
        f.send("copy twice")
        f.expect(OFFERED)
        f.send("reuse")
        f.expect("error=wl_data_device:1")
        f.end()
        click(200, None)
        a.expect("focus=1")
        a.send("quit")
        a.expect("exit")
        if a.end() != 0:
            raise AssertionError("client a failed")
        session.send("revoke")
        session.until(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n")
    finally:
        for client in clients:
            if client.process.poll() is None:
                client.process.kill()
                client.end()
            (work / f"client-{client.name}.txt").write_text(client.output)
        code = session.finish()
    text = session.text()
    if code != 3 or "OK_COMPOSITOR exit=3" not in text:
        raise AssertionError(f"the compositor exited {code}, expected 3 (revoked)")
    counts = {kind: len(re.findall(rf"OK_COMPOSITOR selection={kind}", text))
              for kind in ("set", "offered", "receive", "refused", "cleared")}
    for reason in ("reason=serial", "reason=withheld", "result=dead-offer", "result=type-not-offered", "result=sent",
                   "drag=refused"):
        if reason not in text:
            raise AssertionError(f"the compositor reported no {reason}")
    return counts


def scenario_repaint(work: Path, program: Path, fonts: Path | None, seeds: int) -> dict:
    work.mkdir()
    done = subprocess.run([str(program), str(XKB_ROOT), str(fonts or "-"), "--seeds", str(seeds)],
                          capture_output=True, text=True, errors="replace")
    (work / "output.txt").write_text(done.stdout + done.stderr)
    if done.returncode:
        raise AssertionError(f"a partial repaint differs from a full one:\n{done.stdout[-2000:]}{done.stderr[-2000:]}")
    return {"seeds": seeds}


def check_sanitizers(out: Path) -> int:
    """Refuse sanitizer reports in any scenario's output; the number of the known ones."""
    known = 0
    for path in sorted(out.rglob("output.txt")):
        for line in path.read_text(errors="replace").splitlines():
            if "runtime error:" in line and KNOWN_REPORT.search(line):
                known += 1
            elif "runtime error:" in line or "Sanitizer" in line:
                raise AssertionError(f"sanitizer report in {path}: {line}")
    return known


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--archives", type=Path, required=True)
    parser.add_argument("--scanner", type=Path, help="reuse a pinned wayland-scanner build")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--fonts", type=Path, help="tools/build_desktop.py fonts output, for the titles in frames")
    parser.add_argument("--seeds", type=int, default=40, help="random scenarios of the repaint comparison")
    parser.add_argument("--musl-x86_64", type=Path, help="tools/build_compositor.py build output for x86_64 (its clients)")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.exists():
        raise SystemExit(f"output exists: {out}")
    out.mkdir(parents=True)
    log = out / "commands.log"
    result: dict = {"scope": "model (hosted; no guest)", "results": {}}
    status = 0
    try:
        tool = [sys.executable, "-B", str(ROOT / "tools/build_compositor.py")]
        scanner = args.scanner or out / "scanner"
        if not args.scanner:
            run([*tool, "scanner", "--archives", str(args.archives), "--cc", args.cc, "--out", str(scanner)], log)
        run([*tool, "host", "--scanner", str(scanner), "--archives", str(args.archives), "--cc", args.cc,
             "--out", str(out / "build"), *(["--sanitize"] if args.sanitize else [])], log)
        bin_dir = out / "build/stage/bin"
        global XKB_ROOT
        XKB_ROOT = out / "build/stage/share/X11/xkb"
        run([str(bin_dir / "state_tests"), str(XKB_ROOT)], log)
        run([str(bin_dir / "render_tests")], log)
        fonts = args.fonts.resolve() / "share/fonts/okgui" if args.fonts else None
        result["results"]["repaint"] = scenario_repaint(out / "repaint", bin_dir / "repaint_tests", fonts, args.seeds)
        run([str(bin_dir / "input_loss_tests"), str(XKB_ROOT)], log, timeout=10)
        compositor = bin_dir / "compositor"
        result["results"]["session"] = scenario_session(out / "session", compositor, bin_dir / "wlprobe")
        result["results"]["grow"] = scenario_grow(out / "grow", compositor, bin_dir / "wlgrow")
        result["results"]["tablet"] = scenario_tablet(out / "tablet", compositor, bin_dir / "wlprobe")
        if args.fonts:
            result["results"]["title"] = scenario_title(out / "title", compositor, bin_dir / "wlprobe",
                                                        fonts)
        result["results"]["lost"] = scenario_lost_vblank(out / "lost", compositor, bin_dir / "wlgrow")
        result["results"]["revocation"] = scenario_revocation(out / "revocation", compositor, bin_dir / "wlprobe")
        result["results"]["clipboard"] = scenario_clipboard(out / "clipboard", compositor, bin_dir / "wlprobe",
                                                            bin_dir / "clip_client")
        result["results"]["text-input"] = scenario_text_input(out / "text-input", compositor, bin_dir / "wlprobe",
                                                              bin_dir / "text_client")
        result["results"]["sessions"] = hosted_session.scenario_sessions(out / "sessions", bin_dir, XKB_ROOT)
        result["results"]["lock-input"] = hosted_lock_input.scenario_lock_input(out / "lock-input", bin_dir, XKB_ROOT)
        result["results"]["descriptors"] = {"refused": hosted_session.out_of_descriptors(out / "descriptors", bin_dir,
                                                                                         XKB_ROOT)}
        result["results"]["seatd"] = hosted_session.scenario_seatd(out / "seatd", bin_dir, XKB_ROOT)
        if args.musl_x86_64:
            from build_compositor import admit
            admit(args.musl_x86_64, None, "x86_64")
            musl_bin = args.musl_x86_64.resolve() / "stage/bin"
            result["results"]["musl"] = scenario_session(out / "musl", compositor, musl_bin / "wlprobe")
            result["results"]["musl-grow"] = scenario_grow(out / "musl-grow", compositor, musl_bin / "wlgrow")
        if args.sanitize:
            result["results"]["sanitizers"] = {"known_pixman_reports": check_sanitizers(out)}
        result["status"] = "passed"
        print(f"PASS scope=model compositor host tests: {', '.join(result['results'])}")
    except (AssertionError, subprocess.CalledProcessError, ValueError, OSError) as error:
        result["status"] = "failed"
        result["error"] = repr(error)
        print(f"FAIL scope=model compositor host tests: {error}")
        for log in (out / "commands.log", out / "build/build.log"):
            if log.is_file():
                print(f"--- the end of {log.name}")
                print("\n".join(line[-400:] for line in log.read_text(errors="replace").splitlines()[-12:]))
        status = 1
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    return status


if __name__ == "__main__":
    raise SystemExit(main())
