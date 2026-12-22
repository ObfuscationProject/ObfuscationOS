#!/usr/bin/env python3
"""Hosted model tests of the WT3.3 desktop applications (scope=model).

  run_host_tests.py --archives DIR --fonts DIR --scanner DIR --output NEW_DIR
                    [--cc CC] [--cxx CXX] [--sanitize]

Builds FreeType, HarfBuzz, libwayland-client, okgui, wlterm, wledit, the unit
tests and the reference renderer with the host compilers
(tools/build_desktop.py host), and the compositor with its in-memory seat
(tools/build_compositor.py host), then runs:

  unit       tests/desktop/unit_tests.c: UTF-8 and widths, the VT parser,
             keys, widgets, shaping with fallback, the editor core;
  terminal   compositor -> wlterm -> the host's /bin/sh on a PTY, keys from
             the compositor's scripted input: `echo desk$((6*7))` prints
             desk42, `cat` of the CJK sample puts its ideographs in
             double-width cells, `exit` ends the session; every frame's
             digest equals the reference renderer's replay of the reported
             PTY bytes, and the compositor's last dumped frame shows the
             reference's last frame pixel for pixel;
  editor     compositor -> wledit in a scratch directory: type, Ctrl+S (the
             durable save), Ctrl+Q; reopen and compare; open the CJK sample
             through Ctrl+O; every frame replayed by the reference.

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
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import desktop_session as ds  # noqa: E402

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

    def __init__(self, work: Path, compositor: Path, client: list[str], env: dict):
        self.work = work
        work.mkdir(parents=True)
        (work / "dump").mkdir()
        self.fifo = work / "input"
        os.mkfifo(self.fifo)
        self.keep = os.open(self.fifo, os.O_RDWR | os.O_NONBLOCK)
        full = dict(env, COMPOSITOR_FAKE_INPUT=str(self.fifo), COMPOSITOR_FAKE_DUMP=str(work / "dump"),
                    COMPOSITOR_FAKE_MODE=f"{MODE[0]}x{MODE[1]}")
        self.process = subprocess.Popen([str(compositor), "--runtime-dir", str(work / "xdg"), "--xkb-root",
                                         env["XKB_ROOT"], "--exit-with-client", "--", *client], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=full,
                                        cwd=work)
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

    def until(self, predicate, what: str, timeout: float = 30) -> None:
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

    def tap(self, name: str, modifier: str | None = None) -> None:
        if modifier:
            self.key(modifier, True)
        self.key(name, True)
        self.key(name, False)
        if modifier:
            self.key(modifier, False)
        time.sleep(0.02)

    def type(self, text: str) -> None:
        for name, shift in ds.key_strokes(text):
            self.tap(name, "shift" if shift else None)

    def move(self, x: int, y: int) -> None:
        """The pointer to (x, y): into the corner, then out."""
        os.write(self.keep, f"rel -9999 -9999\nrel {x} {y}\n".encode())
        time.sleep(0.02)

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
    dumps = sorted(session.work.glob("dump/frame-*.ppm"), key=lambda p: int(re.search(r"(\d+)", p.name).group(1)))
    if not dumps:
        raise AssertionError("the compositor dumped no frame")
    return dumps[-1]


def check_reference(name: str, script: list[str], session: Session, tools: dict, window: re.Match) -> dict:
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, name)
    if replay["status"] != 0 or replay["mismatched"] or not replay["frames"]:
        raise AssertionError(f"{name}: reference replay failed: {replay['output']}")
    screen = read_ppm(last_dump(session))
    differing = ds.compare_window(screen, read_ppm(replay["ppm"]), int(window.group(3)), int(window.group(4)))
    if differing:
        raise AssertionError(f"{name}: the last presented frame differs from the reference in {differing} pixels")
    return {"frames": replay["frames"], "rows": replay["rows"]}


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
    text = session.text()
    script, summary = ds.terminal_script(text)
    window = ds.MAPPED.search(text)
    replay = check_reference("terminal", script, session, tools, window)
    first = next(row for row in summary["screen"].values() if row["text"].startswith("中文显示测试"))
    if first["wide"] != [0, 2, 4, 6, 8, 10] or ds.column_of(first, "ABC") != 13:
        raise AssertionError(f"CJK cells are not double width: {first}")
    if {k: v for k, v in replay["rows"].items() if v["text"]} != \
            {k: v for k, v in summary["screen"].items() if v["text"]}:
        raise AssertionError("the reference's screen differs from the terminal's report")
    session.type("exit\n")
    session.until(lambda t: "OK_TERM child=exited status=0" in t, "the shell's exit")
    code = session.finish()
    if code != 0 or "OK_COMPOSITOR exit=0 client_exit=0" not in session.text():
        raise AssertionError(f"terminal session ended with {code}")
    digests = {frame["digest"] for frame in summary["frames"]}
    return {"frames": replay["frames"], "pty_bytes": summary["pty_bytes"], "cjk_row": first,
            "compositor": ds.compositor_matches(session.text(), digests)}


def editor_checkpoint(session: Session, tools: dict, name: str) -> dict:
    """Replay the editor's markers so far; the last dumped frame must show the
    reference's last frame (taken before the editor quits and unmaps)."""
    session.settle()
    text = session.text()
    script, summary = ds.editor_script(text)
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, name)
    if replay["status"] != 0 or replay["mismatched"]:
        raise AssertionError(f"{name}: editor replay failed: {replay['output']}")
    window = ds.MAPPED.search(text)
    differing = ds.compare_window(read_ppm(last_dump(session)), read_ppm(replay["ppm"]), int(window.group(3)),
                                  int(window.group(4)))
    if differing:
        raise AssertionError(f"{name}: the presented frame differs from the reference in {differing} pixels")
    return {"frames": replay["frames"], "events": summary["events"]}


