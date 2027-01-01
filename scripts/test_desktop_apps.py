#!/usr/bin/env python3
"""Guest gate of the WT3.3 desktop applications (scope=hardware: QEMU
emulated devices; docs/DESKTOP_APPS.md).

The image is the journalled full-profile ext4 root staged with the musl
BusyBox userland, the compositor and the desktop build. Configure the local
builds or pinned stages (docs/IMAGE_STAGES.md) and run
`xmake -b distro_image rootfs-ext4`. The guest gets a virtio-gpu and a seat
keyboard and mouse bound to its console, as in scripts/test_compositor.py;
keys travel QMP -> virtio-input -> seat0 -> the compositor -> the client.

Boot 1, on the serial shell:

  terminal   /bin/compositor --runtime-dir /run/wayland --exit-with-client -- /bin/wlterm
             wlterm runs /bin/sh (BusyBox ash, musl) on a PTY. Typed:
             `echo desk$((6*7))` (the shell must print desk42) and
             `cat /usr/share/desktop-apps/cjk-sample.txt` (hanzi, kana and
             fullwidth forms in double-width cells), then `exit`.
  write      the same compositor command with /bin/wledit /root/notes.txt
             a new document: two typed lines, Ctrl+S (temporary file, fsync,
             rename, directory fsync), Ctrl+Q.
  reopen     the same command: the saved bytes load back; Ctrl+O and the CJK
             sample's path open it in the editor (UI font with CJK fallback);
             Ctrl+Q.

Then Files and Logs sessions, and the display names (decision 0009): the
fresh install's terminal is titled "Terminal"; wlsettings opens as
"Settings" with 正常名 selected, Left chooses 整活名, saves it and retitles
the window "Upsettings"; a new terminal is "Fauxminal".

Then QEMU is killed without a shutdown (the save's fsyncs must have made the
document and the settings durable); on the host `e2fsck -fn` must pass and
debugfs must read the document and `names = fun`. Boot 2 replays the journal
and `wledit /root/notes.txt` loads the same bytes; a terminal is still
"Fauxminal"; wlsettings opens as "Upsettings", Right chooses 正常名 and
"Settings"; a new terminal is "Terminal" again.

Every frame a client reports is replayed by the hosted reference renderer
(tests/desktop/reference.c, --reference: a tools/build_desktop.py host
build): its digest must equal the client's. At each checkpoint the QMP
screendump of the window must equal the reference's frame pixel for pixel,
and the compositor's digests of the window (its first 64 frames) must be
client frames. Model scope (the reference) and hardware scope (the guest)
stay separate: the reference only recomputes pixels from reported inputs.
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
import sys
import tempfile
import time
import traceback

import desktop_session as ds
from test_compositor import guest_command
from qemu_distro import qemu_exit
from test_display_input import Qmp, client_view, read_ppm

SAMPLE = "/usr/share/desktop-apps/cjk-sample.txt"
# AF_UNIX pathname sockets live only in the kernel's RAM namespace; on the
# ext4 root /tmp is ext4 and /run is the RAM directory (docs/DESKTOP_APPS.md).
COMPOSITOR = "/bin/compositor --runtime-dir /run/wayland --exit-with-client --"
# With fix/ext4-names-and-sockets AF_UNIX sockets also bind on ext4: the file
# manager's session puts the compositor's socket on the durable root.
COMPOSITOR_EXT4 = "/bin/compositor --runtime-dir /tmp/wayland-ext4 --exit-with-client --"
TERM_BG = bytes.fromhex("1b2030")  # OK_THEME_TERM_BG
LONG_NAME = "renamed-with-a-name-longer-than-the-old-31-byte-limit.txt"
FOLLOW_LOG = "/tmp/gate-follow.log"
DOCUMENT = "/root/notes.txt"
CONTENT = "Hello durable desktop\nLine 2: 42"
SAMPLE_FIRST = "中文显示测试 ABC"
FAILURES = (b"OK_TEST_FAIL ", b"OK_COMPOSITOR fail=", b"OK_TERM fail=", b"OK_EDIT fail=", b"state=failed")
STORAGE = re.compile(rb"OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered "
                     rb"writer=durable csum=\d htree=\d replayed=(\d+) orphans=(\d+)")


class Guest:
    def __init__(self, args, disk: Path, qmp_path: Path, out: Path, label: str):
        self.args, self.out, self.label = args, out, label
        self.command, inherited = self.machine(args, disk, qmp_path)
        self.process = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, pass_fds=inherited)
        self.serial = bytearray()
        self.deadline = time.monotonic() + args.timeout
        self.start = 0
        try:
            self.qmp = Qmp(qmp_path, self.deadline, self.process)
        except BaseException:
            self.stop()  # The caller has no guest to stop yet.
            raise

    def machine(self, args, disk: Path, qmp_path: Path) -> tuple[list[str], tuple[int, ...]]:
        """The QEMU command and the descriptors it inherits."""
        return guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                             args.native_profile, cpus=getattr(args, "smp", 1)), ()

    def pump(self, timeout: float) -> None:
        readable, _, _ = select.select([self.process.stdout], [], [], timeout)
        if not readable:
            return
        chunk = os.read(self.process.stdout.fileno(), 65536)
        if not chunk:
            status = self.process.wait(timeout=5)
            raise RuntimeError(f"{qemu_exit(status)} ({self.label})")
        self.serial.extend(chunk)
        with (self.out / f"serial-{self.label}.log").open("ab") as log:  # to follow a run
            log.write(chunk)
        for bad in FAILURES:
            if bad in self.serial:
                line = self.serial[self.serial.index(bad):].split(b"\n")[0]
                raise RuntimeError(f"guest failure marker: {line.decode(errors='replace').strip()}")

    def view(self) -> str:
        return client_view(bytes(self.serial[self.start:])).decode(errors="replace").replace("\r", "")

    def until(self, predicate, what: str) -> None:
        while not predicate():
            if time.monotonic() >= self.deadline:
                raise RuntimeError(f"timeout waiting for {what} ({self.label})")
            self.pump(0.1)

    def settle(self, quiet: float = 1.5, marker: str | None = None) -> None:
        """Until no serial output (with `marker`: no new marker line; wllogs
        reports its follow ticks forever) for `quiet` seconds."""
        def progress() -> int:
            return self.serial.count(marker.encode()) if marker else len(self.serial)
        last, stamp = progress(), time.monotonic()
        while time.monotonic() - stamp < quiet:
            if time.monotonic() >= self.deadline:
                raise RuntimeError(f"timeout settling ({self.label})")
            self.pump(0.1)
            if progress() != last:
                last, stamp = progress(), time.monotonic()

    def shell(self, line: str) -> None:
        self.start = len(self.serial)
        self.process.stdin.write(line.encode() + b"\n")
        self.process.stdin.flush()

    def keys(self, changes: list[tuple[str, bool]]) -> None:
        self.qmp.command("input-send-event", device="gpu0", events=[
            {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}
            for qcode, down in changes])

    def key(self, qcode: str, down: bool) -> None:
        self.keys([(qcode, down)])

    def tap(self, qcode: str, modifier: str | None = None, delivered: tuple[str, int] | None = None) -> None:
        """One key (with a held modifier). With `delivered` = (marker, count),
        wait until the client reported `count` more marker lines: the seat's
        Virtio input queue holds 32 events and is drained only when the
        compositor reads, so an unpaced burst loses keys (docs/DESKTOP_APPS.md)."""
        before = self.view().count(delivered[0]) if delivered else 0
        # A QMP round trip between press and release can outlast key repeat.
        changes = [(qcode, True), (qcode, False)]
        if modifier:
            changes = [(modifier, True), *changes, (modifier, False)]
        self.keys(changes)
        if delivered:
            self.until(lambda: self.view().count(delivered[0]) >= before + delivered[1],
                       f"the client's report of key {qcode}")
        else:
            self.pump(0.05)

    def type(self, text: str, client: str) -> None:
        """Type US-layout text, one key at a time, each confirmed by the client:
        wlterm reports every key it sends to the PTY (`OK_TERM key=`), wledit
        every key event (`OK_EDIT ev=`, press and release, modifiers too)."""
        for qcode, shift in ds.key_strokes(text):
            if client == "terminal":
                self.tap(qcode, "shift" if shift else None, ("OK_TERM key=", 1))
            else:
                marker = "OK_FILES ev=" if client == "files" else "OK_EDIT ev="
                self.tap(qcode, "shift" if shift else None, (marker, 4 if shift else 2))

    def chord(self, qcode: str, modifier: str, client: str = "editor") -> None:
        """A shortcut (four key events)."""
        self.tap(qcode, modifier, ("OK_FILES ev=" if client == "files" else "OK_EDIT ev=", 4))

    def pointer(self, dx: int, dy: int) -> None:
        self.qmp.command("input-send-event", device="gpu0",
                         events=[{"type": "rel", "data": {"axis": "x", "value": dx}},
                                 {"type": "rel", "data": {"axis": "y", "value": dy}}])

    def park(self) -> None:
        """The pointer into the screen's lower right corner, off every window:
        the compositor draws its cursor into the scanout, and a screendump
        must show the window alone."""
        mode = re.findall(r"OK_COMPOSITOR ready .* mode=(\d+)x(\d+) ", self.view())[-1]
        corner = f"pointer={int(mode[0]) - 1},{int(mode[1]) - 1}"
        self.pointer(9998, 9998)

        def parked() -> bool:
            drawn = re.findall(r"OK_COMPOSITOR frame=.* (pointer=-?\d+,-?\d+)\n", self.view())
            return bool(drawn) and drawn[-1] == corner
        self.until(parked, "a frame with the pointer in the corner")

    def click(self) -> None:
        for down in (True, False):
            self.qmp.command("input-send-event", device="gpu0",
                             events=[{"type": "btn", "data": {"down": down, "button": "left"}}])

    def screendump(self, name: str) -> Path:
        time.sleep(0.3)  # let QEMU refresh the console surface after the flush
        path = self.out / f"{name}.ppm"
        self.qmp.command("screendump", filename=str(path), device="gpu0")
        return path

    def stop(self) -> None:
        if self.process.poll() is None:
            self.process.kill()
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            pass
        try:
            rest = self.process.stdout.read()
            if rest:
                self.serial.extend(rest)
        except (OSError, ValueError):
            pass
        (self.out / f"serial-{self.label}.log").write_bytes(self.serial)


def boot(guest: Guest) -> dict:
    guest.until(lambda: b"oksh> " in guest.serial and STORAGE.search(guest.serial), "the shell on the ext4 root")
    match = STORAGE.search(guest.serial)
    return {"replayed": int(match.group(1)), "orphans": int(match.group(2))}


def session_window(text: str, app: str) -> dict:
    mapped = [m for m in ds.MAPPED.finditer(text) if m.group(2) == f"org.obfuscationos.{app}"]
    if not mapped:
        raise RuntimeError(f"the compositor did not map the {app} window")
    return dict(zip(("x", "y", "width", "height"), ds.window_of(text, app)))


def checkpoint(guest: Guest, kind: str, name: str, reference: dict, title: str | None = None,
               alone: bool = True) -> dict:
    """Replay the session so far; the screendump's window must equal the
    reference's last frame and every reported frame must match. The window
    is found by the client's app_id (its title is a display name). With other
    clients (not `alone`) the compositor also draws frames those report later."""
    marker = {"files": "OK_FILES", "logs": "OK_LOGS", "settings": "OK_PREFS", "tasks": "OK_TASKS"}.get(kind)

    def parsed():
        text = guest.view()
        if marker:
            return ds.app_script(text, marker)
        return (ds.terminal_script if kind == "terminal" else ds.editor_script)(text)

    def caught_up() -> bool:
        # The last presented frame shows every reported input (all PTY bytes
        # for the terminal), so the screendump shows what the replay draws.
        _, summary = parsed()
        if not summary["frames"]:
            return False
        if kind == "terminal":
            return ds.caught_up(guest.view(), "OK_TERM", summary["frames"][-1]["consumed"], summary["pty_bytes"])
        if kind == "logs":
            return True  # follow ticks are events that draw nothing; the callers wait for their frames
        return ds.caught_up(guest.view(), marker or "OK_EDIT", summary["frames"][-1]["events"], summary["events"])

    guest.park()
    guest.settle(marker=marker + " frame=" if marker else None)
    guest.until(caught_up, f"{name}: a frame showing every input")
    text = guest.view()
    if marker:
        script, summary = ds.app_script(text, marker)
    else:
        script, summary = (ds.terminal_script if kind == "terminal" else ds.editor_script)(text)
    replay = ds.run_reference(reference["tool"], reference["fonts"], script, guest.out, name)
    if replay["status"] != 0 or replay["mismatched"] or not replay["frames"]:
        raise RuntimeError(f"{name}: reference replay: {replay['output'][-800:]}")
    window = session_window(text, kind)
    dump = guest.screendump(name)
    differing = ds.compare_window(read_ppm(dump), read_ppm(replay["ppm"]), window["x"], window["y"])
    if differing:
        raise RuntimeError(f"{name}: the screendump's window differs from the reference in {differing} pixels")
    compositor = ds.compositor_matches(text, ds.client_digests(text))
    if (alone and compositor["unmatched"]) or not compositor["matched"]:
        raise RuntimeError(f"{name}: compositor window digests not reported by the client: {compositor}")
    look = theme_checks(read_ppm(dump), window, kind, summary["frames"][-1].get("focus", 1))
    return {"frames": replay["frames"], "window": window, "screendump": dump.name, "compositor": compositor,
            "summary": summary, "rows": replay["rows"], "theme": look}


# 朱印夜墨 tokens (lib/gui/theme.h) the screendumps must show.
THEME = {"ink": "161a24", "aged": "e6dcc6", "inactive": "d9cfb8", "cinnabar": "c8402a", "paper": "f4eee1",
         "paper_hi": "fffcf5", "term_bg": "1b2030", "aged_line": "cfc3a8"}


def theme_checks(image: tuple, window: dict, kind: str, focused: int) -> dict:
    """The window chrome and body in the screendump, pixel by pixel: the ink
    border, the title bar (aged with a 3 px cinnabar line when focused,
    inactive otherwise), the cinnabar close square, the body colour."""
    width, _, pixels = image

    def at(x: int, y: int) -> str:
        offset = ((window["y"] + y) * width + window["x"] + x) * 3
        return pixels[offset:offset + 3].hex()

    w, h = window["width"], window["height"]
    expected = {
        "border_left": (at(0, h // 2), THEME["ink"]),
        "border_bottom": (at(w // 2, h - 1), THEME["ink"]),
        "focus_line": (at(w // 2, 0), THEME["cinnabar"] if focused else THEME["ink"]),  # over the border
        "focus_line_3": (at(w // 2, 2), THEME["cinnabar"] if focused else THEME["inactive"]),
        "title_bar": (at(w // 2, 8), THEME["aged"] if focused else THEME["inactive"]),
        "title_rule": (at(w // 2, 31), THEME["aged_line"]),
        "close": (at(w - 2 - 6 - 24 + 2, 3 + 2 + 2), THEME["cinnabar"]),
        "body": (at(3, 33) if kind != "terminal" else at(4, 34), THEME["term_bg"] if kind == "terminal"
                 else THEME["paper"]),
    }
    wrong = {name: seen for name, (seen, want) in expected.items() if seen != want}
    if wrong:
        raise RuntimeError(f"the {kind} window does not show the theme: {wrong} (focused={focused})")
    return {"checked": sorted(expected), "focused": focused}


def end_session(guest: Guest, client_exit: str) -> dict:
    guest.until(lambda: re.search(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n", guest.view()) is not None,
                "the end of the session")
    text = guest.view()
    release = re.search(r"OK_COMPOSITOR release=(\S+) presents=(\d+)", text)
    if client_exit not in text or not re.search(r"OK_COMPOSITOR exit=0 client_exit=0 frames=\d+", text) or \
            not release or release.group(1) != "pass":
        raise RuntimeError(f"unclean session end: {release.group(0) if release else 'no release'}")
    guest.until(lambda: guest.view().rfind("oksh> ") > guest.view().find("OK_COMPOSITOR exit="), "the prompt")
    return {"presents": int(release.group(2))}


def terminal_session(guest: Guest, reference: dict) -> dict:
    guest.shell(f"{COMPOSITOR} /bin/wlterm")
    guest.until(lambda: "OK_TERM ready" in guest.view() and ds.TERM_FRAME.search(guest.view()), "wlterm's first frame")
    guest.settle(2.0)  # the shell's prompt

    def screen() -> dict:
        return ds.terminal_script(guest.view())[1]["screen"]

    guest.type("echo desk$((6*7))\n", "terminal")
    guest.until(lambda: any(row["text"] == "desk42" for row in screen().values()), "desk42 from the shell")
    first = checkpoint(guest, "terminal", "terminal-desk42", reference, "Terminal")
    guest.type(f"cat {SAMPLE}\n", "terminal")
    guest.until(lambda: any(row["text"].startswith(SAMPLE_FIRST) for row in screen().values()) and
                any(row["text"].startswith("全角") for row in screen().values()), "the CJK sample")
    second = checkpoint(guest, "terminal", "terminal-cjk", reference, "Terminal")
    rows = second["summary"]["screen"]
    shown = {k: v for k, v in rows.items() if v["text"]}
    if shown != {k: v for k, v in second["rows"].items() if v["text"]}:
        raise RuntimeError("the reference's screen differs from the terminal's row reports")
    line = next(row for row in rows.values() if row["text"].startswith(SAMPLE_FIRST))
    full = next(row for row in rows.values() if row["text"].startswith("全角"))
    if line["wide"] != [0, 2, 4, 6, 8, 10] or ds.column_of(line, "ABC") != 13:
        raise RuntimeError(f"CJK cells are not double width: {line}")
    if ds.column_of(full, "ＡＢＣ") != 6 or ds.column_of(full, "abc123") != 25:
        raise RuntimeError(f"fullwidth cells are not double width: {full}")
    cell = second["summary"]["cell"]
    ink = cjk_ink(guest.out / second["screendump"], second["window"], cell)
    if not all(width > cell[0] for width in ink):
        raise RuntimeError(f"an ideograph's ink is not wider than one cell: {ink}")
    title = session_window_title(guest.view(), "terminal")
    if title != "Terminal":
        raise RuntimeError(f"a fresh install's terminal is titled {title!r}, not the plain 'Terminal'")
    guest.type("exit\n", "terminal")
    guest.until(lambda: "OK_TERM child=exited status=0" in guest.view(), "the shell's exit")
    end = end_session(guest, "OK_TERM exit=0")
    return {"checkpoints": {"desk42": strip(first), "cjk": strip(second)}, "cjk_row": line, "fullwidth_row": full,
            "ink_widths": ink, "pty_bytes": second["summary"]["pty_bytes"], "title": title, **end}


def session_window_title(text: str, app: str) -> str:
    mapped = [m for m in ds.MAPPED.finditer(text) if m.group(2) == f"org.obfuscationos.{app}"]
    if not mapped:
        raise RuntimeError(f"the compositor did not map the {app} window")
    return mapped[-1].group(1)


def files_session(guest: Guest, reference: dict) -> dict:
    """wlfiles on /root over a compositor socket on ext4: copy notes.txt,
    rename the copy to a 57-byte name, make and delete a folder, open
    notes.txt in wledit (a second client) and come back."""
    guest.shell(f"{COMPOSITOR_EXT4} /bin/wlfiles /root")
    guest.until(lambda: "OK_FILES io=list" in guest.view() and "OK_FILES frame=" in guest.view(), "wlfiles' first frame")
    guest.settle(marker="OK_FILES frame=")

    def name_field(old: str, new: str):
        guest.chord("n", "ctrl", "files")
        for _ in old:
            guest.tap("backspace", None, ("OK_FILES ev=", 2))
        guest.type(new, "files")

    def io(op: str) -> list[dict]:
        return [entry for entry in ds.app_script(guest.view(), "OK_FILES")[1]["io"] if entry["op"] == op]

    name_field("notes.txt", "scratch.txt")
    guest.tap("f5", None, ("OK_FILES ev=", 2))
    guest.until(lambda: io("copy"), "the copy")
    name_field("scratch.txt", LONG_NAME)
    guest.tap("f2", None, ("OK_FILES ev=", 2))
    guest.until(lambda: io("rename"), "the rename")
    name_field(LONG_NAME, "archive")
    guest.tap("f7", None, ("OK_FILES ev=", 2))
    guest.until(lambda: io("mkdir"), "the new folder")
    guest.tap("esc", None, ("OK_FILES ev=", 2))
    guest.tap("home", None, ("OK_FILES ev=", 2))      # archive/ (folders first)
    guest.tap("delete", None, ("OK_FILES ev=", 2))
    guest.tap("delete", None, ("OK_FILES ev=", 2))
    guest.until(lambda: io("remove"), "the delete")
    worked = checkpoint(guest, "files", "files-operations", reference)
    results = {op: [entry["result"] for entry in io(op)] for op in ("copy", "rename", "mkdir", "remove")}
    if results != {"copy": [0], "rename": [0], "mkdir": [0], "remove": [0]}:
        raise RuntimeError(f"file operations: {results}")
    lists = [entry for entry in io("list") if entry["result"] == 0]
    if not lists or lists[-1]["count"] != 2:
        raise RuntimeError(f"the final listing of /root: {lists[-1:]}")
    # notes.txt is the first file after the folder was deleted: open it.
    guest.tap("home", None, ("OK_FILES ev=", 2))
    guest.tap("ret", None, ("OK_FILES ev=", 2))
    loaded = re.compile(r"OK_EDIT io=load path=[0-9a-f]+ result=(\d+) bytes=(\d+) [^\n]*\n")  # whole lines only
    guest.until(lambda: io("open") and loaded.search(guest.view()) is not None, "the editor started from Files")
    load = loaded.search(guest.view())
    if load.group(1) != "0" or int(load.group(2)) != len(CONTENT.encode()):
        raise RuntimeError(f"the editor opened from Files loaded {load.group(0)}")
    guest.until(lambda: "OK_EDIT frame=" in guest.view(), "the editor's frame")
    guest.tap("q", "ctrl")                               # the editor has the keyboard
    guest.until(lambda: "OK_EDIT exit=0" in guest.view(), "the editor's exit")
    # Back to Files: the pointer to the screen's centre (inside the window), a click.
    guest.pointer(-2000, -2000)
    guest.pointer(320, 240)
    before = guest.view().count("OK_FILES ev=")
    guest.click()
    guest.until(lambda: guest.view().count("OK_FILES ev=") >= before + 2, "the click on Files")
    guest.tap("q", "ctrl", ("OK_FILES ev=", 0))
    end = end_session(guest, "OK_FILES exit=0")
    return {"operations": strip(worked), "results": results, "editor_load": int(load.group(2)),
            "title": session_window_title(guest.view(), "files"), **end}


def logs_session(guest: Guest, reference: dict) -> dict:
    """wllogs following a file another process appends to, then the kernel
    log source (not readable on this kernel: reported, not hidden)."""
    guest.shell(f"/bin/sh -c 'i=0; while [ $i -lt 6 ]; do i=$((i+1)); echo gate-line-$i >> {FOLLOW_LOG}; "
                f"sleep 1; done' &")
    guest.until(lambda: "oksh> " in guest.view(), "the background writer")
    guest.shell(f"{COMPOSITOR} /bin/wllogs --source 3 {FOLLOW_LOG}")
    guest.until(lambda: "OK_LOGS ready" in guest.view() and "OK_LOGS frame=" in guest.view(), "wllogs' first frame")
    guest.until(lambda: re.search(r"OK_LOGS frame=\d+ events=\d+ source=3 lines=6 ", guest.view()) is not None,
                "all six followed lines")
    followed = checkpoint(guest, "logs", "logs-follow", reference)
    frames = [int(m) for m in re.findall(r"OK_LOGS frame=\d+ events=\d+ source=3 lines=(\d+) ", guest.view())]
    # Up three times in the source list: the kernel log.
    for source in (2, 1, 0):
        start = len(guest.view())
        guest.tap("up")
        guest.until(lambda: re.search(rf"OK_LOGS frame=\d+ events=\d+ source={source} ", guest.view()[start:]),
                    f"log source {source}")
    kernel = checkpoint(guest, "logs", "logs-kernel", reference)
    reads = [entry for entry in ds.app_script(guest.view(), "OK_LOGS")[1]["io"] if entry["op"] == "read"]
    kernel_readable = any(entry["result"] == 0 and entry["path"] in ("/dev/kmsg", "/proc/kmsg", "/tmp/kernel.log")
                          for entry in reads)
    guest.tap("q", "ctrl")
    end = end_session(guest, "OK_LOGS exit=0")
    return {"follow": strip(followed), "kernel": strip(kernel), "line_counts": sorted(set(frames)),
            "kernel_log_readable": kernel_readable, "title": session_window_title(guest.view(), "logs"), **end}


SETTINGS_TITLES = {"plain": "Settings", "fun": "Upsettings"}


def settings_session(guest: Guest, reference: dict, start: str) -> dict:
    """wlsettings showing the stored style `start` (正常名 plain on a fresh
    install) under its title; one key on the 整活名 / 正常名 toggle chooses
    the other style, saves it and retitles the window at once."""
    target = "fun" if start == "plain" else "plain"
    guest.shell(f"{COMPOSITOR} /bin/wlsettings")
    guest.until(lambda: "OK_PREFS ready" in guest.view() and "OK_PREFS frame=" in guest.view(), "wlsettings' first frame")
    guest.settle(marker="OK_PREFS frame=")
    ready = re.search(r"OK_PREFS ready [^\n]* style=(\d+) title=([0-9a-f]+) titles=([0-9a-f]+),([0-9a-f]+)\n",
                      guest.view())
    if not ready:
        raise RuntimeError("wlsettings reported no ready line with both titles")
    shown = "plain" if int(ready.group(1)) % 2 else "fun"
    title = bytes.fromhex(ready.group(2)).decode()
    titles = {"fun": bytes.fromhex(ready.group(3)).decode(), "plain": bytes.fromhex(ready.group(4)).decode()}
    mapped = session_window_title(guest.view(), "settings")
    if (shown, title, mapped, titles) != (start, SETTINGS_TITLES[start], SETTINGS_TITLES[start], SETTINGS_TITLES):
        raise RuntimeError(f"wlsettings shows {shown} titled {title!r} (mapped {mapped!r}, titles {titles}); "
                           f"expected {start} titled {SETTINGS_TITLES[start]!r}")
    guest.tap("left" if target == "fun" else "right", None, ("OK_PREFS ev=", 2))
    guest.until(lambda: re.search(r"OK_PREFS io=save path=[0-9a-f]+ to=- result=-?\d+\n", guest.view()) is not None,
                "the settings save")
    saved = re.search(r"OK_PREFS io=save path=[0-9a-f]+ to=- result=(-?\d+)\n", guest.view()).group(1)
    if saved != "0":
        raise RuntimeError(f"wlsettings saved with result {saved}")
    guest.until(lambda: "OK_PREFS retitle=" in guest.view(), "the retitle")
    retitle = bytes.fromhex(re.search(r"OK_PREFS retitle=([0-9a-f]+)\n", guest.view()).group(1)).decode()
    if retitle != SETTINGS_TITLES[target]:
        raise RuntimeError(f"choosing {target} retitled the window {retitle!r}")
    # The reference draws the new title in the chrome; the screendump must show it.
    toggled = checkpoint(guest, "settings", f"{guest.label}-settings-{target}", reference)
    if f"names={target}" not in toggled["summary"]["frames"][-1]["state"]:
        raise RuntimeError(f"the last settings frame shows {toggled['summary']['frames'][-1]['state']}")
    guest.tap("q", "ctrl")
    end = end_session(guest, "OK_PREFS exit=0")
    return {"toggle": strip(toggled), "result": 0, "start": start, "chosen": target, "titles": [title, retitle],
            **end}


def names_check(guest: Guest, expected: str) -> dict:
    """A new terminal window shows the stored style: its title is the
    terminal's display name (plain Terminal, fun Fauxminal in en)."""
    guest.shell(f"{COMPOSITOR} /bin/wlterm")
    guest.until(lambda: any(m.group(2) == "org.obfuscationos.terminal" for m in ds.MAPPED.finditer(guest.view())),
                "the mapped terminal")
    title = session_window_title(guest.view(), "terminal")
    guest.until(lambda: "OK_TERM ready" in guest.view() and ds.TERM_FRAME.search(guest.view()), "its first frame")
    guest.settle(2.0)  # the shell's prompt
    guest.type("exit\n", "terminal")
    guest.until(lambda: "OK_TERM child=exited status=0" in guest.view(), "the shell's exit")
    end_session(guest, "OK_TERM exit=0")
    if title != expected:
        raise RuntimeError(f"the terminal is titled {title!r}, expected {expected!r}")
    return {"app": "terminal", "title": title}


