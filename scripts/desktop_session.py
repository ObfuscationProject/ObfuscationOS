#!/usr/bin/env python3
"""Shared pieces of the WT3.3 desktop harnesses (docs/DESKTOP_APPS.md).

The guest gate (scripts/test_desktop_apps.py) and the hosted session test
(tests/desktop/run_host_tests.py) both read the terminal's and the editor's
marker lines, turn them into a script for the hosted reference renderer
(tests/desktop/reference.c) and check the reference's digests against the
client's. This module holds that parsing, the reference call, the screen
model built from the terminal's row reports, and the US-layout key tables
for QEMU QMP and for evdev codes.
"""
from __future__ import annotations

import hashlib
import os
import re
import subprocess
import tempfile
from pathlib import Path


def add_root_file(disk: Path, path: str, content: str) -> None:
    """Only on a disposable, offline copy. debugfs can exit zero after a failed command."""
    with tempfile.TemporaryDirectory() as directory:
        (Path(directory) / "content").write_text(content)
        commands = (f"write content {path}\n"
                    f"set_inode_field {path} uid 0\n"
                    f"set_inode_field {path} gid 0\n"
                    f"set_inode_field {path} mode 0100644\n")
        subprocess.run(["debugfs", "-w", "-f", "-", str(disk.resolve())], cwd=directory, input=commands,
                       check=True, text=True, capture_output=True)
    status = subprocess.check_output(["debugfs", "-R", f"stat {path}", str(disk)], text=True,
                                     env=dict(os.environ, LC_ALL="C"), stderr=subprocess.PIPE)
    if (not re.search(r"Type: regular\s+Mode:\s+0644", status)
            or not re.search(rf"User:\s+0\s+.*Size: {len(content.encode())}\b", status)):
        raise RuntimeError(f"could not add {path} to the test disk")


def enable_reports(disk: Path) -> None:
    add_root_file(disk, "/etc/gui-reports", "")


TERM_READY = re.compile(r"OK_TERM ready cols=(\d+) rows=(\d+) font=(\d+) cell=(\d+)x(\d+) window=(\d+)x(\d+) "
                        r"pid=(\d+) program=(\S+) pty=(\S+) title=([0-9a-f]+)\n")
TERM_PTY = re.compile(r"OK_TERM pty offset=(\d+) hex=((?:[0-9a-f]{2})*)\n")
TERM_FRAME = re.compile(r"OK_TERM frame=(\d+) consumed=(\d+) view=(-?\d+) cursor=(\d+),(\d+) "
                        r"focus=(\d) select=(\S+) digest=0x([0-9a-f]{8})(?: warning=(\d))?( blink=off)?\n")
TERM_FIND = re.compile(r"OK_TERM find=([^\n]+)\n")
TERM_PREEDIT = re.compile(r"OK_TERM preedit=([0-9a-f]+|-) caret=(-?\d+),(-?\d+)\n")
TERM_ROW = re.compile(r"OK_TERM row=(\d+) text=([0-9a-f]*) wide=([0-9,]+|-)\n")
EDIT_READY = re.compile(r"OK_EDIT ready window=(\d+)x(\d+) font=(\d+) path=([0-9a-f]+) "
                        r"(?:language=(?P<language>\d) )?title=(?P<title>[0-9a-f]+)\n")
