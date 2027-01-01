#!/usr/bin/env python3
"""Hosted model tests of the WT3.3 desktop applications (scope=model).

  run_host_tests.py --archives DIR --fonts DIR --scanner DIR --output NEW_DIR
                    [--compositor DIR] [--cc CC] [--cxx CXX] [--sanitize] [--seeds N]

Builds FreeType, HarfBuzz, libwayland-client, okgui, wlterm, wledit, the unit
tests and the reference renderer with the host compilers
(tools/build_desktop.py host), and the compositor with its in-memory seat
(tools/build_compositor.py host), then runs:

  unit       tests/desktop/unit_tests.c: UTF-8 and widths, the VT parser,
             keys, widgets, shaping with fallback, the editor core;
  repaint    tests/desktop/repaint_programs.py: random events on every
             program, each partial frame compared with a complete one;
  terminal   compositor -> wlterm -> the host's /bin/sh on a PTY, keys from
             the compositor's scripted input: `echo desk$((6*7))` prints
             desk42, `cat` of the CJK sample puts its ideographs in
             double-width cells, `exit` ends the session; every frame's
             digest equals the reference renderer's replay of the reported
             PTY bytes, and the compositor's last dumped frame shows the
             reference's last frame pixel for pixel;
  clipboard  two clients in one session, wledit and wlterm: lines selected
             in the terminal by mouse (a CJK line by triple click, words by
             double click and drag) are pasted into the editor and saved, the
             editor's text is pasted back into `cat > file` with and without
             bracketed paste, and undo removes a paste; every frame of both
             replayed; then a 300 KB document crosses from the editor to the
             terminal byte for byte, then pastes take the document over 1 MiB;
  packages   catalogue, review, admin exchange and opening frames;
  calc       decimal comparisons, input, clipboard and history, then frame replay;
  editor     compositor -> wledit in a scratch directory: type, Ctrl+S (the
             durable save), Ctrl+Q; reopen and compare; open the CJK sample
             through Ctrl+O; every frame replayed by the reference;
  clock      calendars, reminders, stopwatch, city times and window controls
  viewer     image format and mutation tests, controls and reference frames
  music      audio formats, conversion and mutation tests, the queue, the
             window and gapless playback into a model mixer;
  ime        unit tests of the pinyin engine (tests/desktop/ime_tests.c), then
             wlime with the editor and the terminal in one session: a sentence
             composed in the editor with its candidate window at the caret, a
             later page, a click, punctuation, Shift, Ctrl+Space and the
             panel's toggle, a word in the terminal; the saved bytes, every
             frame of the three programs, and the learned words over a
             restart, damaged ones included.

With --backend native --kernel-sdk DIR instead of --scanner, run the native
service model, program and shell unit tests and all repaint comparisons.
The native programs use their actual backend on the hosted service.

With --sanitize everything is built with ASan and UBSan. No guest and no
kernel code run here; the guest gate is scripts/test_desktop_apps.py.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import select
import socket
import subprocess
import sys
import threading
import time
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import desktop_session as ds  # noqa: E402
import repaint_programs  # noqa: E402

MODE = (640, 480)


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


class Session:
    """The host compositor (fake seat) running one client with arguments."""

    started: list[subprocess.Popen] = []

    def __init__(self, work: Path, compositor: Path, client: list[str], env: dict, mode: tuple[int, int] = MODE):
        self.work = work
        self.mode = mode
        work.mkdir(parents=True)
        (work / "dump").mkdir()
        self.fifo = work / "input"
        os.mkfifo(self.fifo)
        self.keep = os.open(self.fifo, os.O_RDWR | os.O_NONBLOCK)
        full = dict(env, COMPOSITOR_FAKE_INPUT=str(self.fifo), COMPOSITOR_FAKE_DUMP=str(work / "dump"),
                    COMPOSITOR_FAKE_MODE=f"{mode[0]}x{mode[1]}")
        self.process = subprocess.Popen([str(compositor), "--runtime-dir", str(work / "xdg"), "--xkb-root",
                                         env["XKB_ROOT"], "--exit-with-client", "--", *client], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=full,
                                        cwd=work)
        Session.started.append(self.process)
        self.output = bytearray()

    def text(self) -> str:
        return self.output.decode(errors="replace")

    def pump(self, timeout: float) -> None:
        readable, _, _ = select.select([self.process.stdout], [], [], timeout)
        if readable:
            chunk = os.read(self.process.stdout.fileno(), 65536)
            if not chunk and self.process.poll() is not None:
                raise AssertionError("session ended early:\n" + self.text()[-2000:])
            self.output.extend(chunk)

    def until(self, predicate, what: str, timeout: float = 120) -> None:
        deadline = time.monotonic() + timeout
        while not predicate(self.text()):
            if time.monotonic() > deadline:
                raise AssertionError(f"timeout waiting for {what}:\n" + self.text()[-3000:])
            self.pump(0.1)

    def settle(self, quiet: float = 0.8, marker: str | None = None) -> None:
        """Until no output (or, with `marker`, no new marker line: wllogs
        reports its follow ticks forever) arrived for `quiet` seconds."""
        def progress() -> int:
            return self.output.count(marker.encode()) if marker else len(self.output)
        last = progress()
        stamp = time.monotonic()
        while time.monotonic() - stamp < quiet:
            self.pump(0.1)
            if progress() != last:
                last = progress()
                stamp = time.monotonic()

    def key(self, name: str, down: bool) -> None:
        os.write(self.keep, f"key {ds.EVDEV[name]} {int(down)}\n".encode())

    def tap(self, name: str, modifier: str | tuple[str, ...] | None = None) -> None:
        modifiers = (modifier,) if isinstance(modifier, str) else modifier or ()
        # One write: a compositor that is slow between a press and its release
        # lets the client repeat the key.
        edges = [(held, 1) for held in modifiers] + [(name, 1), (name, 0)] + [(held, 0) for held in modifiers]
        os.write(self.keep, "".join(f"key {ds.EVDEV[key]} {down}\n" for key, down in edges).encode())
        time.sleep(0.02)

    def type(self, text: str) -> None:
        for name, shift in ds.key_strokes(text):
            self.tap(name, "shift" if shift else None)

    def move(self, x: int, y: int) -> None:
        """The pointer to (x, y): into the corner, then out."""
        os.write(self.keep, f"rel -9999 -9999\nrel {x} {y}\n".encode())
        time.sleep(0.02)

    def button(self, down: bool) -> None:
        os.write(self.keep, f"button {0x110} {int(down)}\n".encode())
        time.sleep(0.02)

    def click(self, x: int, y: int, count: int = 1) -> None:
        self.move(x, y)
        for _ in range(count):
            self.button(True)
            self.button(False)

    def drag(self, start: tuple[int, int], end: tuple[int, int], count: int = 1) -> None:
        """Press (the last of `count` clicks), move in steps, release."""
        self.click(*start, count - 1)
        self.move(*start)
        self.button(True)
        dx, dy = end[0] - start[0], end[1] - start[1]
        os.write(self.keep, f"rel {dx // 2} {dy // 2}\nrel {dx - dx // 2} {dy - dy // 2}\n".encode())
        time.sleep(0.05)
        self.button(False)

    def finish(self, timeout: float = 30) -> int:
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


def last_dump(session: Session) -> Path:
    """The screen with the pointer out of the windows' way, in the corner."""
    session.move(9998, 9998)
    session.settle(0.3, "OK_COMPOSITOR ")

    def presented(text: str) -> bool:  # the frame of the newest content completed
        contents = re.findall(r"OK_COMPOSITOR content surface=\d+ frame=(\d+) ", text)
        # (its record is thinned out after frame 400)
        return not contents or int(contents[-1]) > 400 or f"OK_COMPOSITOR frame={contents[-1]} " in text
    session.until(presented, "the newest content's present")
    dumps = sorted(session.work.glob("dump/frame-*.ppm"), key=lambda p: int(re.search(r"(\d+)", p.name).group(1)))
    if not dumps:
        raise AssertionError("the compositor dumped no frame")
    width, height = session.mode
    size = 3 * width * height + len(f"P6\n{width} {height}\n255\n")
    session.until(lambda _: dumps[-1].stat().st_size >= size, "the complete frame dump", timeout=30)
    return dumps[-1]


