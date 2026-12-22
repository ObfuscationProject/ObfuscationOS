"""Frames of the greeter and the desktop shell, for the hosted test
(tests/desktop/run_shell_tests.py) and the guest gate
(scripts/test_desktop_shell.py): parse the markers, replay them with
tests/desktop/shell_reference.c, compare screens."""
from __future__ import annotations

from pathlib import Path
import re
import struct
import subprocess
from typing import NamedTuple
import zlib

GREETER = re.compile(r"^OK_GREETER frame=(\d+) secret=(empty|filled) digest=(0x[0-9a-f]{8}|-) (mode=.*)$", re.M)
DESKTOP = re.compile(r"^OK_DESKTOP frame=(\d+) surface=(\w+) size=(\d+)x(\d+) digest=(0x[0-9a-f]{8}) (locale=.*)$",
                     re.M)


class Frame(NamedTuple):
    surface: str
    size: tuple[int, int]
    digest: str
    line: str  # of shell_reference's script


def frames(text: str, surface: str | None, output: tuple[int, int] = (0, 0)) -> list[Frame]:
    """The reported frames in order. A greeter frame has the output's size."""
    found = []
    for match in GREETER.finditer(text):
        _, secret, digest, state = match.groups()
        if (secret == "filled") != (digest == "-"):
            raise ValueError(f"a digest of a frame with a password: {match.group(0)}")
        found.append((match.start(), Frame("greeter", output, digest,
                                           f"greeter {output[0]}x{output[1]} {digest} {state}")))
    for match in DESKTOP.finditer(text):
        _, name, width, height, digest, state = match.groups()
        found.append((match.start(), Frame(name, (int(width), int(height)), digest,
                                           f"{name} {width}x{height} {digest} {state}")))
    return [frame for _, frame in sorted(found) if surface in (None, frame.surface)]


def tasks(line: str) -> list[tuple[str, int]]:
    """(app id, state) of the tasks in a panel frame."""
    return [(bytes.fromhex(app).decode() if app != "-" else "", int(state))
            for state, app in re.findall(r" \d+:(\d+):([0-9a-f]+|-):(?:[0-9a-f]+|-)", line)]


def run_reference(tools: dict, lines: list[str], entries: Path, log: Path | None = None) -> str:
    script = "\n".join(lines) + "\n"
    done = subprocess.run([str(tools["reference"]), str(tools["fonts"]), str(tools["names"]), str(entries)],
                          input=script, capture_output=True, text=True)
    if log:
        log.write_text(script + "---\n" + done.stdout + done.stderr)
    if done.returncode not in (0, 1) or "frames=" not in done.stdout:
        raise AssertionError(f"shell_reference failed ({done.returncode}): {done.stderr[-600:]}")
    return done.stdout


def places(tools: dict, panel: str, entries: Path) -> list[tuple[str, int, int, int]]:
    out = run_reference(tools, [panel, "places"], entries)
    return [(kind, int(task), int(x0), int(x1))
            for kind, task, x0, x1 in re.findall(r"^place (\w+) (-?\d+) (\d+) (\d+)$", out, re.M)]


def replay(tools: dict, found: list[Frame], entries: Path, log: Path, context: list[str]) -> dict:
    """Every frame with a digest must be reproduced. Consecutive lines that
    are equal are drawn once. Before the first account exists the greeter's
    user list is empty: a frame says how many users it had."""
    lines, last = [], None
    checked = 0
    for frame in found:
        # A typed name is not in the marker: such a frame is only drawn here,
        # and compared on the screen at a checkpoint.
        blind = frame.digest == "-" or " mode=enroll " in frame.line
        checked += not blind
        if frame.line == last:
            continue
        last = frame.line
        if frame.surface == "greeter":
            users = int(re.search(r" users=(\d+) ", frame.line).group(1))
            names = context[0].split(" ", 1)[1].split(",")
            lines += [f"users {','.join(names[:users]) if users else '-'}", *context[1:]]
            if blind:
                lines.append(frame.line.replace(frame.digest, "-", 1))
                continue
        lines.append(frame.line)
    if not lines:
        return {"frames": 0, "checked": 0}
    out = run_reference(tools, lines, entries, log)
    if "mismatched=0" not in out:
        bad = [line for line in out.splitlines() if "MISMATCH" in line]
        raise AssertionError(f"{log}: frames differ from the reference: {bad[:5]}")
    return {"frames": len(found), "checked": checked}