def cjk_ink(path: Path, window: dict, cell: list[int]) -> list[int]:
    """Ink width of each of the six ideographs on the sample's first row of
    the screendump: the row is found by its ink, the cells by the grid."""
    width, height, pixels = read_ppm(path)
    # The grid starts inside the 2 px window border and 32 px title bar, after
    # the 6 px pad (apps/gui/terminal/view.h, lib/gui/theme.h).
    x0 = window["x"] + 2 + 6
    top = window["y"] + 32 + 6
    rows = (window["height"] - 32 - 2 - 12) // cell[1]
    best = None
    for row in range(rows):
        y = top + row * cell[1]
        widths = []
        for glyph in range(6):
            left = x0 + glyph * 2 * cell[0]
            columns = [x for x in range(left, left + 2 * cell[0])
                       if any(pixels[((y + dy) * width + x) * 3:((y + dy) * width + x) * 3 + 3] != TERM_BG
                              for dy in range(cell[1]))]
            widths.append(max(columns) - min(columns) + 1 if columns else 0)
        if all(widths) and (best is None or sum(widths) > sum(best)):
            best = widths
    return best or []


def strip(record: dict) -> dict:
    return {k: v for k, v in record.items() if k not in ("summary", "rows")}


def editor_session(guest: Guest, reference: dict, steps) -> dict:
    guest.shell(f"{COMPOSITOR} /bin/wledit {DOCUMENT}")
    guest.until(lambda: "OK_EDIT io=load" in guest.view() and "OK_EDIT frame=" in guest.view(), "wledit's first frame")
    result = steps()
    guest.tap("q", "ctrl")  # the editor exits on this event: no report to wait for
    end = end_session(guest, "OK_EDIT exit=0")
    script, summary = ds.editor_script(guest.view())
    replay = ds.run_reference(reference["tool"], reference["fonts"], script, guest.out, f"{guest.label}-editor-final")
    if replay["status"] != 0 or replay["mismatched"]:
        raise RuntimeError(f"editor replay: {replay['output'][-800:]}")
    return {"io": summary["io"], "events": summary["events"], "frames": replay["frames"], **result, **end}