# One input event of an application, after its marker word. A paste longer
# than the application reports has the data "-" and cannot be replayed.
EVENT_BODY = (r"ev=(?P<ev>\d+) (?:key=(?P<key>\d+) mods=(?P<mods>\d+) pressed=(?P<down>\d)"
              r"|progress=(?P<progress>\d+)"
              r"|(?P<action>cancel|blur|close|complete|refresh)"
              r"|button=(?P<button>\d+) pressed=(?P<clicks>\d) x=(?P<bx>-?\d+) y=(?P<by>-?\d+)"
              r"|wheel=(?P<wheel>-?\d+) x=(?P<wx>-?\d+) y=(?P<wy>-?\d+)"
              r"|motion x=(?P<mx>-?\d+) y=(?P<my>-?\d+)"
              r"|paste=(?P<paste>[0-9a-f]+|-) bytes=(?P<pasted>\d+) fnv=0x[0-9a-f]{8}"
              r"|text preedit=(?P<preedit>[0-9a-f]+|-) caret=(?P<begin>-?\d+),(?P<end>-?\d+) "
              r"commit=(?P<commit>[0-9a-f]+|-) delete=(?P<before>\d+),(?P<after>\d+)"
              r"|paste-error=(?P<failed>\d+)|sample=(?P<sample>[0-9a-f]+)|(?P<tick>tick)|select=(?P<select>-?\d+))")
EDIT_LINE = re.compile(r"OK_EDIT (?:io=load path=[0-9a-f]+ result=(?P<load>\d+) bytes=(?P<loaded>\d+) "
                       r"fnv=0x[0-9a-f]{8} data=(?P<data>[0-9a-f]*|-)"
                       r"|copy bytes=\d+ fnv=0x[0-9a-f]{8} result=(?P<copy>\d+)"
                       r"|io=save path=[0-9a-f]+ result=(?P<save>\d+) bytes=(?P<saved>\d+) fnv=0x[0-9a-f]{8}"
                       r"|" + EVENT_BODY +
                       r"|frame=(?P<frame>\d+) events=(?P<events>\d+) bytes=(?P<bytes>\d+) fnv=0x(?P<fnv>[0-9a-f]{8}) "
                       r"dirty=(?P<dirty>\d) focus=(?P<focus>\d) digest=0x(?P<digest>[0-9a-f]{8}))\n")
# The pixels of one surface as the compositor put them on the screen.
COMPOSITOR_CONTENT = re.compile(r"OK_COMPOSITOR content surface=(\d+) frame=(\d+) rect=(\d+),(\d+),(\d+)x(\d+) "
                                r"digest=0x([0-9a-f]{8})\n")
MAPPED = re.compile(r"OK_COMPOSITOR toplevel=mapped surface=\d+ title=(.*?) app_id=(\S+) x=(-?\d+) y=(-?\d+) "
                    r"width=(\d+) height=(\d+)(?: decoration=\w+)?\n")


# The native window compositor's picture, ID:X,Y,WxH and flags, and the panel's
# windows, ID:STATE:APP:TITLE with the same numbers, the newest last.
NATIVE_FRAME = re.compile(r"^OK_WINDOW_COMPOSITOR frame=\d+ desktop=\d+ .* windows=(.*) end$", re.M)
NATIVE_TASKS = re.compile(r"^OK_DESKTOP frame=\d+ surface=panel .* tasks=\d+(.*)$", re.M)


def native(text: str) -> bool:
    """Whether the image's desktop runs on the kernel's own windows."""
    return "OK_WINDOW_COMPOSITOR ready " in text


def native_window(text: str, app: str) -> tuple[int, int, int, int]:
    """Where the content of an application's newest window is on the native desktop."""
    frames, tasks = NATIVE_FRAME.findall(text), NATIVE_TASKS.findall(text)
    name = f"org.obfuscationos.{app}".encode().hex()
    numbers = re.findall(rf" (\d+):\d+:{name}:", tasks[-1] if tasks else "")
    if numbers and frames:
        found = re.search(rf"(?:^|;){numbers[-1]}:(-?\d+),(-?\d+),(\d+)x(\d+)", frames[-1])
        if found:
            return tuple(map(int, found.groups()))
    raise RuntimeError(f"no window of {app}")