def editor_session(work: Path, compositor: Path, tools: dict, env: dict, path: Path, steps) -> dict:
    session = Session(work, compositor, [str(tools["bin"] / "wledit"), "--font-dir", str(tools["fonts"]), str(path)],
                      env)
    session.until(lambda t: "OK_EDIT ready" in t and "OK_EDIT frame=" in t, "the editor's first frame")
    checkpoints = steps(session)
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_EDIT exit=0" in t, "the editor's exit")
    code = session.finish()
    script, summary = ds.editor_script(session.text())
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, "editor")
    if replay["status"] != 0 or replay["mismatched"] or code != 0:
        raise AssertionError(f"editor replay or exit failed ({code}): {replay['output']}")
    return {"frames": replay["frames"], "io": summary["io"], "events": summary["events"], "checkpoints": checkpoints}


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
        session.tap("o", "ctrl")
        entry = str(tools["share"] / "desktop-apps/cjk-sample.txt")
        # The caret is at the end of the old path: erase it.
        for _ in range(len(str(path))):
            session.tap("backspace")
        session.type(entry + "\n")
        session.until(lambda t: t.count("OK_EDIT io=load") >= 2, "the CJK sample's load")
        return [reopened, editor_checkpoint(session, tools, "cjk")]

    first = editor_session(work / "write", compositor, tools, env, path, write)
    if path.read_text() != content or list(documents.iterdir()) != [path]:
        raise AssertionError(f"saved document differs: {path.read_bytes()!r}")
    second = editor_session(work / "reopen", compositor, tools, env, path, reopen)
    loads = [entry for entry in second["io"] if entry["op"] == "load"]
    if loads[0] != {"op": "load", "result": 0, "bytes": len(content.encode())} or loads[1]["result"] != 0:
        raise AssertionError(f"reopen loads: {loads}")
    return {"write": first, "reopen": second, "fnv": f"0x{ds.fnv1a(content.encode()):08x}"}


def app_checkpoint(session: Session, tools: dict, marker: str, name: str) -> dict:
    """Replay a wlfiles or wllogs session so far; the last dumped frame must
    show the reference's last frame."""
    session.settle(marker=marker + " frame=")
    text = session.text()
    script, summary = ds.app_script(text, marker)
    replay = ds.run_reference(tools["reference"], tools["fonts"], script, session.work, name)
    if replay["status"] != 0 or replay["mismatched"] or not replay["frames"]:
        raise AssertionError(f"{name}: replay failed: {replay['output']}")
    window = ds.MAPPED.search(text)
    differing = ds.compare_window(read_ppm(last_dump(session)), read_ppm(replay["ppm"]), int(window.group(3)),
                                  int(window.group(4)))
    if differing:
        raise AssertionError(f"{name}: the presented frame differs from the reference in {differing} pixels")
    return {"frames": replay["frames"], "events": summary["events"], "io": summary["io"]}