def write_session(guest: Guest, reference: dict) -> dict:
    def steps():
        guest.type(CONTENT, "editor")
        guest.chord("s", "ctrl")
        guest.until(lambda: "OK_EDIT io=save" in guest.view(), "the save")
        saved = checkpoint(guest, "editor", "editor-saved", reference, "Editor")
        save = [entry for entry in saved["summary"]["io"] if entry["op"] == "save"]
        if save != [{"op": "save", "result": 0, "bytes": len(CONTENT.encode())}]:
            raise RuntimeError(f"save result: {save}")
        if saved["summary"]["frames"][-1]["dirty"] or \
                saved["summary"]["frames"][-1]["fnv"] != f"{ds.fnv1a(CONTENT.encode()):08x}":
            raise RuntimeError("the saved frame is not the typed, clean document")
        return {"saved": strip(saved)}
    return editor_session(guest, reference, steps)


def reopen_session(guest: Guest, reference: dict, cjk: bool) -> dict:
    def steps():
        opened = checkpoint(guest, "editor", f"{guest.label}-editor-reopened", reference, "Editor")
        load = opened["summary"]["io"][0]
        if load != {"op": "load", "result": 0, "bytes": len(CONTENT.encode())} or \
                opened["summary"]["frames"][-1]["fnv"] != f"{ds.fnv1a(CONTENT.encode()):08x}":
            raise RuntimeError(f"the reopened document differs: {load}")
        result = {"reopened": strip(opened)}
        if cjk:
            guest.chord("o", "ctrl")
            for _ in DOCUMENT:
                guest.tap("backspace", None, ("OK_EDIT ev=", 2))
            guest.type(SAMPLE + "\n", "editor")
            guest.until(lambda: guest.view().count("OK_EDIT io=load") >= 2 and
                        "OK_EDIT frame=" in guest.view()[guest.view().rfind("OK_EDIT io=load"):],
                        "the CJK sample's load and its first frame")
            sample = checkpoint(guest, "editor", f"{guest.label}-editor-cjk", reference, "Editor")
            if sample["summary"]["io"][1]["result"] != 0:
                raise RuntimeError(f"the CJK sample did not load: {sample['summary']['io'][1]}")
            result["cjk"] = strip(sample)
        return result
    return editor_session(guest, reference, steps)