def window_of(text: str, app: str) -> tuple[int, int, int, int]:
    """Where an application's newest window is (x, y, width, height), after moves."""
    if native(text):
        return native_window(text, app)
    found = [m for m in re.finditer(r"OK_COMPOSITOR toplevel=mapped surface=(\d+) title=.*? app_id=(\S+) x=(-?\d+) "
                                    r"y=(-?\d+) width=(\d+) height=(\d+)", text)
             if m.group(2) == f"org.obfuscationos.{app}"]
    if not found:
        raise RuntimeError(f"no window of {app}")
    x, y, width, height = (int(found[-1].group(i)) for i in (3, 4, 5, 6))
    for move in re.finditer(rf"OK_COMPOSITOR toplevel=moved surface={found[-1].group(1)} x=(-?\d+) y=(-?\d+)",
                            text[found[-1].end():]):
        x, y = int(move.group(1)), int(move.group(2))
    return x, y, width, height


INPUT_POPUP = re.compile(r"OK_COMPOSITOR input_popup=(?:unmapped surface=\d+|\w+ surface=\d+ x=(-?\d+) y=(-?\d+) "
                         r"width=(\d+) height=(\d+) caret=(-?\d+),(-?\d+),(-?\d+)x(-?\d+))")


def input_popup(text: str) -> dict | None:
    """The input method's candidate window as the compositor last placed it
    (its size then: a new size at the same place is not reported)."""
    found = list(INPUT_POPUP.finditer(text))
    if not found or found[-1].group(1) is None:
        return None
    x, y, width, height, *caret = map(int, found[-1].groups())
    return {"x": x, "y": y, "width": width, "height": height, "caret": caret}


def run_ime_reference(tool: Path, fonts: Path, dictionary: Path, learned: Path | None, text: str, ppm: Path) -> dict:
    """Replay wlime's --trace markers (tests/desktop/ime_reference.c)."""
    log = "".join(line + "\n" for line in text.replace("\r", "").split("\n") if "OK_IME " in line)
    done = subprocess.run([str(tool), str(fonts), str(dictionary), str(learned or "-"), str(ppm)], input=log,
                          capture_output=True, text=True)
    summary = re.search(r"frames=(\d+) mismatched=(\d+) events=(\d+)", done.stdout)
    if done.returncode != 0 or not summary or summary.group(2) != "0":
        raise RuntimeError(f"the candidate windows' replay failed ({done.returncode}): {done.stdout[-1500:]}"
                           f"{done.stderr[-1500:]}")
    return {"frames": int(summary.group(1)), "events": int(summary.group(3)), "ppm": ppm}


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def fnv1a(data: bytes) -> int:
    value = 0x811C9DC5
    for byte in data:
        value = ((value ^ byte) * 0x01000193) & 0xFFFFFFFF
    return value


# ---- terminal -------------------------------------------------------------------

def terminal_script(text: str) -> tuple[list[str], dict]:
    """The reference script of one terminal session's markers, and a summary:
    frames (number, consumed, digest), the PTY byte count and the screen rows
    as the guest last reported them."""
    text = text.replace("\r\n", "\n")
    ready = TERM_READY.search(text)
    if not ready:
        raise RuntimeError("no OK_TERM ready line")
    lines = [f"terminal {ready.group(1)} {ready.group(2)} {ready.group(3)} {ready.group(11)}"]
    total = 0
    events = sorted([(m.start(), "pty", m) for m in TERM_PTY.finditer(text)] +
                    [(m.start(), "preedit", m) for m in TERM_PREEDIT.finditer(text)] +
                    [(m.start(), "find", m) for m in TERM_FIND.finditer(text)] +
                    [(m.start(), "frame", m) for m in TERM_FRAME.finditer(text)], key=lambda item: item[0])
    frames = []
    for _, kind, match in events:
        if kind == "pty":
            if int(match.group(1)) != total:
                raise RuntimeError(f"PTY report gap: offset {match.group(1)}, expected {total}")
            total += len(match.group(2)) // 2
            lines.append(f"pty {match.group(2)}")
        elif kind == "find":
            lines.append(f"find {match.group(1)}")
        elif kind == "preedit":
            lines.append(f"preedit {match.group(1)} {match.group(2)} {match.group(3)}")
        else:
            frames.append({"frame": int(match.group(1)), "consumed": int(match.group(2)),
                           "view": int(match.group(3)), "cursor": [int(match.group(4)), int(match.group(5))],
                           "focus": int(match.group(6)), "select": match.group(7), "digest": match.group(8)})
            warning = f"warning={match.group(9)} " if match.group(9) in ("1", "2") else ""
            blink = "blink=off " if match.group(10) else ""
            lines.append(f"frame {match.group(1)} {match.group(2)} {match.group(3)} {match.group(8)} {match.group(6)} "
                         f"{warning}{blink}{match.group(7)}")
    rows: dict[int, dict] = {}
    for match in TERM_ROW.finditer(text):
        rows[int(match.group(1))] = {"text": bytes.fromhex(match.group(2)).decode("utf-8", errors="replace"),
                                     "wide": [] if match.group(3) == "-" else [int(v) for v in match.group(3).split(",")]}
    summary = {"cols": int(ready.group(1)), "rows": int(ready.group(2)), "font": int(ready.group(3)),
               "cell": [int(ready.group(4)), int(ready.group(5))], "window": [int(ready.group(6)), int(ready.group(7))],
               "program": ready.group(9), "pty": ready.group(10), "title": bytes.fromhex(ready.group(11)).decode(),
               "pty_bytes": total, "frames": frames,
               "screen": {index: rows[index] for index in sorted(rows)}}
    return lines, summary