class PanelDriver:
    """Work the panel by its last reported frame. The harness supplies `mode`,
    `entries`, `text(name)`, `tools()`, `wait(predicate, what)` and
    `click(x, y, button)`."""

    def state(self) -> str:
        return frames(self.text("desktop"), "panel")[-1].line

    def place(self, kind: str, task: int = -1) -> int:
        """The middle of a part of the panel as it is now."""
        for found in places(self.tools(), self.state(), self.entries):
            if found[0] == kind and found[1] == task:
                return (found[2] + found[3]) // 2
        raise AssertionError(f"no {kind} {task} on the panel: {self.state()}")

    def press_panel(self, kind: str, task: int = -1, button: int = 0x110) -> None:
        self.click(self.place(kind, task), 14, button)

    def tasks(self) -> list[tuple[str, int]]:
        return tasks(self.state())

    def until_tasks(self, predicate, what: str) -> None:
        self.wait(lambda: predicate(self.tasks()), f"{what} in the task list")

    def popup_at(self, surface: str) -> tuple[int, int]:
        """Where the desktop puts a popup (apps/gui/desktop/main.c)."""
        size = frames(self.text("desktop"), surface)[-1].size
        width, height = self.mode
        if surface == "menu":
            return 8, 40
        if surface == "power":
            return width - 8 - size[0], 40
        if surface == "notice":
            return width - 16 - size[0], 50
        return (width - size[0]) // 2, (height - size[1]) // 3


def read_ppm(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    fields = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
    if not fields:
        raise ValueError(f"{path} is not an 8-bit PPM")
    return int(fields.group(1)), int(fields.group(2)), data[fields.end():]


def compare_screen(screen: Path, surfaces: list[tuple[Path, tuple[int, int]]],
                   pointer: tuple[int, int] | None) -> None:
    """Each surface's pixels are on the screen at its position, except under
    the pointer, under a later surface and where the surface is transparent
    (its colour is 0 there)."""
    width, height, pixels = read_ppm(screen)
    images = [(read_ppm(path), at, path) for path, at in surfaces]
    for index, ((w, h, data), (x0, y0), path) in enumerate(images):
        wrong = 0
        for y in range(h):
            row = pixels[((y0 + y) * width + x0) * 3:((y0 + y) * width + x0 + w) * 3]
            mine = data[y * w * 3:(y + 1) * w * 3]
            if row == mine:
                continue
            for x in range(w):
                sx, sy = x0 + x, y0 + y
                if row[3 * x:3 * x + 3] == mine[3 * x:3 * x + 3] or mine[3 * x:3 * x + 3] == b"\0\0\0":
                    continue
                if pointer and pointer[0] - 2 <= sx < pointer[0] + 34 and pointer[1] - 2 <= sy < pointer[1] + 34:
                    continue
                if any(ox <= sx < ox + ow and oy <= sy < oy + oh for (ow, oh, _), (ox, oy), _ in images[index + 1:]):
                    continue
                wrong += 1
        if wrong:
            raise AssertionError(f"{screen} differs from {path} at {wrong} pixels")


def write_png(ppm: Path, png: Path) -> None:
    width, height, data = read_ppm(ppm)
    raw = b"".join(b"\0" + data[y * width * 3:(y + 1) * width * 3] for y in range(height))

    def chunk(kind: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    png.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                    chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