def host_checks(disk: Path, out: Path) -> dict:
    fsck = subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True, text=True)
    (out / "e2fsck.txt").write_text(fsck.stdout + fsck.stderr)
    # e2fsck -n on an image with a journal to replay reports it; the
    # kernel replays at the next mount (boot 2), so only real errors fail.
    content = subprocess.run(["debugfs", "-R", f"cat {DOCUMENT}", str(disk)], capture_output=True)
    (out / "debugfs-notes.txt").write_bytes(content.stdout + content.stderr)
    renamed = subprocess.run(["debugfs", "-R", f"cat /root/{LONG_NAME}", str(disk)], capture_output=True)
    listing = subprocess.run(["debugfs", "-R", "ls -l /root", str(disk)], capture_output=True, text=True)
    settings = subprocess.run(["debugfs", "-R", "cat /etc/okgui/settings.conf", str(disk)], capture_output=True,
                              text=True)
    (out / "debugfs-root.txt").write_text(listing.stdout + listing.stderr + settings.stdout + settings.stderr)
    return {"e2fsck_exit": fsck.returncode, "document_on_disk": content.stdout == CONTENT.encode(),
            "document_bytes": len(content.stdout), "long_name_on_disk": renamed.stdout == CONTENT.encode(),
            "archive_gone": "archive" not in listing.stdout, "settings_on_disk": "names = fun" in settings.stdout}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The distribution's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.ext4.img with the desktop staged")
    parser.add_argument("--reference", required=True, type=Path,
                        help="tools/build_desktop.py host build (its reference renderer and fonts)")
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs, screendumps and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=900, help="Seconds per boot")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    reference = {"tool": args.reference.resolve() / "stage/bin/reference",
                 "fonts": args.reference.resolve() / "stage/share/fonts/okgui"}
    if not reference["tool"].is_file():
        raise SystemExit(f"no reference renderer in {args.reference}")
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running",
                    "rootfs_sha256": ds.sha256_file(args.rootfs), "kernel_sha256": ds.sha256_file(args.kernel)}
    guest = None
    with tempfile.TemporaryDirectory(prefix="ok-desk-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        try:
            guest = Guest(args, disk, Path(directory) / "qmp1.sock", out, "boot1")
            result["command"] = guest.command
            result["boot1"] = {"storage": boot(guest)}
            result["boot1"]["terminal"] = terminal_session(guest, reference)
            result["boot1"]["write"] = write_session(guest, reference)
            result["boot1"]["reopen"] = reopen_session(guest, reference, cjk=True)
            result["boot1"]["files"] = files_session(guest, reference)
            result["boot1"]["logs"] = logs_session(guest, reference)
            # A fresh install shows plain names; Settings turns fun names on.
            result["boot1"]["settings"] = settings_session(guest, reference, "plain")
            result["boot1"]["names"] = names_check(guest, "Fauxminal")
            guest.stop()  # a power cut: no shutdown, no sync
            guest = None
            result["host"] = host_checks(disk, out)
            if not all(result["host"][key] for key in ("document_on_disk", "long_name_on_disk", "archive_gone",
                                                         "settings_on_disk")):
                raise RuntimeError(f"debugfs does not read the saved document after the power cut: {result['host']}")
            guest = Guest(args, disk, Path(directory) / "qmp2.sock", out, "boot2")
            result["boot2"] = {"storage": boot(guest)}
            result["boot2"]["reopen"] = reopen_session(guest, reference, cjk=False)
            # The fun style survived the power cut; Settings switches back to plain.
            result["boot2"]["names"] = [names_check(guest, "Fauxminal")]
            result["boot2"]["settings"] = settings_session(guest, reference, "fun")
            result["boot2"]["names"].append(names_check(guest, "Terminal"))
            guest.stop()
            guest = None
            fsck = subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True, text=True)
            (out / "e2fsck-final.txt").write_text(fsck.stdout + fsck.stderr)
            result["host"]["e2fsck_final_exit"] = fsck.returncode
            result["status"] = "passed"
            b1 = result["boot1"]
            frames = (b1["terminal"]["checkpoints"]["cjk"]["frames"], b1["write"]["frames"], b1["reopen"]["frames"],
                      result["boot2"]["reopen"]["frames"])
            print(f"PASS scope=hardware arch={args.arch} terminal=desk42,cjk wide={b1['terminal']['cjk_row']['wide']} "
                  f"ink={','.join(map(str, b1['terminal']['ink_widths']))} editor=save,reopen,cjk durable=pass "
                  f"files=copy,rename-long,mkdir,delete,open logs=follow{b1['logs']['line_counts'][-1]},"
                  f"kernel-log={'yes' if b1['logs']['kernel_log_readable'] else 'unavailable'} "
                  f"settings=Settings>Upsettings|cut|Upsettings>Settings names=Terminal>Fauxminal|cut|Fauxminal>Terminal theme=locked "
                  f"replayed={result['boot2']['storage']['replayed']} frames={'+'.join(map(str, frames))} "
                  f"screendumps={len([p for p in out.glob('*.ppm') if not p.name.endswith('-reference.ppm')])}", flush=True)
            return 0
        except BaseException as error:
            result["status"] = "failed"
            result["error"] = repr(error)
            result["traceback"] = traceback.format_exc()
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            if guest is not None:
                guest.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")


if __name__ == "__main__":
    sys.exit(main())