def scenario_files(work: Path, compositor: Path, tools: dict, env: dict) -> dict:
    root = work / "tree"
    (root / "docs").mkdir(parents=True)
    (root / "notes.txt").write_text("Hello durable desktop\nLine 2: 42")
    long_name = "renamed-with-a-name-longer-than-the-old-31-byte-limit.txt"
    session = Session(work / "session", compositor, [str(tools["bin"] / "wlfiles"), "--font-dir", str(tools["fonts"]),
                                                     "--editor", str(tools["bin"] / "wledit"), str(root)], env)
    session.until(lambda t: "OK_FILES ready" in t and "OK_FILES frame=" in t, "the file manager's first frame")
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
    checkpoint = app_checkpoint(session, tools, "OK_LOGS", "logs")
    session.tap("q", "ctrl")
    session.until(lambda t: "OK_LOGS exit=0" in t, "the log viewer's exit")
    code = session.finish()
    if code != 0:
        raise AssertionError(f"logs session ended with {code}")
    return {"checkpoint": checkpoint, "title": ds.MAPPED.search(session.text()).group(1)}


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


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--archives", type=Path, required=True)
    parser.add_argument("--fonts", type=Path, required=True)
    parser.add_argument("--scanner", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.exists():
        raise SystemExit(f"output exists: {out}")
    out.mkdir(parents=True)
    log = out / "commands.log"
    result: dict = {"scope": "model (hosted; no guest)", "sanitize": args.sanitize, "results": {}}
    status = 0
    sanitize = ["--sanitize"] if args.sanitize else []
    try:
        run([sys.executable, "-B", str(ROOT / "tools/build_desktop.py"), "host", "--scanner", str(args.scanner),
             "--archives", str(args.archives), "--fonts", str(args.fonts), "--cc", args.cc, "--cxx", args.cxx,
             "--out", str(out / "build"), *sanitize], log)
        run([sys.executable, "-B", str(ROOT / "tools/build_compositor.py"), "host", "--scanner", str(args.scanner),
             "--archives", str(args.archives), "--cc", args.cc, "--out", str(out / "compositor"), *sanitize], log)
        build = out / "build"
        tools = {"bin": build / "stage/bin", "share": build / "stage/share", "fonts": build / "stage/share/fonts/okgui",
                 "reference": build / "stage/bin/reference"}
        unit = subprocess.run([str(tools["bin"] / "unit_tests"), str(tools["fonts"]),
                               str(tools["share"] / "okgui/names.tsv")], capture_output=True, text=True)
        (out / "unit.txt").write_text(unit.stdout + unit.stderr)
        counts = re.search(r"(\d+) checks, (\d+) failures", unit.stdout)
        if unit.returncode != 0 or not counts:
            raise AssertionError("unit tests failed:\n" + unit.stdout[-2000:] + unit.stderr[-2000:])
        result["results"]["unit"] = {"checks": int(counts.group(1)), "failures": int(counts.group(2))}
        env = {"PATH": "/usr/bin:/bin", "HOME": str(out), "PS1": "$ ", "LANG": "C.UTF-8",
               "ASAN_OPTIONS": "detect_leaks=1", "UBSAN_OPTIONS": "print_stacktrace=1",
               "XKB_ROOT": str(out / "compositor/stage/share/X11/xkb"),
               "OKGUI_NAMES": str(tools["share"] / "okgui/names.tsv"),
               "OKGUI_SETTINGS": str(out / "no-settings.conf")}
        compositor = out / "compositor/stage/bin/compositor"
        result["results"]["terminal"] = scenario_terminal(out / "terminal", compositor, tools, env)
        result["results"]["editor"] = scenario_editor(out / "editor", compositor, tools, env)
        result["results"]["files"] = scenario_files(out / "files", compositor, tools, env)
        result["results"]["logs"] = scenario_logs(out / "logs", compositor, tools, env)
        result["results"]["names"] = scenario_names(out / "names", compositor, tools, env)
        result["results"]["settings"] = scenario_settings(out / "settings", compositor, tools, env)
        result["status"] = "passed"
        print(f"PASS scope=model desktop host tests: unit {counts.group(1)} checks, terminal "
              f"{result['results']['terminal']['frames']} frames, editor "
              f"{result['results']['editor']['write']['frames']}+{result['results']['editor']['reopen']['frames']} frames, files "
              f"{result['results']['files']['checkpoint']['frames']} frames, logs "
              f"{result['results']['logs']['checkpoint']['frames']} frames, settings "
              f"{result['results']['settings']['plain']['frames']} frames ({' > '.join(result['results']['settings']['titles'])}), "
              f"titles {result['results']['names']}")
    except (AssertionError, subprocess.CalledProcessError, ValueError, OSError, RuntimeError) as error:
        result["status"] = "failed"
        result["error"] = repr(error)
        print(f"FAIL scope=model desktop host tests: {error}")
        status = 1
    (out / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
    return status


if __name__ == "__main__":
    raise SystemExit(main())