def check_reference(name: str, parse, session: Session, tools: dict,
                    window: re.Match | tuple[int, int, int, int]) -> tuple[dict, dict]:
    """The window shows the replay of what `parse` finds in the trace; the
    replay's counts and the summary `parse` gives."""
    screen = read_ppm(last_dump(session))
    script, summary = parse(session.text())
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, name)
    if replay["status"] != 0 or replay["mismatched"] or not replay["frames"]:
        raise AssertionError(f"{name}: reference replay failed: {replay['output']}")
    x, y = (int(window.group(3)), int(window.group(4))) if isinstance(window, re.Match) else window[:2]
    differing = ds.compare_window(screen, read_ppm(replay["ppm"]), x, y)
    if differing:
        raise AssertionError(f"{name}: the last presented frame differs from the reference in {differing} pixels")
    return {"frames": replay["frames"], "rows": replay["rows"]}, summary


def scenario_terminal(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    sample = tools["share"] / "desktop-apps/cjk-sample.txt"
    session = Session(work, compositor, [str(tools["bin"] / "wlterm"), "--font-dir", str(tools["fonts"]), "--",
                                         "/bin/sh"], env)
    session.until(lambda t: "OK_TERM ready" in t and ds.TERM_FRAME.search(t), "the terminal's first frame")
    session.settle()
    session.type("echo desk$((6*7))\n")
    session.until(lambda t: any(r["text"] == "desk42" for r in ds.terminal_script(t)[1]["screen"].values()),
                  "desk42 on the screen")
    session.settle()
    session.type(f"cat {sample}\n")
    session.until(lambda t: any(r["text"].startswith("中文显示测试") for r in ds.terminal_script(t)[1]["screen"].values()),
                  "the CJK sample on the screen")
    session.settle()
    session.tap("f", ("ctrl", "shift"))
    session.type("desk42")
    session.until(lambda t: re.search(r"OK_TERM find=.* 6465736b3432\n", t), "the terminal find bar")
    session.settle()
    replay, summary = check_reference("terminal", ds.terminal_script, session, tools, ds.MAPPED.search(session.text()))
    first = next(row for row in summary["screen"].values() if row["text"].startswith("中文显示测试"))
    if first["wide"] != [0, 2, 4, 6, 8, 10] or ds.column_of(first, "ABC") != 13:
        raise AssertionError(f"CJK cells are not double width: {first}")
    if {k: v for k, v in replay["rows"].items() if v["text"]} != \
            {k: v for k, v in summary["screen"].items() if v["text"]}:
        raise AssertionError("the reference's screen differs from the terminal's report")
    if summary["frames"][-1]["select"] == "-":
        raise AssertionError("the terminal did not select the match")
    session.tap("esc")
    # A job that keeps the terminal open does not keep the window.
    session.type("sleep 60 &\nexit\n")
    session.until(lambda t: "OK_TERM child=exited status=0" in t, "the shell's exit")
    code = session.finish()
    if code != 0 or "OK_COMPOSITOR exit=0 client_exit=0" not in session.text():
        raise AssertionError(f"terminal session ended with {code}")
    # A program that ignores the hangup does not either, once the user confirmed.
    stubborn = Session(work / "stubborn", compositor, [str(tools["bin"] / "wlterm"), "--font-dir", str(tools["fonts"]),
                                                       "--", "/bin/sh", "-c", "trap '' HUP; echo deaf; sleep 20"], env)
    stubborn.until(lambda t: "OK_TERM ready" in t and any(r["text"] == "deaf" for r in ds.terminal_script(t)[1]["screen"].values()),
                   "the program that ignores SIGHUP")
    stubborn.settle()
    stubborn.tap("q", ("ctrl", "shift"))
    stubborn.settle()
    stubborn.tap("q", ("ctrl", "shift"))
    stubborn.until(lambda t: "OK_TERM child=left" in t, "the terminal leaving")
    if stubborn.finish() != 0:
        raise AssertionError("the terminal failed after leaving its program")
    if re.search(r"OK_TERM key=\d|OK_COMPOSITOR input=key code=\d", session.text()):
        raise AssertionError("terminal keys leaked into the trace")
    digests = {frame["digest"] for frame in summary["frames"]}
    return {"frames": replay["frames"], "pty_bytes": summary["pty_bytes"], "cjk_row": first,
            "compositor": ds.compositor_matches(session.text(), digests)}


def editor_checkpoint(session: Session, tools: dict, name: str) -> dict:
    """Replay the editor's markers so far; the last dumped frame must show the
    reference's last frame (taken before the editor quits and unmaps)."""
    session.settle()
    screen = read_ppm(last_dump(session))
    text = session.text()
    script, summary = ds.editor_script(text)
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, name)
    if replay["status"] != 0 or replay["mismatched"]:
        raise AssertionError(f"{name}: editor replay failed: {replay['output']}")
    window = ds.MAPPED.search(text)
    differing = ds.compare_window(screen, read_ppm(replay["ppm"]), int(window.group(3)),
                                  int(window.group(4)))
    if differing:
        raise AssertionError(f"{name}: the presented frame differs from the reference in {differing} pixels")
    return {"frames": replay["frames"], "events": summary["events"]}


def editor_session(work: Path, compositor: Path, tools: dict, env: dict, path: Path, steps) -> dict:
    session = Session(work, compositor, [str(tools["bin"] / "wledit"), "--font-dir", str(tools["fonts"]), str(path)],
                      env)
    session.until(lambda t: "OK_EDIT io=load" in t and "OK_EDIT frame=" in t, "the editor's first load and frame")
    session.settle()
    frames = session.text().count("OK_EDIT frame=")
    expected = ds.editor_script(session.text())[1]["events"] + 2
    session.tap("ctrl")
    session.until(lambda t: f"OK_EDIT unchanged={expected} " in t, "ignored modifier and release")
    session.settle()
    if frames != session.text().count("OK_EDIT frame="):
        raise AssertionError("ignored editor input redrew the window")
    checkpoints = steps(session)
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_EDIT exit=0" in t, "the editor's exit")
    code = session.finish()
    script, summary = ds.editor_script(session.text())
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, "editor")
    if replay["status"] != 0 or replay["mismatched"] or code != 0:
        raise AssertionError(f"editor replay or exit failed ({code}): {replay['output']}")
    return {"frames": replay["frames"], "io": summary["io"], "events": summary["events"], "checkpoints": checkpoints}