def column_of(row: dict, needle: str) -> int:
    """Cell column where `needle` starts in a reported row (wide characters
    take two columns)."""
    text, wide = row["text"], set(row["wide"])
    position = text.find(needle)
    if position < 0:
        raise RuntimeError(f"{needle!r} not in row {text!r}")
    column = 0
    for _ in text[:position]:
        column += 2 if column in wide else 1
    return column


def cell_point(summary: dict, row: int, column: int) -> tuple[int, int]:
    """A window point in the left half of a terminal cell. The grid sits at
    the bottom of the window, inside the padding and the frame (view.c)."""
    width, height = summary["cell"]
    left = (summary["window"][0] - summary["cols"] * width) // 2
    top = summary["window"][1] - (summary["rows"] - row) * height - left
    return left + column * width + 1, top + height // 2


# ---- editor ---------------------------------------------------------------------

def event_line(match: re.Match) -> str:
    """The reference script's line for one EVENT_BODY match."""
    if match["progress"] is not None:
        return f"progress {match['progress']}"
    if match["key"] is not None:
        return f"key {match['key']} {match['mods']} {match['down']}"
    if match["action"] is not None:
        return match["action"]
    if match["button"] is not None:
        return f"button {match['button']} {match['clicks']} {match['bx']} {match['by']}"
    if match["wheel"] is not None:
        return f"wheel {match['wheel']} {match['wx']} {match['wy']}"
    if match["mx"] is not None:
        return f"motion {match['mx']} {match['my']}"
    if match["paste"] is not None:
        if match["paste"] == "-" and int(match["pasted"]):
            raise RuntimeError("a paste too large to replay")
        return f"paste {match['paste']}"
    if match["preedit"] is not None:
        return (f"text {match['preedit']} {match['begin']} {match['end']} {match['commit']} {match['before']} "
                f"{match['after']}")
    if match["sample"] is not None:
        return f"sample {match['sample']}"
    if match["failed"] is not None:
        return f"pastefail {match['failed']}"
    return "tick" if match["tick"] else f"select {match['select']}"