def scenario_packages(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    session = Session(work, compositor, [str(tools["bin"] / "wlpkg"), "--font-dir", str(tools["fonts"])], env)
    session.until(lambda t: " browse=1 " in t, "package list or unavailable message")
    result = app_checkpoint(session, tools, "OK_PACKAGES", "packages")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_PACKAGES exit=0" in t, "package manager exit")
    if session.finish() or re.search(r"^OK_PACKAGES .*key=", session.text(), re.M):
        raise AssertionError("package manager failed or reported keys")
    return result


def scenario_calc(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    session = Session(work, compositor, [str(tools["bin"] / "wlcalc"), "--font-dir", str(tools["fonts"])], env)
    session.until(lambda t: "OK_CALC frame=" in t, "calculator window")
    session.type("0.1+0.2\n")
    session.until(lambda t: "result=0.3 error=0" in t, "exact decimal sum")
    session.tap("c", "ctrl")
    session.until(lambda t: "OK_CALC copy result=0" in t, "calculator copy")
    session.tap("v", "ctrl")
    session.until(lambda t: "paste=302e33 " in t, "calculator paste")
    session.type("*10\n")
    session.until(lambda t: "result=3 error=0 base=0 history=2" in t, "pasted expression")
    session.tap("up")
    session.tap("up")
    session.until(lambda t: "result=0.3 error=0 base=0 history=2" in t, "history recall")
    result = app_checkpoint(session, tools, "OK_CALC", "calc")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_CALC exit=0" in t, "calculator exit")
    if session.finish():
        raise AssertionError("calculator failed")
    return result


def scenario_editor(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    documents = work / "documents"
    documents.mkdir(parents=True)
    path = documents / "notes.txt"
    content = "Hello durable desktop\nLine 2: 42"

    def write(session: Session):
        session.type(content)
        session.tap("s", "ctrl")
        session.until(lambda t: "OK_EDIT io=save" in t, "the save")
        return [editor_checkpoint(session, tools, "saved")]

    def reopen(session: Session):
        reopened = editor_checkpoint(session, tools, "reopened")
        session.tap("h", "ctrl")
        session.type("desktop\twindow")
        session.tap("ret", "ctrl")
        replaced = editor_checkpoint(session, tools, "replaced")
        session.tap("z", "ctrl")
        session.tap("esc")
        session.tap("o", "ctrl")
        entry = str(tools["share"] / "desktop-apps/cjk-sample.txt")
        # The caret is at the end of the old path: erase it.
        for _ in range(len(str(path))):
            session.tap("backspace")
        session.type(entry + "\n")
        session.until(lambda t: t.count("OK_EDIT io=load") >= 2, "the CJK sample's load")
        return [reopened, replaced, editor_checkpoint(session, tools, "cjk")]

    first = editor_session(work / "write", compositor, tools, env, path, write)
    if path.read_text() != content or list(documents.iterdir()) != [path]:
        raise AssertionError(f"saved document differs: {path.read_bytes()!r}")
    second = editor_session(work / "reopen", compositor, tools, env, path, reopen)
    loads = [entry for entry in second["io"] if entry["op"] == "load"]
    if loads[0] != {"op": "load", "result": 0, "bytes": len(content.encode())} or loads[1]["result"] != 0:
        raise AssertionError(f"reopen loads: {loads}")
    return {"write": first, "reopen": second, "fnv": f"0x{ds.fnv1a(content.encode()):08x}"}


def app_checkpoint(session: Session, tools: dict, marker: str, name: str) -> dict:
    """Replay the application session and compare the last frame with the dump."""
    session.settle(marker=marker + " frame=")
    screen = read_ppm(last_dump(session))
    text = session.text()
    if marker == "OK_VIEWER":
        script, summary = ds.viewer_script(text, (tools["share"] / "desktop-apps/ridge.ppm").read_bytes())
    else:
        script, summary = ds.app_script(text, marker)
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, name)
    if replay["status"] != 0 or replay["mismatched"] or not replay["frames"]:
        raise AssertionError(f"{name}: replay failed: {replay['output']}")
    window = ds.MAPPED.search(text)
    differing = ds.compare_window(screen, read_ppm(replay["ppm"]), int(window.group(3)),
                                  int(window.group(4)))
    if differing:
        raise AssertionError(f"{name}: the presented frame differs from the reference in {differing} pixels")
    return {"frames": replay["frames"], "events": summary["events"], "io": summary["io"]}


CLIP_MODE = (1280, 800)


def two_clients(work: Path, compositor: Path, tools: dict, env: dict, document: Path) -> Session:
    """One session with wledit on `document` and wlterm with a shell."""
    fonts, binaries = tools["fonts"], tools["bin"]
    command = (f"'{binaries}/wledit' --font-dir '{fonts}' '{document}' & "
               f"exec '{binaries}/wlterm' --font-dir '{fonts}' -- /bin/sh")
    session = Session(work, compositor, ["/bin/sh", "-c", command], env, CLIP_MODE)
    session.until(lambda t: "OK_EDIT io=load" in t and "OK_EDIT frame=" in t and
                  ds.TERM_FRAME.search(t) is not None and
                  len(ds.MAPPED.findall(t)) == 2, "both windows")
    session.settle()
    return session


class Windows:
    """The two windows side by side (both open in the middle of the screen),
    and points in them."""

    def __init__(self, session: Session):
        self.session = session
        # The one on top first. Each is held where the other, once at its
        # place, does not cover it.
        top = ds.MAPPED.findall(session.text())[-1][1].rsplit(".", 1)[1]
        places = {"editor": (8, 60, 90), "terminal": (600, 60, 300)}
        found = {app: self.place(app, *places[app]) for app in sorted(places, key=lambda app: app != top)}
        self.editor, self.terminal = found["editor"], found["terminal"]

    def place(self, app: str, x: int, y: int, hold: int) -> tuple[int, int, int, int]:
        """Drag a window by its title bar to (x, y); its rectangle."""
        session = self.session
        window = ds.window_of(session.text(), app)
        if window[:2] == (x, y):
            return window
        grabs = session.text().count("OK_COMPOSITOR grab=move ")
        session.move(window[0] + hold, window[1] + 10)
        session.button(True)
        # The client asks for the move. After the release the compositor
        # refuses it, so the button stays down however slow the client is.
        session.until(lambda t: t.count("OK_COMPOSITOR grab=move ") > grabs, f"the {app} window's move grab")
        os.write(session.keep, f"rel {x - window[0]} {y - window[1]}\n".encode())
        session.button(False)  # the compositor reports the place at the release
        session.until(lambda t: ds.window_of(t, app)[:2] == (x, y), f"the {app} window at {(x, y)}")
        session.settle(0.4)
        return ds.window_of(session.text(), app)

    def corner(self, window: tuple[int, int, int, int]) -> tuple[int, int]:
        return window[0] + 30, window[1] + window[3] - 60

    def focus_editor(self) -> None:
        """Click into the editor; its text input is the active one. What is
        typed before that is dropped with the last field's."""
        released = "OK_COMPOSITOR input=button code=272 state=0 "
        clicks = self.session.text().count(released)
        surface = re.findall(r"toplevel=mapped surface=(\d+) .*? app_id=org\.obfuscationos\.editor ",
                             self.session.text())[-1]
        self.session.click(*self.corner(self.editor))

        def active(text: str) -> bool:
            states = re.findall(r"OK_COMPOSITOR text_input=(\w+) surface=(\d+)\n", text)
            return text.count(released) > clicks and bool(states) and states[-1] == ("active", surface)
        self.session.until(active, "the editor's text input after the click")

    def cell(self, row: int, column: int) -> tuple[int, int]:
        """The left part of a terminal cell."""
        x, y = ds.cell_point(ds.terminal_script(self.session.text())[1], row, column)
        return self.terminal[0] + x, self.terminal[1] + y


def screen_row(session: Session, predicate) -> tuple[int, dict]:
    screen = ds.terminal_script(session.text())[1]["screen"]
    found = [(index, row) for index, row in screen.items() if predicate(row["text"])]
    if not found:
        raise AssertionError(f"no such row on the terminal: {screen}")
    return found[-1]


def pasted(text: str) -> list[bytes]:
    return [bytes.fromhex(h) for h in re.findall(r"OK_EDIT ev=\d+ paste=([0-9a-f]+) ", text)]


def scenario_clipboard(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    work.mkdir(parents=True)
    document, back, bracketed = work / "clip.txt", work / "back.txt", work / "bracketed.txt"
    sample = tools["share"] / "desktop-apps/cjk-sample.txt"
    session = two_clients(work / "session", compositor, tools, env, document)
    where = Windows(session)
    session.click(*where.corner(where.terminal))
    session.type(f"head -n 1 {sample}; echo alpha beta/gamma delta\n")
    session.until(lambda t: any(r["text"] == "alpha beta/gamma delta" for r in
                                ds.terminal_script(t)[1]["screen"].values()), "the lines to copy")
    session.settle()
    line, cjk = screen_row(session, lambda t: t.startswith("中文显示测试"))
    words, _ = screen_row(session, lambda t: t == "alpha beta/gamma delta")

    def copies(count: int, how) -> None:
        how()
        session.tap("c", ("ctrl", "shift"))
        session.until(lambda t: len(re.findall(r"OK_TERM copy bytes=\d+ fnv=0x[0-9a-f]{8} result=0", t)) == count,
                      f"copy {count} in the terminal")

    def paste_into_editor(count: int) -> None:
        session.click(*where.corner(where.editor))
        session.tap("end", "ctrl")
        session.tap("v", "ctrl")
        session.until(lambda t: len(pasted(t)) == count, f"paste {count} in the editor")

    def into_terminal(count: int) -> None:
        session.click(*where.corner(where.terminal))
        session.tap("v", ("ctrl", "shift"))
        session.until(lambda t: len(re.findall(r"OK_TERM paste bytes=", t)) == count, f"paste {count} in the terminal")

    # A line, a word that is a path, and words by dragging on from the first.
    copies(1, lambda: session.click(*where.cell(line, 4), 3))
    paste_into_editor(1)
    session.type("\n")
    time.sleep(0.5)  # no double click with the presses above
    session.click(*where.corner(where.terminal))
    time.sleep(0.5)
    copies(2, lambda: session.click(*where.cell(words, 8), 2))
    paste_into_editor(2)
    session.type(" ")
    session.click(*where.corner(where.terminal))
    time.sleep(0.5)
    copies(3, lambda: session.drag(where.cell(words, 2), where.cell(words, 13), 2))
    paste_into_editor(3)
    text = session.text()
    expected = [cjk["text"].encode(), b"beta/gamma", b"alpha beta/gamma"]
    if pasted(text) != expected:
        raise AssertionError(f"pasted {pasted(text)}, expected {expected}")
    session.tap("z", "ctrl")                    # the last paste goes ...
    session.tap("y", "ctrl")                    # ... and comes back
    session.tap("s", "ctrl")
    session.until(lambda t: "OK_EDIT io=save" in t, "the save")
    content = expected[0] + b"\n" + expected[1] + b" " + expected[2]
    if document.read_bytes() != content:
        raise AssertionError(f"the saved document is {document.read_bytes()!r}, not {content!r}")
    # Back: all of the editor's text into a file through the terminal.
    session.tap("a", "ctrl")
    session.tap("c", "ctrl")
    session.until(lambda t: "OK_EDIT copy bytes=" in t, "the editor's copy")
    session.click(*where.corner(where.terminal))
    session.type(f"cat > {back}\n")
    session.settle()
    into_terminal(1)
    session.type("\n")
    session.tap("d", "ctrl")
    session.type(f"printf '\\033[?2004h'; cat -v > {bracketed}\n")
    session.settle()
    into_terminal(2)
    session.type("\n")
    session.tap("d", "ctrl")
    session.type("printf '\\033[?2004l'; echo done$((40+2))\n")
    session.until(lambda t: any(r["text"] == "done42" for r in ds.terminal_script(t)[1]["screen"].values()), "done42")
    if back.read_bytes() != content + b"\n":
        raise AssertionError(f"the terminal got {back.read_bytes()!r}")
    wrapped = bracketed.read_bytes()
    if not wrapped.startswith(b"^[[200~") or not wrapped.endswith(b"beta/gamma^[[201~\n"):
        raise AssertionError(f"bracketed paste: {wrapped!r}")
    # Both clients' frames, the terminal's window on top.
    session.settle()
    first, summary = check_reference("clip-terminal", ds.terminal_script, session, tools, where.terminal)
    if not any(frame["select"] != "-" for frame in summary["frames"]):
        raise AssertionError("no terminal frame shows a selection")
    session.click(*where.corner(where.editor))
    session.settle()
    second, edit = check_reference("clip-editor", ds.editor_script, session, tools, where.editor)
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_EDIT exit=0" in t, "the editor's exit")
    back = work / "after-close.txt"
    session.type(f"cat > {back}\n")
    session.settle()
    into_terminal(3)
    session.type("\n")
    session.tap("d", "ctrl")
    session.type("exit\n")
    if session.finish() != 0 or back.read_bytes() != content + b"\n":
        raise AssertionError("paste after closing the editor failed")
    return {"terminal_frames": first["frames"], "editor_frames": second["frames"], "editor_events": edit["events"],
            "pastes": [item.decode() for item in expected], "large": large_clipboard(work, compositor, tools, env)}


def large_clipboard(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    """More than a pipe and a PTY hold: neither program may block on it."""
    document, back = work / "large.txt", work / "large-back.txt"
    content = "".join(f"{index:06d} 中文 {'x' * 40}\n" for index in range(5300)).encode()
    document.write_bytes(content)
    session = two_clients(work / "large", compositor, tools, env, document)
    where = Windows(session)
    session.click(*where.corner(where.editor))
    session.tap("a", "ctrl")
    session.tap("c", "ctrl")
    session.until(lambda t: f"OK_EDIT copy bytes={len(content)} " in t, "the large copy")
    session.click(*where.corner(where.terminal))
    session.type(f"stty -echo; cat > {back}\n")
    session.settle()
    session.tap("v", ("ctrl", "shift"))
    session.until(lambda t: f"OK_TERM paste bytes={len(content)} " in t, "the large paste")
    deadline = time.monotonic() + 60
    while back.stat().st_size < len(content) and time.monotonic() < deadline:
        session.pump(0.1)
    if back.read_bytes() != content:
        raise AssertionError(f"the large paste arrived as {back.stat().st_size} of {len(content)} bytes")
    session.tap("d", "ctrl")
    session.type("stty echo\n")
    # The third paste crosses the old 1 MiB boundary.
    session.click(*where.corner(where.editor))
    for count in range(1, 4):
        session.tap("end", "ctrl")
        session.tap("v", "ctrl")
        session.until(lambda t: len(re.findall(rf"OK_EDIT ev=\d+ paste=- bytes={len(content)} ", t)) == count,
                      f"large paste {count} in the editor")
    session.settle()
    sizes = [int(size) for size in re.findall(r"OK_EDIT frame=\d+ events=\d+ bytes=(\d+) ", session.text())]
    if max(sizes) != 4 * len(content) or sizes[-1] != 4 * len(content):
        raise AssertionError(f"document sizes after the pastes: {sorted(set(sizes))}")
    frames = session.text().count("OK_EDIT frame=")
    session.tap("q", "ctrl")
    session.until(lambda t: t.count("OK_EDIT frame=") > frames, "the discard warning")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_EDIT exit=0" in t, "the editor's exit")
    session.type("exit\n")
    if session.finish() != 0:
        raise AssertionError("the large clipboard session failed")
    return {"bytes": len(content), "document": sizes[-1]}


def files_replay(work: Path, tools: dict) -> None:
    tree = work / "tree"
    tree.mkdir(parents=True)
    (tree / " a").touch()
    (tree / "link").symlink_to(".")
    (work / "via").symlink_to("tree")
    with zipfile.ZipFile(tree / "bundle.zip", "w") as archive:
        archive.writestr("note", "hi")
        archive.writestr("docs/", "")
    (work / "settings").write_text("locale=zh\n")
    env = dict(os.environ, OKGUI_TRACE="1", HOME=str(work), XDG_RUNTIME_DIR=str(work), VIA=str(work / "via"),
               OKGUI_SETTINGS=str(work / "settings"), OKGUI_NAMES=str(tools["share"] / "okgui/names.tsv"))
    report = subprocess.check_output([tools["bin"] / "files_client_tests", tools["fonts"], "--replay"],
                                     cwd=work, env=env, text=True, timeout=30)
    script, summary = ds.app_script(report, "OK_FILES")
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, work, "files")
    if replay["status"] or replay["mismatched"] or replay["frames"] != 7 or "blur" not in script:
        raise AssertionError(f"Files replay failed: {replay['output']}")
    if [item["op"] for item in summary["io"] if item["op"] != "list"] != ["info", "extract", "remove", "restore"]:
        raise AssertionError(f"Files results differ: {summary['io']}")


def scenario_files(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    root = work / "tree"
    (root / "docs").mkdir(parents=True)
    (root / "notes.txt").write_text("Hello durable desktop\nLine 2: 42")
    (work / "via").symlink_to("tree")       # the window works on the folder that the link names
    long_name = "renamed-with-a-name-longer-than-the-old-31-byte-limit.txt"
    session = Session(work / "session", compositor, [str(tools["bin"] / "wlfiles"), "--font-dir", str(tools["fonts"]),
                                                     "--editor", str(tools["bin"] / "wledit"), str(work / "via")], env)
    session.until(lambda t: "OK_FILES io=list" in t and "OK_FILES frame=" in t, "the file manager's first frame")
    session.settle()
    session.tap("end")                      # notes.txt (after the folder)
    session.tap("n", "ctrl")
    for _ in "notes.txt":
        session.tap("backspace")
    session.type("scratch.txt")
    session.tap("f5")                       # copy
    session.until(lambda t: "OK_FILES io=copy" in t, "the copy")
    session.tap("n", "ctrl")
    for _ in "scratch.txt":
        session.tap("backspace")
    session.type(long_name)
    session.tap("f2")                       # rename the copy to a long name
    session.until(lambda t: "OK_FILES io=rename" in t, "the rename")
    session.tap("tab")
    session.tap("tab")                      # name field -> Open ... back to the list
    checkpoint = app_checkpoint(session, tools, "OK_FILES", "files")
    text = session.text()
    io = ds.app_script(text, "OK_FILES")[1]["io"]
    if [entry["result"] for entry in io if entry["op"] in ("copy", "rename")] != [0, 0]:
        raise AssertionError(f"files operations failed: {io}")
    if f"OK_FILES cwd={str(root).encode().hex()}" not in text or any("/via" in entry.get("path", "") for entry in io):
        raise AssertionError(f"files stayed on the link: {io}")
    if sorted(p.name for p in root.iterdir()) != sorted(["docs", "notes.txt", long_name]) or \
            (root / long_name).read_text() != "Hello durable desktop\nLine 2: 42":
        raise AssertionError(f"tree after copy and rename: {sorted(p.name for p in root.iterdir())}")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_FILES exit=0" in t, "the file manager's exit")
    code = session.finish()
    title = ds.MAPPED.search(session.text()).group(1)
    if code != 0:
        raise AssertionError(f"files session ended with {code}")
    return {"checkpoint": checkpoint, "title": title}


def scenario_screenshot(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    session = Session(work, compositor, [str(tools["bin"] / "wlshot"), "--font-dir", str(tools["fonts"])], env)
    session.until(lambda t: "OK_SHOT frame=" in t, "the chooser")
    for key in ("right", "right", "tab", "right"):
        session.tap(key)
    session.until(lambda t: "mode=2 delay=1" in t, "rectangle with delay")
    result = app_checkpoint(session, tools, "OK_SHOT", "chooser")
    session.tap("ret")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_SHOT exit=0" in t, "the chooser's exit")
    if session.finish() or "OK_SHOT saved=" in session.text():
        raise AssertionError("a standalone client has no capture grant")
    return result


def scenario_viewer(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    work.mkdir(parents=True)
    picture = work / "picture.txt"
    picture.write_bytes((tools["share"] / "desktop-apps/ridge.ppm").read_bytes())
    session = Session(work / "session", compositor, [str(tools["bin"] / "wlviewer"), "--font-dir",
                      str(tools["fonts"]), str(picture)], env)
    session.until(lambda t: "image=16x12" in t, "the picture")
    session.tap("r")
    session.tap("1")
    session.until(lambda t: "turns=1 zoom=65536" in t, "actual size")
    session.tap("f")
    session.tap("equal")
    session.drag((320, 240), (360, 260))
    checkpoint = app_checkpoint(session, tools, "OK_VIEWER", "viewer")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_VIEWER exit=0" in t, "the viewer's exit")
    if session.finish():
        raise AssertionError("viewer session failed")
    return {"checkpoint": checkpoint}


def scenario_logs(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    work.mkdir(parents=True)
    log = work / "follow.log"
    log.write_text("first line\n")
    session = Session(work / "session", compositor, [str(tools["bin"] / "wllogs"), "--font-dir", str(tools["fonts"]),
                                                     "--interval", "200", "--source", "3", str(log)], env)
    session.until(lambda t: "OK_LOGS ready" in t and "OK_LOGS frame=" in t, "the log viewer's first frame")
    for index in range(2, 5):
        with log.open("a") as stream:
            stream.write(f"appended line {index}\n")
        session.until(lambda t, index=index: re.search(rf"OK_LOGS frame=\d+ events=\d+ source=3 lines={index} ", t)
                      is not None, f"line {index} followed")
    session.tap("l", "ctrl")
    session.type("appended")
    session.tap("f", "ctrl")
    session.type("line\n")
    checkpoint = app_checkpoint(session, tools, "OK_LOGS", "logs")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_LOGS exit=0" in t, "the log viewer's exit")
    code = session.finish()
    if code != 0:
        raise AssertionError(f"logs session ended with {code}")
    return {"checkpoint": checkpoint, "title": ds.MAPPED.search(session.text()).group(1)}


def tasks_checkpoint(session: Session, tools: dict, name: str) -> dict:
    """app_checkpoint between two samples: the screen first, then its replay."""
    def digests(pattern: str) -> str:
        return re.findall(pattern + r".* digest=(0x[0-9a-f]{8})\n", session.text())[-1]

    for _ in range(20):
        session.settle(marker="OK_TASKS frame=")
        drawn = digests("OK_TASKS frame=")
        screen = read_ppm(last_dump(session))
        if digests("OK_TASKS frame=") == drawn == digests("OK_COMPOSITOR content surface="):
            break
    else:
        raise AssertionError("the task manager never rests between samples")
    script, summary = ds.app_script(session.text(), "OK_TASKS")
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, name)
    if replay["status"] != 0 or replay["mismatched"] or not replay["frames"]:
        raise AssertionError(f"{name}: replay failed: {replay['output']}")
    window = ds.MAPPED.search(session.text())
    differing = ds.compare_window(screen, read_ppm(replay["ppm"]), int(window.group(3)), int(window.group(4)))
    if differing:
        raise AssertionError(f"{name}: the presented frame differs from the reference in {differing} pixels")
    return {"frames": replay["frames"], "events": summary["events"], "io": summary["io"]}


def scenario_tasks(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    """wltasks over real processes of this test, named by a directory of links
    into /proc so that it neither sees nor can end any other: one ends when
    asked, one only when forced, and PID 1 is refused. The window is Chinese."""
    work.mkdir(parents=True)
    (work / "settings.conf").write_text("locale = zh\n")
    env = dict(env, OKGUI_SETTINGS=str(work / "settings.conf"))
    proc = work / "proc"
    proc.mkdir()
    for name in ("stat", "meminfo", "uptime", "1"):
        (proc / name).symlink_to(f"/proc/{name}")
    polite = subprocess.Popen(["/bin/sleep", "600"])
    session = None
    stubborn = subprocess.Popen(["/bin/sh", "-c", "trap '' TERM; echo set; while :; do :; done"], stdout=subprocess.PIPE)
    try:
        stubborn.stdout.readline()
        for child in (polite, stubborn):
            (proc / str(child.pid)).symlink_to(f"/proc/{child.pid}")
        session = Session(work / "session", compositor, [str(tools["bin"] / "wltasks"), "--font-dir",
                                                         str(tools["fonts"]), "--interval", "2000", "--proc", str(proc)], env)
        session.until(lambda t: re.search(r"OK_TASKS frame=\d+ events=[2-9] tasks=3 shown=3 ", t) is not None,
                      "a second sample of three tasks")

        def shown(name: str, count: int) -> None:
            session.tap("f", "ctrl")
            session.tap("a", "ctrl")
            session.type(name)
            session.until(lambda t: re.findall(r"OK_TASKS frame=\d+ events=\d+ tasks=\d+ shown=(\d+) ", t)[-1] == str(count),
                          f"the search for {name}")
            session.tap("down")

        def kills() -> list[dict]:
            return [item for item in ds.app_script(session.text(), "OK_TASKS")[1]["io"] if item["op"] == "kill"]

        # Down goes from the search to the first task found; Tab would go over the buttons.
        session.tap("f", "ctrl")
        session.type("1")
        session.tap("down")
        session.tap("2", "ctrl")
        session.tap("home")
        session.until(lambda t: re.search(r"OK_TASKS frame=\d+ .* selected=1 ", t) is not None, "PID 1 selected")
        session.tap("delete")
        session.settle(marker="OK_TASKS frame=")
        refused = tasks_checkpoint(session, tools, "refused")
        if kills() or "step=1" in session.text():
            raise AssertionError("PID 1 was not refused")
        shown(str(polite.pid), 1)
        session.tap("delete")
        session.until(lambda t: "step=1" in t, "the question")
        session.tap("tab", "shift")
        session.tap("ret")
        session.until(lambda t: f"io=kill pid={polite.pid} signal=15 result=0" in t, "SIGTERM")
        if polite.wait(timeout=10) != -15:
            raise AssertionError(f"the polite task ended with {polite.returncode}")
        session.until(lambda t: "tasks=2 " in t, "the ended task gone")
        shown(str(stubborn.pid), 1)
        session.tap("delete")
        session.tap("tab", "shift")
        session.tap("ret")
        session.until(lambda t: f"io=kill pid={stubborn.pid} signal=15 result=0" in t, "SIGTERM to the stubborn task")
        session.until(lambda t: "step=3" in t, "the forced end offered")
        forced = tasks_checkpoint(session, tools, "forced")
        if stubborn.poll() is not None:
            raise AssertionError("the stubborn task ended when asked")
        session.tap("tab", "shift")
        session.tap("ret")
        session.until(lambda t: f"io=kill pid={stubborn.pid} signal=9 result=0" in t, "SIGKILL")
        if stubborn.wait(timeout=10) != -9:
            raise AssertionError(f"the stubborn task ended with {stubborn.returncode}")
        session.until(lambda t: "tasks=1 " in t, "the killed task gone")
        checkpoint = tasks_checkpoint(session, tools, "tasks")
        session.tap("q", "ctrl")
        session.until(lambda t: "OK_TASKS exit=0" in t, "the task manager's exit")
        if (code := session.finish()) != 0:
            raise AssertionError(f"tasks session ended with {code}")
        return {"refused": refused, "forced": forced, "checkpoint": checkpoint}
    finally:
        for child in (polite, stubborn, *([session.process] if session else [])):
            if child.poll() is None:
                child.kill()
                child.wait()


def prefs_titles(text: str) -> tuple[str, list[str]]:
    """The settings window's first title and the titles it changed to."""
    ready = re.search(r"OK_PREFS ready [^\n]* title=([0-9a-f]+) titles=([0-9a-f]+),([0-9a-f]+)\n", text)
    if not ready:
        raise AssertionError("no OK_PREFS ready line with the titles of both styles")
    retitles = [bytes.fromhex(h).decode() for h in re.findall(r"OK_PREFS retitle=([0-9a-f]+)\n", text)]
    return bytes.fromhex(ready.group(1)).decode(), retitles


def scenario_settings(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    """wlsettings on a fresh install: 正常名 selected and the title
    "Settings"; Left chooses 整活名, saves it and retitles the window
    "Upsettings"; Right goes back to 正常名 and "Settings"."""
    work.mkdir(parents=True)
    settings = work / "settings.conf"
    run_env = dict(env, OKGUI_SETTINGS=str(settings))
    session = Session(work / "session", compositor, [str(tools["bin"] / "wlsettings"), "--font-dir",
                                                     str(tools["fonts"])], run_env)
    session.until(lambda t: "OK_PREFS ready" in t and "OK_PREFS frame=" in t, "the settings window's first frame")
    session.settle(marker="OK_PREFS frame=")
    first = re.search(r"OK_PREFS ready [^\n]* style=(\d+) ", session.text())
    if int(first.group(1)) % 2 != 1 or "names=plain" not in session.text():
        raise AssertionError(f"a fresh install's settings window does not show 正常名: {first.group(0)}")
    mapped = ds.MAPPED.search(session.text()).group(1)
    if mapped != "Settings":
        raise AssertionError(f"a fresh install's settings window is titled {mapped!r}")
    session.tap("left")
    session.until(lambda t: "OK_PREFS io=save" in t, "the save")
    fun = app_checkpoint(session, tools, "OK_PREFS", "settings-fun")
    fun_file = settings.read_text()
    if "names = fun" not in fun_file:
        raise AssertionError(f"settings after 整活名: {fun_file!r}")
    session.tap("right")
    session.until(lambda t: t.count("OK_PREFS io=save") >= 2, "the second save")
    plain = app_checkpoint(session, tools, "OK_PREFS", "settings-plain")
    plain_file = settings.read_text()
    if "names = plain" not in plain_file:
        raise AssertionError(f"settings after 正常名: {plain_file!r}")
    title, retitles = prefs_titles(session.text())
    if (title, retitles) != ("Settings", ["Upsettings", "Settings"]):
        raise AssertionError(f"settings window titles: {title!r} then {retitles}")
    session.tap("tab", "shift")
    session.tap("ret")
    session.until(lambda t: "OK_PREFS password-frame=" in t, "the password page")
    before = session.text().count("OK_PREFS password-frame=")
    session.type("x")
    session.until(lambda t: t.count("OK_PREFS password-frame=") > before, "one hidden character")
    text = session.text()
    page = text.split("OK_PREFS password-frame=", 1)[1]
    if re.search(r"OK_COMPOSITOR input=key code=\d", text) or re.search(r"OK_PREFS ev=.* key=", page):
        raise AssertionError("Settings keys leaked into the trace")
    if settings.read_text() != plain_file:
        raise AssertionError("password entry changed the settings file")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_PREFS exit=0" in t, "the settings window's exit")
    if session.finish() != 0:
        raise AssertionError("settings session failed")
    return {"fun": fun, "plain": plain, "titles": [title, *retitles], "files": [fun_file, plain_file]}


def scenario_names(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    """No settings file shows plain names; desktop-settings flips to fun and
    back; a new window shows each. Platform names and the plain-only desktop
    do not change; the removed `shell` entry (decision 0010) is gone."""
    work.mkdir(parents=True)
    settings = work / "settings.conf"
    titles = {}
    run_env = dict(env, OKGUI_SETTINGS=str(settings))
    for style in ("fresh", "fun", "plain"):
        if style != "fresh":
            out = subprocess.run([str(tools["bin"] / "desktop-settings"), "names", style], env=run_env,
                                 capture_output=True, text=True)
            if out.returncode != 0 or f"OK_SETTINGS names={style}" not in out.stdout:
                raise AssertionError(f"desktop-settings names {style}: {out.stdout}{out.stderr}")
        elif settings.exists():
            raise AssertionError("the fresh case has a settings file")
        names = {}
        for ident in ("terminal", "desktop", "okgui", "toolchain", "kernel", "maliang", "shell"):
            out = subprocess.run([str(tools["bin"] / "desktop-settings"), "name", ident], env=run_env,
                                 capture_output=True, text=True)
            m = re.search(r"OK_SETTINGS name id=\S+ kind=(\S+) value=([0-9a-f]+)", out.stdout)
            if out.returncode != 0 or not m:
                raise AssertionError(f"desktop-settings name {ident}: {out.stdout}{out.stderr}")
            names[ident] = (m.group(1), bytes.fromhex(m.group(2)).decode())
        expected = {"terminal": ("app", "Fauxminal" if style == "fun" else "Terminal"),
                    "desktop": ("app", "Desktop"), "okgui": ("platform", "LArkUI"),
                    "toolchain": ("platform", "LArk Compiler"), "kernel": ("platform", "Obfuscation Kernel"),
                    "maliang": ("reserved", "Maliang"), "shell": ("none", "shell")}
        if names != expected:
            raise AssertionError(f"names with {style}: {names}")
        session = Session(work / style, compositor, [str(tools["bin"] / "wllogs"), "--font-dir", str(tools["fonts"])],
                          run_env)
        session.until(lambda t: ds.MAPPED.search(t) is not None, "the mapped window")
        titles[style] = ds.MAPPED.search(session.text()).group(1)
        session.tap("q", "ctrl")
        session.until(lambda t: "OK_LOGS exit=0" in t, "the exit")
        session.finish()
    if titles != {"fresh": "Logs", "fun": "Sleeptalk", "plain": "Logs"}:
        raise AssertionError(f"window titles by style: {titles}")
    return titles


class PanelStub(threading.Thread):
    """The panel's end of OKPANEL1 (docs/plans/DESKTOP_CONTRACT.md)."""

    def __init__(self, path: Path):
        super().__init__(daemon=True)
        self.labels: list[str] = []
        self.peer: socket.socket | None = None
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(str(path))
        self.server.listen(1)

    def run(self) -> None:
        self.peer, _ = self.server.accept()
        for line in self.peer.makefile("r"):
            self.labels.append(bytes.fromhex(re.fullmatch(r"OKPANEL1 IM label=([0-9a-f]+)\n", line).group(1)).decode())

    def toggle(self) -> None:
        self.peer.sendall(b"OKPANEL1 TOGGLE\n")


def ime_popup(session: Session, tools: dict, learned: Path | None, name: str) -> dict:
    """The candidate window on the screen shows the replayed engine's."""
    def composed(text: str) -> bool:  # the last key's candidates are on the screen
        keys = list(re.finditer(r"OK_COMPOSITOR input=key code=(\d+) state=(\d) ", text))
        if not keys:
            return False
        last = re.search(rf"OK_IME ev=(\d+) key={keys[-1].group(1)} mods=\d+ pressed={keys[-1].group(2)}\n",
                         text[keys[-1].end():])
        drawn = re.findall(r"OK_IME frame=\d+ events=(\d+) .* digest=(0x\w+)\n", text)
        shown = re.findall(r"OK_COMPOSITOR content surface=\d+ frame=\d+ rect=\S+ digest=(0x\w+)\n", text)
        return last is not None and bool(drawn) and int(drawn[-1][0]) >= int(last.group(1)) - 1 and drawn[-1][1] in shown
    session.until(composed, f"{name}: the engine's candidates")
    session.settle(marker="OK_COMPOSITOR frame=")
    replay = ds.run_ime_reference(tools["ime_reference"], tools["fonts"], tools["dictionary"], learned,
                                  session.text(), session.work / f"{name}.ppm")
    place = ds.input_popup(session.text())
    if not place:
        raise AssertionError(f"{name}: no candidate window")
    dumps = sorted(session.work.glob("dump/frame-*.ppm"), key=lambda p: int(p.stem.split("-")[1]))
    image = read_ppm(replay["ppm"])
    differing = ds.compare_window(read_ppm(dumps[-1]), image, place["x"], place["y"])
    if differing:
        raise AssertionError(f"{name}: the candidate window differs in {differing} pixels")
    return place


def ime_session(work: Path, compositor: Path, tools: dict, env: dict, document: Path, learned: Path) -> Session:
    fonts, binaries = tools["fonts"], tools["bin"]
    command = (f"'{binaries}/wlime' --trace --font-dir '{fonts}' --dict '{tools['dictionary']}' --learned '{learned}' & "
               f"'{binaries}/wledit' --font-dir '{fonts}' '{document}' & "
               f"exec '{binaries}/wlterm' --font-dir '{fonts}' -- /bin/sh")
    session = Session(work, compositor, ["/bin/sh", "-c", command], env, CLIP_MODE)
    session.until(lambda t: "OK_EDIT io=load" in t and "OK_EDIT frame=" in t and
                  ds.TERM_FRAME.search(t) is not None and "OK_IME ready" in t and
                  len(ds.MAPPED.findall(t)) == 2, "both windows and the engine")
    session.settle()
    return session


def ime_end(session: Session, where: Windows, tools: dict, learned: Path | None) -> dict:
    """Quit both programs; every frame of the three replays."""
    session.click(*where.corner(where.editor))
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_EDIT exit=0" in t, "the editor's exit")
    session.settle()
    session.type("exit\n")
    if session.finish() != 0:
        raise AssertionError("the session failed")
    # finish() has waited for exit and drained stdout to EOF.
    text = session.text()
    if "OK_IME exit=0" not in text or "OK_IME fail" in text:
        raise AssertionError("wlime did not end with the session:\n" + text[-2000:])
    result = {"ime": ds.run_ime_reference(tools["ime_reference"], tools["fonts"], tools["dictionary"], learned, text,
                                          session.work / "last.ppm")["frames"]}
    for name, script in (("editor", ds.editor_script(text)[0]), ("terminal", ds.terminal_script(text)[0])):
        replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, name)
        if replay["status"] != 0 or replay["mismatched"] or not replay["frames"]:
            raise AssertionError(f"ime: the {name}'s replay failed: {replay['output']}")
        result[name] = replay["frames"]
    return result


def scenario_ime(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    work.mkdir(parents=True)
    unit = subprocess.run([str(tools["bin"] / "ime_tests"), str(tools["dictionary"]), str(tools["fonts"])],
                          capture_output=True, text=True)
    (work / "unit.txt").write_text(unit.stdout + unit.stderr)
    counts = re.search(r"(\d+) checks, 0 failures", unit.stdout)
    if unit.returncode != 0 or not counts:
        raise AssertionError("ime unit tests failed:\n" + unit.stdout[-2000:] + unit.stderr[-2000:])
    document, learned = work / "chinese.txt", work / "learned"
    env = dict(env, LC_ALL="C.UTF-8")
    session = ime_session(work / "first", compositor, tools, env, document, learned)
    where = Windows(session)
    panel = PanelStub(session.work / "xdg/panel.sock")
    panel.start()
    where.focus_editor()
    session.type("a ")                                    # English at first
    session.until(lambda t: panel.labels == ["英"], "the panel's first label")
    session.until(lambda t: len(re.findall(r"OK_EDIT ev=\d+ key=57 ", t)) == 2, "the editor's keys after the click")
    session.tap("spc", "ctrl")
    session.until(lambda t: "OK_IME mode=chinese" in t, "Chinese")
    session.type("woaibeijingtiananmen")
    popup = ime_popup(session, tools, None, "sentence")
    if popup["y"] < popup["caret"][1] + popup["caret"][3] or abs(popup["x"] - popup["caret"][0]) > 24:
        raise AssertionError(f"the candidates are not at the caret: {popup}")
    session.type(" ,")
    session.type("shi")
    session.tap("pgdn")
    paged = ime_popup(session, tools, None, "page")
    session.type("3")
    session.type("beijing")
    place = ime_popup(session, tools, None, "click")
    session.click(place["x"] + place["width"] // 2, place["y"] + 12)
    session.until(lambda t: re.search(r"OK_IME ev=\d+ choose=0", t), "the click on a candidate")
    session.type("3.14..\n")
    session.type("ni")
    session.tap("shift")                                  # the letters stay, English
    session.type(" ok.")
    session.tap("s", "ctrl")
    session.until(lambda t: "OK_EDIT io=save" in t, "the save")
    trace = session.text()
    third = re.findall(r"OK_EDIT ev=\d+ text preedit=- caret=\S+ commit=([0-9a-f]+) ", trace)
    expected = "a 我爱北京天安门，" + bytes.fromhex(third[2]).decode() + "北京3.14.。\nni ok."
    if document.read_text() != expected or len(bytes.fromhex(third[2])) != 3:
        raise AssertionError(f"saved {document.read_text()!r}, expected {expected!r}")
    session.settle(marker="OK_COMPOSITOR frame=")
    checkpoint, _ = check_reference("ime-editor", ds.editor_script, session, tools, where.editor)
    session.click(*where.corner(where.terminal))
    session.type("echo ")
    # The panel's switch is another connection: it may overtake keys on their way.
    session.until(lambda t: any(r["text"].endswith("$ echo") or r["text"].endswith("$ echo ")
                                for r in ds.terminal_script(t)[1]["screen"].values()), "the typed command")
    panel.toggle()
    session.until(lambda t: t.count("OK_IME mode=chinese") == 2, "Chinese by the panel")
    # Only the native backend can protect a program that reads a hidden line, so here the
    # PTY keys go directly to the program even in Chinese mode.
    session.type("nihao\n")
    session.until(lambda t: any(r["text"] == "nihao" for r in ds.terminal_script(t)[1]["screen"].values()),
                  "nihao echoed in the terminal")
    panel.toggle()
    session.until(lambda t: "OK_IME saved " in t, "the learned words' first save")
    session.until(lambda t: panel.labels == ["英", "中", "英", "中", "英"], f"the panel's labels {panel.labels}")
    first = ime_end(session, where, tools, None)
    words = learned.read_text()
    if " wo ai bei jing tian an men 我爱北京天安门\n" not in words or " ni hao " in words:
        raise AssertionError(f"learned: {words}")
    if (learned.stat().st_mode & 0o777) != 0o600:
        raise AssertionError("others may read the learned words")
    # Again with the words, then with a damaged file, which is set aside.
    before = work / "before"
    before.write_text(words)
    session = ime_session(work / "second", compositor, tools, env, work / "second.txt", learned)
    where = Windows(session)
    where.focus_editor()
    session.tap("shift")
    session.until(lambda t: "OK_IME mode=chinese" in t, "Chinese in the second session")
    session.type("woaibjtiananm")
    ime_popup(session, tools, before, "learned")
    session.type(" ")
    session.tap("s", "ctrl")
    session.until(lambda t: "OK_EDIT io=save" in t, "the second save")
    session.tap("shift")
    second = ime_end(session, where, tools, before)
    if (work / "second.txt").read_text() != "我爱北京天安门":
        raise AssertionError(f"the learned phrase by its initials: {(work / 'second.txt').read_text()!r}")
    damaged = learned.read_bytes()[:-20]
    learned.write_bytes(damaged)
    session = ime_session(work / "third", compositor, tools, env, work / "third.txt", learned)
    if "OK_IME learned=damaged aside=0" not in session.text():
        raise AssertionError("the damaged file was not noticed")
    third = ime_end(session, Windows(session), tools, None)
    if Path(f"{learned}.bad").read_bytes() != damaged or learned.exists():
        raise AssertionError("the damaged file was not set aside")
    return {"checks": int(counts.group(1)), "frames": [first, second, third], "popup": popup, "paged": paged,
            "checkpoint": checkpoint, "labels": panel.labels}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--archives", type=Path, required=True)
    parser.add_argument("--fonts", type=Path, required=True)
    parser.add_argument("--backend", choices=("wayland", "native"), default="wayland")
    parser.add_argument("--kernel-sdk", type=Path)
    parser.add_argument("--scanner", type=Path)
    parser.add_argument("--compositor", type=Path, help="reuse the compositor built by the hosted model tests")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--seeds", type=int, default=repaint_programs.SEEDS, help="of tests/desktop/repaint_programs.py")
    args = parser.parse_args()
    native = args.backend == "native"
    if native and not args.kernel_sdk:
        parser.error("the native backend requires --kernel-sdk")
    if not native and not args.scanner:
        parser.error("the Wayland backend requires --scanner")
    out = args.output.resolve()
    if out.exists():
        raise SystemExit(f"output exists: {out}")
    out.mkdir(parents=True)
    log = out / "commands.log"
    result: dict = {"scope": "model (hosted; no guest)", "sanitize": args.sanitize, "results": {}}
    status = 0
    sanitize = ["--sanitize"] if args.sanitize else []
    backend = ["--backend", "native", "--kernel-sdk", str(args.kernel_sdk)] if native else ["--scanner", str(args.scanner)]
    compositor_build = args.compositor.resolve() if args.compositor else out / "compositor"
    if args.compositor:
        manifest = json.loads((compositor_build / "manifest.json").read_text())
        if (native or manifest.get("name") != "compositor-host" or manifest.get("cc") != args.cc or
                manifest.get("sanitize") is not args.sanitize):
            parser.error("the hosted compositor must match the Wayland model compiler and sanitizer configuration")
    try:
        run([sys.executable, "-B", str(ROOT / "tools/build_desktop.py"), "host", *backend,
             "--archives", str(args.archives), "--fonts", str(args.fonts), "--cc", args.cc, "--cxx", args.cxx,
             "--out", str(out / "build"), *sanitize], log)
        if not native and not args.compositor:
            run([sys.executable, "-B", str(ROOT / "tools/build_compositor.py"), "host", "--scanner", str(args.scanner),
                 "--archives", str(args.archives), "--cc", args.cc, "--out", str(compositor_build), *sanitize], log)
        build = out / "build"
        tools = {"bin": build / "stage/bin", "share": build / "stage/share", "fonts": build / "stage/share/fonts/okgui",
                 "reference": build / "stage/bin/reference", "ime_reference": build / "stage/bin/ime_reference",
                 "dictionary": build / "stage/share/okgui/pinyin.dat"}
        run([str(tools["bin"] / "packages_tests"), str(tools["fonts"])], log, cwd=out)
        scratch = out / "appkit"
        scratch.mkdir()
        run([str(tools["bin"] / "appkit_tests"), str(tools["fonts"])], log, cwd=scratch)
        run([str(tools["bin"] / "disk_pictures"), str(tools["fonts"])], log)
        run([str(tools["bin"] / "appkit_pixels"), str(tools["fonts"])], log)
        run([str(tools["bin"] / "calc_tests"), str(tools["fonts"])], log)
        run([sys.executable, str(ROOT / "tests/desktop/calc_decimal.py"), str(tools["bin"] / "calc_tests")], log)
        run([sys.executable, str(ROOT / "tests/desktop/archive_tests.py"), str(tools["bin"] / "archive_tests")], log, cwd=out)
        run([str(tools["bin"] / "files_operations_tests")], log, cwd=out)
        run([str(tools["bin"] / "files_client_tests"), "--readers"], log, cwd=out)
        files_replay(out / "files-replay", tools)
        run([str(tools["bin"] / "files_client_tests"), str(tools["fonts"])], log, cwd=out)
        run([str(tools["bin"] / "program_tests"), str(tools["fonts"])], log, cwd=out)
        run([str(tools["bin"] / "editor_client_tests"), str(tools["fonts"])], log, cwd=out)
        run([str(tools["bin"] / "task_client_tests"), str(tools["fonts"])], log)
        run([str(tools["bin"] / "logs_client_tests"), str(tools["fonts"])], log, cwd=out)
        run([str(tools["bin"] / "clock_tests"), str(tools["fonts"])], log, cwd=out)
        run([str(tools["bin"] / "viewer_tests"), str(tools["fonts"]), str(tools["share"] / "desktop-apps/ridge.ppm")], log, cwd=out)
        run([sys.executable, str(ROOT / "tests/desktop/image_tests.py"), str(tools["bin"] / "image_tests")], log, cwd=out)
        run([sys.executable, str(ROOT / "tests/desktop/media_tests.py"), str(tools["bin"] / "media_tests")], log, cwd=out)
        run([str(tools["bin"] / "music_tests"), str(tools["fonts"])], log, cwd=out)
        programs = repaint_programs.APPLICATIONS
        if native:
            scratch = out / "shell"
            scratch.mkdir()
            run([str(tools["bin"] / "native_tests")], log, timeout=60)
            chooser = subprocess.run([tools["bin"] / "shot_client_tests", tools["fonts"]], cwd=scratch,
                                     env=dict(os.environ, OKGUI_TRACE="1"), capture_output=True, text=True, check=True)
            script, _ = ds.app_script(chooser.stdout, "OK_SHOT")
            replay = ds.run_reference(tools["reference"], tools["fonts"], script, scratch, "chooser")
            if replay["status"] or replay["mismatched"] or replay["frames"] != 2:
                raise AssertionError(f"chooser replay failed: {replay['output']}")
            run([str(tools["bin"] / "desktop_client_tests"), str(tools["fonts"])], log, cwd=scratch)
            run([str(tools["bin"] / "shell_tests"), str(tools["fonts"]), str(tools["share"] / "okgui/names.tsv"),
                 str(tools["share"] / "applications"), str(scratch)], log)
            programs += repaint_programs.SHELL
        else:
            run([str(tools["bin"] / "layer_client_tests")], log)
            run([str(tools["bin"] / "wayland_input_tests")], log)
            run([str(tools["bin"] / "ime_save_tests")], log, cwd=out)
        unit = subprocess.run([str(tools["bin"] / "unit_tests"), str(tools["fonts"]),
                               str(tools["share"] / "okgui/names.tsv")], capture_output=True, text=True)
        (out / "unit.txt").write_text(unit.stdout + unit.stderr)
        counts = re.search(r"(\d+) checks, (\d+) failures", unit.stdout)
        if unit.returncode != 0 or not counts:
            raise AssertionError("unit tests failed:\n" + unit.stdout[-2000:] + unit.stderr[-2000:])
        result["results"]["unit"] = {"checks": int(counts.group(1)), "failures": int(counts.group(2))}
        result["results"]["repaint"] = repaint_programs.compare(build, tools["fonts"], out / "repaint",
                                                                programs, args.seeds)
        if native:
            result["status"] = "passed"
            result["results"]["native"] = "passed"
            (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
            print(f"PASS scope=model native desktop clients and window service: {result['results']}")
            return 0
        env = {"OKGUI_TRACE": "1", "PATH": "/usr/bin:/bin", "HOME": str(out), "PS1": "$ ", "LANG": "C.UTF-8",
               "ASAN_OPTIONS": "detect_leaks=1", "UBSAN_OPTIONS": "print_stacktrace=1",
               "XKB_ROOT": str(compositor_build / "stage/share/X11/xkb"),
               "OKGUI_NAMES": str(tools["share"] / "okgui/names.tsv"),
               "OKGUI_SETTINGS": str(out / "no-settings.conf")}
        compositor = compositor_build / "stage/bin/compositor"
        result["results"]["terminal"] = scenario_terminal(out / "terminal", compositor, tools, env)
        result["results"]["clipboard"] = scenario_clipboard(out / "clipboard", compositor, tools, env)
        result["results"]["packages"] = scenario_packages(out / "packages", compositor, tools, env)
        result["results"]["calc"] = scenario_calc(out / "calc", compositor, tools, env)
        result["results"]["editor"] = scenario_editor(out / "editor", compositor, tools, env)
        result["results"]["ime"] = scenario_ime(out / "ime", compositor, tools, env)
        result["results"]["files"] = scenario_files(out / "files", compositor, tools, env)
        result["results"]["screenshot"] = scenario_screenshot(out / "screenshot", compositor, tools, env)
        result["results"]["logs"] = scenario_logs(out / "logs", compositor, tools, env)
        result["results"]["viewer"] = scenario_viewer(out / "viewer", compositor, tools, env)
        chinese = out / "chinese.conf"
        chinese.write_text("locale = zh\n")
        for name, scenario in (("calc", scenario_calc), ("editor", scenario_editor), ("files", scenario_files), ("logs", scenario_logs),
                               ("screenshot", scenario_screenshot), ("viewer", scenario_viewer),
                               ("packages", scenario_packages)):
            result["results"][f"{name}-zh"] = scenario(out / f"{name}-zh", compositor, tools,
                                                       dict(env, OKGUI_SETTINGS=str(chinese)))
            if not all(" language=1 " in path.read_text(errors="replace")
                       for path in (out / f"{name}-zh").rglob("output.txt")):
                raise AssertionError(f"{name}: not in Chinese")
        result["results"]["tasks"] = scenario_tasks(out / "tasks", compositor, tools, env)
        result["results"]["names"] = scenario_names(out / "names", compositor, tools, env)
        result["results"]["settings"] = scenario_settings(out / "settings", compositor, tools, env)
        result["status"] = "passed"
        print(f"PASS scope=model desktop host tests: unit {counts.group(1)} checks, terminal "
              f"{result['results']['terminal']['frames']} frames, calculator {result['results']['calc']['frames']} frames, clipboard "
              f"{result['results']['clipboard']['terminal_frames']}+{result['results']['clipboard']['editor_frames']} "
              f"frames and {result['results']['clipboard']['large']['bytes']} bytes, editor "
              f"{result['results']['editor']['write']['frames']}+{result['results']['editor']['reopen']['frames']} frames, files "
              f"{result['results']['files']['checkpoint']['frames']} frames, logs "
              f"{result['results']['logs']['checkpoint']['frames']} frames, tasks "
              f"{result['results']['tasks']['checkpoint']['frames']} frames, settings "
              f"{result['results']['settings']['plain']['frames']} frames ({' > '.join(result['results']['settings']['titles'])}), "
              f"titles {result['results']['names']}, ime {result['results']['ime']['checks']} checks, "
              f"{sum(run['ime'] for run in result['results']['ime']['frames'])} candidate windows")
    except (AssertionError, subprocess.CalledProcessError, ValueError, OSError, RuntimeError) as error:
        result["status"] = "failed"
        result["error"] = repr(error)
        print(f"FAIL scope=model desktop host tests: {error}")
        if log.is_file():
            print("--- the end of the log")
            print("\n".join(line[-400:] for line in log.read_text(errors="replace").splitlines()[-12:]))
        status = 1
    finally:
        for process in Session.started:  # a failed scenario leaves its session behind
            if process.poll() is None:
                process.kill()
                process.wait()
    (out / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
    return status


if __name__ == "__main__":
    raise SystemExit(main())