def editor_script(text: str) -> tuple[list[str], dict]:
    text = text.replace("\r\n", "\n")
    ready = EDIT_READY.search(text)
    if not ready:
        raise RuntimeError("no OK_EDIT ready line")
    lines = [f"editor {ready.group(1)} {ready.group(2)} {ready.group(3)} {ready['title']}",
             f"open {ready.group(4)}"]
    if ready["language"] is not None:
        lines.append(f"language {ready['language']}")
    events, frames, io = 0, [], []
    if re.search(r"^OK_EDIT async\r?$", text[ready.end():], re.M):
        lines.append("async")
    for position, path in re.findall(r"^OK_EDIT recent=(\d+) path=([0-9a-f]+)$", text[ready.end():], re.M):
        lines.append(f"recent {position} {path}")
    for match in EDIT_LINE.finditer(text, ready.end()):
        if match["load"] is not None:
            result, size, data = int(match["load"]), int(match["loaded"]), match["data"]
            if result == 0 and data == "-" and size:
                raise RuntimeError("a loaded document too large to replay")
            lines.append(f"load {result} {data if result == 0 else '-'}")
            io.append({"op": "load", "result": result, "bytes": size})
        elif match["copy"] is not None:
            lines.append(f"copy {match['copy']}")
        elif match["save"] is not None:
            lines.append(f"save {match['save']}")
            io.append({"op": "save", "result": int(match["save"]), "bytes": int(match["saved"])})
        elif match["ev"] is not None:
            number = int(match["ev"])
            if number != events + 1:
                raise RuntimeError(f"editor event report gap at {number}")
            events = number
            lines.append(event_line(match))
        else:
            frames.append({"frame": int(match["frame"]), "events": int(match["events"]),
                           "bytes": int(match["bytes"]), "fnv": match["fnv"], "dirty": int(match["dirty"]),
                           "focus": int(match["focus"]), "digest": match["digest"]})
            lines.append(f"frame {match['frame']} {match['events']} {match['digest']} {match['focus']}")
    summary = {"window": [int(ready.group(1)), int(ready.group(2))], "font": int(ready.group(3)),
               "path": bytes.fromhex(ready.group(4)).decode(), "events": events, "frames": frames, "io": io}
    return lines, summary


# ---- reference --------------------------------------------------------------------

def run_reference(tool: Path, fonts: Path, script: list[str], work: Path, name: str) -> dict:
    """Replay a script; returns the per-frame comparison and the last frame's PPM."""
    script_path = work / f"{name}.script"
    script_path.write_text("\n".join(script) + "\n")
    ppm = work / f"{name}-reference.ppm"
    run = subprocess.run([str(tool), str(script_path), str(fonts), str(ppm)], capture_output=True, text=True)
    (work / f"{name}-reference.txt").write_text(run.stdout + run.stderr)
    frames = re.findall(r"^frame (\d+) reference=0x([0-9a-f]{8}) guest=0x([0-9a-f]{8}) .*?(match|MISMATCH)$",
                        run.stdout, re.M)
    rows = {int(r): {"text": bytes.fromhex(h).decode("utf-8", errors="replace"),
                     "wide": [] if w == "-" else [int(v) for v in w.split(",")]}
            for r, h, w in re.findall(r"^row (\d+) ([0-9a-f]*) wide=([0-9,]+|-)$", run.stdout, re.M)}
    mismatched = [int(number) for number, _, _, verdict in frames if verdict != "match"]
    return {"status": run.returncode, "frames": len(frames), "mismatched": mismatched, "rows": rows,
            "ppm": ppm if ppm.is_file() else None, "output": run.stdout[-2000:]}


CLIENT_DIGEST = re.compile(r"OK_(?:TERM|EDIT|FILES|LOGS|PREFS|TASKS|SHOT|CALC|VIEWER|PACKAGES) frame=\d+ [^\n]*digest=0x([0-9a-f]{8})")


def client_digests(text: str) -> set[str]:
    """Every frame digest any desktop client reported (several clients may
    share one compositor session)."""
    return set(CLIENT_DIGEST.findall(text))


def compositor_matches(text: str, digests: set[str]) -> dict:
    """The digests of the windows the compositor drew that equal a frame a
    client reported. A window drawn before its client's marker line arrived,
    or partly outside the screen, may be unmatched."""
    drawn = [m.group(7) for m in COMPOSITOR_CONTENT.finditer(text)]
    return {"logged": len(drawn), "matched": len([d for d in drawn if d in digests]),
            "unmatched": [d for d in drawn if d not in digests]}


def compare_window(screen: tuple[int, int, bytes], reference: tuple[int, int, bytes], x: int, y: int) -> int:
    """Pixels of the reference frame that differ from the screendump at (x, y)."""
    sw, sh, spixels = screen
    rw, rh, rpixels = reference
    differing = 0
    for row in range(rh):
        if not 0 <= y + row < sh:
            differing += rw
            continue
        for column in range(rw):
            if not 0 <= x + column < sw:
                differing += 1
                continue
            s = ((y + row) * sw + x + column) * 3
            r = (row * rw + column) * 3
            if spixels[s:s + 3] != rpixels[r:r + 3]:
                differing += 1
    return differing


# ---- keys -------------------------------------------------------------------------

QCODES = {**{c: c for c in "abcdefghijklmnopqrstuvwxyz0123456789"}, " ": "spc", "\n": "ret", "-": "minus",
          "=": "equal", "/": "slash", ".": "dot", ",": "comma", ";": "semicolon", "'": "apostrophe",
          "`": "grave_accent", "[": "bracket_left", "]": "bracket_right", "\\": "backslash", "\t": "tab"}
SHIFTED = {"!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7", "*": "8", "(": "9", ")": "0",
           "_": "minus", "+": "equal", "?": "slash", ">": "dot", "<": "comma", ":": "semicolon", '"': "apostrophe",
           "~": "grave_accent", "{": "bracket_left", "}": "bracket_right", "|": "backslash"}
# evdev codes of the same keys (linux/input-event-codes.h), for the hosted
# compositor's scripted input.
EVDEV = {"1": 2, "2": 3, "3": 4, "4": 5, "5": 6, "6": 7, "7": 8, "8": 9, "9": 10, "0": 11, "minus": 12, "equal": 13,
         "backspace": 14, "tab": 15, "q": 16, "w": 17, "e": 18, "r": 19, "t": 20, "y": 21, "u": 22, "i": 23,
         "o": 24, "p": 25, "bracket_left": 26, "bracket_right": 27, "ret": 28, "ctrl": 29, "a": 30, "s": 31,
         "d": 32, "f": 33, "g": 34, "h": 35, "j": 36, "k": 37, "l": 38, "semicolon": 39, "apostrophe": 40,
         "grave_accent": 41, "shift": 42, "backslash": 43, "z": 44, "x": 45, "c": 46, "v": 47, "b": 48, "n": 49,
         "m": 50, "comma": 51, "dot": 52, "slash": 53, "spc": 57, "esc": 1, "f10": 68, "pgup": 104, "pgdn": 109,
         "f2": 60, "f5": 63, "f7": 65, "delete": 111, "end": 107, "home": 102, "up": 103, "down": 108,
         "left": 105, "right": 106, "alt": 56, "super": 125, "f4": 62, "f8": 66, "print": 99}


def key_strokes(text: str) -> list[tuple[str, bool]]:
    """(qcode, shift) per character of US-layout text."""
    strokes = []
    for char in text:
        if char in QCODES:
            strokes.append((QCODES[char], False))
        elif char.isascii() and char.isupper():
            strokes.append((char.lower(), True))
        elif char in SHIFTED:
            strokes.append((SHIFTED[char], True))
        else:
            raise ValueError(f"cannot type {char!r} on the US layout")
    return strokes


# ---- files and logs ----------------------------------------------------------

EVENT = re.compile(EVENT_BODY + "$")
APP_KINDS = {"OK_PACKAGES": "packages", "OK_SHOT": "screenshot", "OK_CALC": "calc", "OK_VIEWER": "viewer",
             "OK_FILES": "files", "OK_LOGS": "logs", "OK_PREFS": "settings", "OK_TASKS": "tasks"}


def caught_up(text: str, marker: str, shown: int, event: int) -> bool:
    """An unchanged event can still be waiting for the preceding picture."""
    if shown >= event:
        return True
    matches = re.findall(rf"^{marker} unchanged={event} drawn=(\d+)\n", text, re.M)
    return bool(matches) and shown >= int(matches[-1])


def task_records(text: str, *, live: bool = False):
    """Join numbered parts before exposing the sample as one replay event."""
    parts = []
    event = None
    for line in text[:text.rfind("\n") + 1].splitlines():
        if not line.startswith("OK_TASKS "):
            continue
        if line.startswith("OK_TASKS fail=sample"):
            raise RuntimeError("task sample serialization failed")
        if line.startswith("OK_TASKS part="):
            match = re.fullmatch(r"OK_TASKS part=(\d+) index=(\d+) bytes=(\d+) data=([0-9a-f]+)", line)
            if (not match or event not in (None, match[1]) or int(match[2]) != len(parts) + 1
                    or int(match[3]) * 2 != len(match[4])):
                raise RuntimeError("bad task sample part")
            event = match[1]
            parts.append(match[4])
            continue
        if parts or " sample-parts=" in line:
            if not parts or line != f"OK_TASKS ev={event} sample-parts={len(parts)}":
                raise RuntimeError("incomplete task sample")
            line = f"OK_TASKS ev={event} sample={''.join(parts)}"
            parts, event = [], None
        yield line
    if parts and not live:
        raise RuntimeError("unfinished task sample")


def app_script(text: str, marker: str) -> tuple[list[str], dict]:
    """Build the application reference script from complete reports. A live
    view may end inside a line the client is still writing."""
    text = text[:text.rfind("\n") + 1]
    lines: list[str] = []
    events, frames, io = 0, [], []
    started = False
    for raw in task_records(text) if marker == "OK_TASKS" else text.split("\n"):
        if not raw.startswith(marker + " "):
            continue
        body = raw[len(marker) + 1:].strip()
        if body.startswith("ready "):
            ready = re.match(r"ready window=(\d+)x(\d+) font=(\d+) (?:path=([0-9a-f]*)|files=(\S+)|style=(\d+)|"
                             r"interval=\d+|chooser=1|mode=math|catalog=1)(?: language=(?P<language>\d))? title=(?P<title>[0-9a-f]+)"
                             r"(?: titles=(?P<fun>[0-9a-f]+),(?P<plain>[0-9a-f]+))?$", body)
            if not ready or started:
                raise RuntimeError(f"bad or repeated {marker} ready line: {body}")
            started = True
            kind = APP_KINDS[marker]
            lines.append(f"{kind} {ready.group(1)} {ready.group(2)} {ready.group(3)} {ready['title']}")
            if ready.group(4) is not None:
                lines.append(f"open {ready.group(4)}")
            elif ready.group(6) is not None:
                titles = f" {ready['fun']} {ready['plain']}" if ready["fun"] else ""
                lines.append(f"style {ready.group(6)}{titles}")
            elif ready.group(5) not in (None, "-"):
                lines += [f"open {item}" for item in ready.group(5).split(",")]
            if ready["language"] is not None:  # after the "open" lines, which come first
                lines.append(f"language {ready['language']}")
            continue
        if not started:
            continue
        if body == "async":
            lines.append("async")
        elif marker == "OK_FILES" and body.startswith(("reveal=", "preview=", "member=", "batch=", "owner=")):
            fields = re.fullmatch(r"reveal=([0-9a-f]+)|preview=(\d+)|member=([01]) size=(\d+) name=([0-9a-f]+)"
                                  r"|batch=(\d+) done=(\d+) kept=(\d+) gone=(\d+) left=(\d+) name=([0-9a-f]+|-)"
                                  r"|owner=(\d+) mode=(\d+) bytes=(\d+)", body)
            if not fields:
                raise RuntimeError(f"bad Files result: {body}")
            lines.append(" ".join([body.split("=")[0], *filter(None, fields.groups())]))
        elif marker == "OK_FILES" and body.startswith("place="):
            match = re.fullmatch(r"place=(\d+) path=([0-9a-f]+)", body)
            if match:
                lines.append(f"place {match[1]} {match[2]}")
        elif marker == "OK_FILES" and body.startswith("cwd="):
            match = re.fullmatch(r"cwd=([0-9a-f]+)", body)
            if match:
                lines.append(f"cwd {match[1]}")
        elif body.startswith("io=list "):
            m = re.match(r"io=list path=[0-9a-f]* result=(\d+) count=(\d+) data=([0-9a-f]*|-)$", body)
            if int(m.group(1)) == 0 and m.group(3) == "-" and int(m.group(2)):
                raise RuntimeError("a listing too large to replay")
            lines.append(f"list {m.group(1)} {m.group(3) if m.group(1) == '0' else '-'}")
            io.append({"op": "list", "result": int(m.group(1)), "count": int(m.group(2))})
        elif body.startswith("io=size "):
            m = re.match(r"io=size path=[0-9a-f]* result=(\d+) size=(\d+)(?: stamp=(\d+,\d+,\d+,-?\d+,\d+))?$", body)
            lines.append(" ".join(["size", *filter(None, m.groups())]))
        elif body.startswith("io=read "):
            m = re.match(r"io=read path=([0-9a-f]*) result=(\d+) bytes=(\d+) data=([0-9a-f]*|-)$", body)
            lines.append(f"read {m.group(2)} {m.group(4)}")
            io.append({"op": "read", "path": bytes.fromhex(m.group(1)).decode(errors="replace"),
                       "result": int(m.group(2)), "bytes": int(m.group(3))})
        elif body.startswith("copy result="):
            lines.append(f"copy {int(body.split('=')[1])}")
        elif body.startswith("io=kill "):
            m = re.match(r"io=kill pid=(\d+) signal=(\d+) result=(\d+)$", body)
            lines.append(f"op {m.group(3)}")
            io.append({"op": "kill", "pid": int(m.group(1)), "signal": int(m.group(2)), "result": int(m.group(3))})
        elif body.startswith("io="):
            m = re.match(r"io=(\w+) path=([0-9a-f]*) to=([0-9a-f]*|-) result=(-?\d+)$", body)
            result = int(m.group(4))
            if marker == "OK_FILES" and not result:
                result = {"view": -1, "logs": -5, "play": -6}.get(m.group(1), 0)
            lines.append(f"op {result}")
            io.append({"op": m.group(1), "path": bytes.fromhex(m.group(2)).decode(errors="replace"),
                       "to": "" if m.group(3) == "-" else bytes.fromhex(m.group(3)).decode(errors="replace"),
                       "result": int(m.group(4))})
        elif body.startswith("ev="):
            m = EVENT.match(body)
            if not m or int(m["ev"]) != events + 1:
                raise RuntimeError(f"{marker} event report gap or bad line: {body}")
            events += 1
            lines.append(event_line(m))
        elif body.startswith("frame="):
            m = re.match(r"frame=(\d+) events=(\d+) (.*) focus=(\d) digest=0x([0-9a-f]{8})$", body)
            frames.append({"frame": int(m.group(1)), "events": int(m.group(2)), "state": m.group(3),
                           "focus": int(m.group(4)), "digest": m.group(5)})
            lines.append(f"frame {m.group(1)} {m.group(2)} {m.group(5)} {m.group(4)}")
    if not started:
        raise RuntimeError(f"no {marker} ready line")
    return lines, {"events": events, "frames": frames, "io": io}


def viewer_script(text: str, picture: bytes) -> tuple[list[str], dict]:
    """The check supplies the fixture so reports need no picture bytes."""
    lines, summary = app_script(text, "OK_VIEWER")
    if lines.count("tick") != 1:
        raise RuntimeError("expected one completed picture")
    lines[lines.index("tick")] = "sample " + picture.hex()
    return lines, summary
