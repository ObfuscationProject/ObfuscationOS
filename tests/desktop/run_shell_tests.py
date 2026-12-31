#!/usr/bin/env python3
"""Hosted model test of the greeter and the desktop shell (scope=model).

  run_shell_tests.py --desktop DIR --compositor DIR --fonts DIR --output NEW_DIR
                     [--mode WxH]... [--locale zh|en]... [--shots DIR] [--seeds N]

DESKTOP and COMPOSITOR are outputs of `tools/build_desktop.py host` and
`tools/build_compositor.py host` (either may be built with --sanitize). The
compositor runs in its session mode with the in-memory seat
(tests/compositor/backend_fake.c); this program is a small sessiond: OKCOMP1
to the compositor, OKSESS1 to the clients, passwords compared in memory after
a delay. Everything runs as the invoking user.

Scenario `session`: no account -> the first-account form (a mismatch, then an
account) -> login -> the desktop; the launcher by pointer and by keys; three
programs, one that cannot start and one that fails; the task list activates,
minimises and closes; the input-method slot; a settings change; lock, a wrong
and a right password; the confirmation cancelled, then log out, which ends
every program; login again; shutdown from the greeter.
Scenario `restarts`: a greeter started as the lock screen, a killed greeter
under a lock, no sessiond at first, a leader killed with SIGTERM while a
program ignores it.

Before them tests/desktop/repaint_programs.py compares partial frames of both
programs with complete ones under random events (--seeds N: more of them).

Every reported frame is redrawn by shell_reference and compared by digest;
at checkpoints the compositor's screen must show the reference's pixels. The
password must appear in no output, in clear or in hex.

No guest and no kernel code run here; scripts/test_desktop_shell.py is the
guest gate.
"""
from __future__ import annotations

import argparse
import atexit
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import desktop_shell as shell  # noqa: E402
from compositor_features import KNOWN_REPORT  # noqa: E402
import desktop_session as ds  # noqa: E402
import repaint_programs  # noqa: E402

PASSWORD, WRONG = "Seal-7 ink", "seal-7 ink"
STARTED: list[subprocess.Popen] = []  # every process, to end them when a scenario fails


class Sessiond(threading.Thread):
    """The part of sessiond the shell needs, over the real compositor."""

    def __init__(self, session: "Session", accounts: dict[str, str], persistent: bool, delay: float):
        super().__init__(daemon=True)
        self.session, self.accounts, self.persistent, self.delay = session, accounts, persistent, delay
        self.lock = threading.RLock()
        self.watchers: list[socket.socket] = []
        self.requests: list[str] = []
        self.sessions: dict[int, dict] = {}
        self.next_id = 1
        self.path = session.sockets / "sessiond.sock"
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(str(self.path))
        self.server.listen(16)
        self.control = socket.socket(socket.AF_UNIX)
        self.control.settimeout(20)
        self.control.connect(str(session.sockets / "run/control"))
        self.control_buffer = b""
        self.greeter: subprocess.Popen | None = None
        self.leader: subprocess.Popen | None = None
        self.ended = threading.Event()
        self.ending = 0

    # OKCOMP1
    def ask(self, line: str) -> str:
        with self.lock:
            self.control.sendall(f"OKCOMP1 {line}\n".encode())
            while True:
                while b"\n" not in self.control_buffer:
                    data = self.control.recv(4096)
                    if not data:
                        raise AssertionError("the compositor closed the control connection")
                    self.control_buffer += data
                reply, _, self.control_buffer = self.control_buffer.partition(b"\n")
                if not reply.startswith(b"OKCOMP1 EVENT"):
                    return reply.decode()

    def start_greeter(self, lock: int = 0) -> None:
        reply = self.ask(f"GREETER uid={os.getuid()}")
        env = {"WAYLAND_DISPLAY": reply.split("display=")[1], "OK_GREETER_MODE": "lock" if lock else "login"}
        env["OKGUI_SETTINGS"] = str(self.session.work / "system.conf")
        if lock:
            env["OK_GREETER_LOOK"] = self.sessions[lock].get("look", "")
            env |= {"OK_SESSION_ID": str(lock), "OK_GREETER_USER": self.sessions[lock]["user"]}
        self.greeter = self.session.spawn("greeter", ["wlgreeter", "--sessiond", str(self.path)], env)

    def start_leader(self, number: int) -> None:
        reply = self.ask(f"START id={number} uid={os.getuid()}")
        runtime = self.session.sockets / f"user-{number}"
        runtime.mkdir(mode=0o700)
        self.leader = self.session.spawn(
            "desktop", ["wldesktop", "--sessiond", str(self.path), "--entries", str(self.session.entries),
                        "--net-state", str(self.session.net), "--input-method", str(self.session.engine)],
            {"WAYLAND_DISPLAY": reply.split("display=")[1], "OK_SESSION_ID": str(number),
             "XDG_RUNTIME_DIR": str(runtime), "HOME": str(self.session.home)})
        threading.Thread(target=self.follow, args=(number, self.leader), daemon=True).start()

    def follow(self, number: int, leader: subprocess.Popen) -> None:
        """A dead leader ends its session, unless a log out ended it first."""
        leader.wait()
        if self.ending != number:
            try:
                self.ask(f"END id={number}")
            except OSError:
                return  # the scenario failed and the compositor is gone
        with self.lock:
            self.sessions.pop(number, None)
        self.event(f"ended id={number}")
        if not self.persistent:
            self.stop_greeter()
            self.start_greeter()
        self.ended.set()

    def stop_greeter(self) -> None:
        if self.greeter and self.greeter.poll() is None:
            self.greeter.terminate()
            if self.greeter.wait(10) != 0:
                raise AssertionError("wlgreeter failed on SIGTERM")

    def event(self, text: str) -> None:
        with self.lock:
            for watcher in list(self.watchers):
                try:
                    watcher.sendall(f"EVENT {text}\n".encode())
                except OSError:
                    self.watchers.remove(watcher)

    # OKSESS1
    def run(self) -> None:
        while True:
            try:
                peer, _ = self.server.accept()
            except OSError:
                return
            threading.Thread(target=self.serve, args=(peer,), daemon=True).start()

    def serve(self, peer: socket.socket) -> None:
        line = b""
        while not line.endswith(b"\n"):
            data = peer.recv(512)
            if not data:
                peer.close()
                return
            line += data
        words = line.decode().split()
        verb, fields = words[1], dict(word.split("=", 1) for word in words[2:])
        self.requests.append(verb)
        reply = "OKSESS1 ERROR code=invalid"
        after = None
        if verb == "WATCH":
            with self.lock:
                self.watchers.append(peer)
            return
        if verb == "STATE":
            reply = (f"OKSESS1 STATE accounts={'ready' if self.accounts else 'unconfigured'} greeter=1 "
                     f"active={max(self.sessions, default=0)}")
        elif verb == "USERS":
            reply = "".join(f"USER uid={1000 + i if i else 0} name={n}\n" for i, n in enumerate(self.accounts)) + "END"
        elif verb in ("ENROLL_LOGIN", "AUTHENTICATE", "UNLOCK"):
            time.sleep(self.delay)
            number = int(fields.get("id", 0))
            user = fields.get("user") or self.sessions[number]["user"]
            if verb == "ENROLL_LOGIN" and not self.accounts:
                self.accounts |= dict.fromkeys(("root", user), bytes.fromhex(fields["secret"]).decode())
            good = self.accounts.get(user) == bytes.fromhex(fields["secret"]).decode()
            reply = "OKSESS1 ERROR code=denied"
            if good and verb == "UNLOCK":
                self.ask(f"UNLOCK id={number}")
                reply, after = "OKSESS1 OK", lambda: self.event(f"unlocked id={number}")
            elif good:
                number, self.next_id = self.next_id, self.next_id + 1
                self.sessions[number] = {"user": user}
                self.start_leader(number)
                reply, after = f"OKSESS1 CREATED id={number}", lambda: self.event(f"created id={number}")
        elif verb == "APPEARANCE":
            if re.fullmatch(r"[01][01][012]", fields["look"]):
                self.sessions[int(fields["id"])]["look"] = fields["look"]
                reply = "OKSESS1 OK"
        elif verb == "LOCK":
            number = int(fields["id"])
            self.ask(f"LOCK id={number}")
            reply = "OKSESS1 OK"

            def after() -> None:
                if self.persistent:
                    self.event(f"locked id={number} look={self.sessions[number].get('look', '')}")
                else:
                    self.stop_greeter()
                    self.start_greeter(number)
        elif verb == "LOGOUT":
            reply = "OKSESS1 OK"
            self.ended.clear()
            self.ending = number = int(fields["id"])

            def after() -> None:
                """As sessiond: the compositor closes the session, then the leader gets SIGTERM."""
                self.ask(f"END id={number}")
                self.session.until("compositor", rf"session=destroyed kind=user id={number}\b", "the closed session")
                self.leader.terminate()
        elif verb in ("SHUTDOWN", "REBOOT"):
            reply, after = "OKSESS1 OK", lambda: self.event("shutdown")
        peer.sendall(reply.encode() + b"\n")
        peer.close()
        if after:
            after()


class Session(shell.PanelDriver):
    """The hosted compositor, the fake sessiond and what the clients print."""

    def __init__(self, work: Path, args, mode: tuple[int, int], locale: str, accounts: dict[str, str],
                 persistent: bool = True, delay: float = 2.3):
        self.work, self.mode, self.args, self.locale = work, mode, args, locale
        for name in ("dump", "home", "entries"):
            (work / name).mkdir(parents=True)
        # Not below the output: a socket's path has at most 107 bytes, and a
        # checkout may lie deep.
        self.sockets = Path(tempfile.mkdtemp(prefix="okshell-"))
        atexit.register(shutil.rmtree, self.sockets, ignore_errors=True)
        (self.sockets / "run").mkdir()
        self.home, self.entries, self.net = work / "home", work / "entries", work / "net-state"
        self.settings = work / "home/.config/okgui/settings.conf"
        self.settings.parent.mkdir(parents=True)
        self.settings.write_text(f"locale = {locale}\n")
        (work / "system.conf").write_text(f"locale = {locale}\n")
        self.login_look = f"locale={int(locale == 'zh')} style=0 wallpaper=0"
        self.net.write_text("interface eth0\nmethod dhcp\naddress 10.0.2.15/24\ngateway 10.0.2.2\n")
        fonts = f"--font-dir {args.fonts}"
        self.write_entry("terminal", f"{args.desktop}/stage/bin/wlterm {fonts} --cols 60 --rows 16", "terminal", 10)
        self.write_entry("files", f"{args.desktop}/stage/bin/wlfiles {fonts} .", "files", 20)
        self.write_entry("logs", f"{args.desktop}/stage/bin/wllogs {fonts}", "logs", 30)
        self.write_entry("gone", "/no/such/program", "pkg", 40)
        self.write_entry("editor", f"{args.desktop}/stage/bin/wledit {fonts} notes.txt", "editor", 42)
        self.write_entry("settings", f"{args.desktop}/stage/bin/wlsettings {fonts}", "settings", 44)
        self.write_entry("fails", "/bin/false", "recovery", 50)
        (self.entries / "broken.desktop").write_text("[Desktop Entry]\nName=x\n")
        self.engine = work / "engine.sh"  # started with the desktop, ended with it
        self.engine.write_text("#!/bin/sh\nexec sleep 3600\n")
        self.engine.chmod(0o755)
        os.mkfifo(work / "input")
        self.fifo = os.open(work / "input", os.O_RDWR | os.O_NONBLOCK)
        self.files: dict[str, Path] = {}
        self.processes: list[subprocess.Popen] = []
        self.compositor = self.spawn(
            "compositor", [str(args.compositor / "stage/bin/compositor"), "--session-dir", str(self.sockets / "run"),
                           "--seatd", "none", "--control-uid", str(os.getuid()), "--trace", "--xkb-root",
                           str(args.compositor / "stage/share/X11/xkb")],
            {"COMPOSITOR_FAKE_MODE": f"{mode[0]}x{mode[1]}", "COMPOSITOR_FAKE_INPUT": str(work / "input"),
             "COMPOSITOR_FAKE_DUMP": str(work / "dump")})
        self.until("compositor", r"OK_COMPOSITOR ready control=", "the compositor")
        self.sessiond = Sessiond(self, accounts, persistent, delay)
        self.pointer = None

    def change_appearance(self, wallpaper: str, number: int) -> str:
        locale = "en" if self.locale == "zh" else "zh"
        language = int(locale == "zh")
        # Replaced as Settings does it: a reader never sees a truncated file.
        new = self.settings.with_suffix(".new")
        new.write_text(f"locale = {locale}\nnames = fun\nwallpaper = {wallpaper}\n")
        new.replace(self.settings)
        look = f"locale={language} style=1 wallpaper={number}"
        self.until("desktop", rf"surface=background .* {look}$", "the new desktop")
        self.wait(lambda: self.sessiond.sessions[1].get("look") == f"{language}1{number}", "the settings at sessiond")
        return look

    def write_entry(self, name: str, command: str, key: str, order: int) -> None:
        (self.entries / f"{name}.desktop").write_text(f"ID={name}\nEXEC={command}\nNAME_KEY={key}\nORDER={order}\n")

    def spawn(self, name: str, command: list[str], extra: dict[str, str]) -> subprocess.Popen:
        if not command[0].startswith("/"):
            command = [str(self.args.desktop / "stage/bin" / command[0]), *command[1:], "--font-dir",
                       str(self.args.fonts)]
        env = {"OKGUI_TRACE": "1", "PATH": "/usr/bin:/bin", "HOME": str(self.home), "TZ": "UTC", "SHELL": "/bin/sh", "TERM": "xterm",
               "OKGUI_NAMES": str(ROOT / "apps/gui/names/names.tsv"),
               "ASAN_OPTIONS": "detect_leaks=1:abort_on_error=0:exitcode=99", "UBSAN_OPTIONS": "print_stacktrace=1"}
        path = self.work / f"{name}.txt"
        with path.open("ab") as output:
            self.files[name] = path  # another thread may read it from now on
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
                                       env=env | extra, cwd=self.work, start_new_session=True)
        self.processes.append(process)
        STARTED.append(process)
        return process

    # What was printed
    def text(self, name: str) -> str:
        path = self.files.get(name)
        text = path.read_bytes().decode(errors="replace") if path else ""
        return text[:text.rfind("\n") + 1]

    def count(self, name: str, pattern: str) -> int:
        return len(re.findall(pattern, self.text(name), re.M))

    def until(self, name: str, pattern: str, what: str, at_least: int = 1, timeout: float = 40) -> re.Match:
        deadline = time.monotonic() + timeout
        while True:
            found = list(re.finditer(pattern, self.text(name), re.M))
            if len(found) >= at_least:
                return found[-1]
            if time.monotonic() > deadline or (self.processes and self.processes[0].poll() is not None):
                raise AssertionError(f"timeout waiting for {what} ({pattern} x{at_least}) in {name}:\n"
                                     + self.text(name)[-2500:])
            time.sleep(0.05)

    def wait(self, predicate, what: str, timeout: float = 30) -> None:
        deadline = time.monotonic() + timeout
        while not predicate():
            if time.monotonic() > deadline:
                raise AssertionError(f"timeout waiting for {what}")
            time.sleep(0.05)

    def settle(self, quiet: float = 0.6) -> None:
        """Until no process printed a frame for `quiet` seconds."""
        last, stamp = None, time.monotonic()
        while time.monotonic() - stamp < quiet:
            now = [self.count("compositor", r"^OK_COMPOSITOR frame=")]
            if now != last:
                last, stamp = now, time.monotonic()
            time.sleep(0.05)
        self.prune()

    def prune(self) -> Path:
        """The last presented screen; older dumps are not kept."""
        dumps = sorted((self.work / "dump").glob("frame-*.ppm"), key=lambda p: int(p.stem.split("-")[1]))
        for path in dumps[:-1]:
            path.unlink()
        return dumps[-1]

    # Input
    def send(self, line: str) -> None:
        os.write(self.fifo, (line + "\n").encode())
        time.sleep(0.015)

    def tap(self, name: str, modifier: str | None = None) -> None:
        # One write: a compositor that is slow between a press and its release
        # lets the client repeat the key.
        self.send("\n".join(f"key {ds.EVDEV[key]} {down}" for key, down in
                            ([(modifier, 1)] if modifier else []) + [(name, 1), (name, 0)] +
                            ([(modifier, 0)] if modifier else [])))

    def type(self, text: str) -> None:
        for name, shift in ds.key_strokes(text):
            self.tap(name, "shift" if shift else None)

    def move(self, x: int, y: int) -> None:
        self.send("rel -9000 -9000")
        self.send(f"rel {x} {y}")
        self.pointer = (x, y)

    def click(self, x: int, y: int, button: int = 0x110) -> None:
        self.move(x, y)
        self.send(f"button {button} 1")
        self.send(f"button {button} 0")

    def tools(self) -> dict:
        return {"reference": self.args.desktop / "stage/bin/shell_reference", "fonts": self.args.fonts,
                "names": ROOT / "apps/gui/names/names.tsv"}

    # Checks
    def screen(self, name: str, at: dict[str, tuple[int, int]], context: list[str]) -> None:
        """The screen shows the last frame of each surface in `at` (surface ->
        position), apart from the pointer; saved as NAME.png."""
        # A client prints its frame before the compositor shows it. Take the
        # frames first, and the screen once it is quiet after them. A frame
        # that arrives meanwhile, such as the clock's next minute, starts over.
        def last_frames():
            return {surface: shell.frames(self.text("greeter" if surface == "greeter" else "desktop"),
                                          surface, self.mode)[-1].line for surface in at}

        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            frames = last_frames()
            self.settle()
            dump = self.prune()
            if frames == last_frames():
                break
        else:
            raise AssertionError(f"{name}: the screen did not settle")
        lines, places = list(context), []
        for surface, position in at.items():
            path = self.work / f"{name}-{surface}.ppm"
            lines += [frames[surface], f"ppm {path}"]
            places.append((path, position))
        shell.run_reference(self.tools(), lines, self.entries, self.work / f"{name}-reference.txt")
        shell.compare_screen(dump, places, self.pointer)
        shots = self.args.shots or self.work
        shell.write_png(dump, shots / f"{name}-{self.locale}-{self.mode[0]}x{self.mode[1]}.png")

    def finish(self, secrets: list[str]) -> dict:
        """End the compositor and replay every frame of the session."""
        self.compositor.terminate()
        self.compositor.wait(20)
        self.sessiond.server.close()
        for process in self.processes:
            if process.poll() is None:
                process.terminate()
        for process in self.processes:
            try:
                process.wait(10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        os.close(self.fifo)
        for name in self.files:
            text = self.text(name)
            reports = [line for line in text.splitlines()
                       if re.search(r"(Address|Undefined|Leak)Sanitizer|runtime error:", line)]
            if any(name != "compositor" or not KNOWN_REPORT.search(line) for line in reports):
                raise AssertionError(f"a sanitizer report in {self.files[name]}")
            for secret in secrets:
                if name != "typed" and (secret in text or secret.encode().hex() in text):
                    raise AssertionError(f"a password appears in {self.files[name]}")
        result = {}
        for name in ("greeter", "desktop"):
            found = shell.frames(self.text(name), None, self.mode)
            users = ",".join(self.sessiond.accounts) or "-"
            result[name] = shell.replay(self.tools(), found, self.entries, self.work / f"{name}-replay.txt",
                                        [f"users {users}", "lock ann"])
        for path in (self.work / "dump").glob("frame-*.ppm"):
            path.unlink()
        return result


GREETER_FRAME = r"^OK_GREETER frame=\d+ .*"


def scenario_session(work: Path, args, mode: tuple[int, int], locale: str) -> dict:
    s = Session(work, args, mode, locale, {})
    d = s.sessiond
    d.start()
    d.start_greeter()
    s.until("greeter", r"frame=\d+ secret=empty .*mode=enroll ", "the first-account form")
    if d.requests.count("USERS") != 1 or "STATE" in d.requests:
        raise AssertionError(f"expected one account snapshot: {d.requests}")
    s.move(20, 300)
    s.type("ann")
    s.tap("ret")
    s.type(PASSWORD)
    s.tap("ret")
    s.type(WRONG)
    s.tap("ret")
    s.until("greeter", r"mode=enroll message=mismatch", "the mismatch")
    s.screen("first-account", {"greeter": (0, 0)}, ["users -", "name ann", f"dots {len(PASSWORD)} 0"])
    s.type(PASSWORD)
    s.tap("ret")
    s.until("greeter", r"mode=enroll .*busy=1 running=2 elapsed=1", "the waiting state")
    s.until("desktop", r"OK_DESKTOP ready output=%dx%d entries=7 skipped=1 session=1" % mode, "the desktop")
    if d.requests.count("ENROLL_LOGIN") != 1 or "AUTHENTICATE" in d.requests:
        raise AssertionError(f"expected one first login: {d.requests}")
    s.until("desktop", r"frame=1 surface=panel", "the panel")
    s.until("compositor", r"shown=user id=1", "the session on the screen")
    s.until("desktop", r"start=input-method pid=\d+ result=0", "the input method's engine")
    s.screen("desktop-empty", {"background": (0, 0), "panel": (0, 0)}, [])

    # The launcher: open and close with the pointer, choose with keys.
    s.press_panel("menu")
    s.until("desktop", r"frame=1 surface=menu", "the launcher")
    s.move(mode[0] - 200, mode[1] - 100)
    s.screen("launcher", {"panel": (0, 0), "menu": s.popup_at("menu")}, [])
    s.press_panel("menu")
    s.until("desktop", r"close=menu", "the launcher closed by its button")
    s.settle()
    if s.count("desktop", r"open=menu") != 1:
        raise AssertionError("the menu button opened the launcher again")
    s.press_panel("menu")
    s.until("desktop", r"open=menu", "the launcher", 2)
    s.settle()
    s.tap("ret")
    s.until("desktop", r"start=terminal pid=\d+ result=0", "the terminal")
    s.until_tasks(lambda t: len(t) == 1 and t[0][1] == 1, "the terminal in the task list")
    s.settle()
    s.type("echo $OK_SESSION_ID$((40+2))")
    s.tap("ret")
    s.until("desktop", r"OK_TERM row=\d+ text=313432 ", "the terminal's output in the session")
    # Key repeat: a tap acts once although the compositor stands still past the
    # repeat delay before it reads the release; a held key repeats.
    before = s.count("desktop", r"^OK_TERM key=sent$")
    s.send(f"key {ds.EVDEV['x']} 1")
    s.until("desktop", r"^OK_TERM key=sent$", "the key", before + 1)
    s.compositor.send_signal(signal.SIGSTOP)
    s.send(f"key {ds.EVDEV['x']} 0")
    time.sleep(1.5)
    s.compositor.send_signal(signal.SIGCONT)
    s.settle(1.0)
    if s.count("desktop", r"^OK_TERM key=sent$") != before + 1:
        raise AssertionError("a tap repeated while the compositor was late")
    s.send(f"key {ds.EVDEV['x']} 1")
    s.until("desktop", r"^OK_TERM key=sent$", "the held key repeats", before + 5)
    s.send(f"key {ds.EVDEV['x']} 0")
    s.settle()
    s.press_panel("menu")
    s.until("desktop", r"open=menu", "the launcher", 3)
    s.settle()
    s.click(8 + 16 + 112 + 56, 40 + 16 + 40) # the second cell
    s.until("desktop", r"start=files pid=\d+ result=0", "the file manager")
    s.until_tasks(lambda t: [state for _, state in t] == [0, 1], "both windows")
    s.screen("desktop", {"panel": (0, 0)}, [])

    # The task list.
    s.press_panel("task", 1)
    s.until_tasks(lambda t: t[1][1] == 2, "the active window minimised")
    s.press_panel("task", 1)
    s.until_tasks(lambda t: [state for _, state in t] == [0, 1], "the window back")
    s.press_panel("task", 0)
    s.until_tasks(lambda t: [state for _, state in t] == [1, 0], "the other window")
    s.press_panel("close", 1)
    s.until_tasks(lambda t: len(t) == 1, "the closed window gone")
    s.until("desktop", r"exit pid=\d+ id=files status=0", "the file manager's end")

    # A failed launch gets a notice. An ordinary nonzero exit stays quiet.
    s.press_panel("menu")
    s.until("desktop", r"open=menu", "the launcher", 4)
    s.settle()
    s.tap("down")
    s.tap("ret")
    s.until("desktop", r"start=gone pid=\d+ result=2", "the missing program")
    s.until("desktop", r"frame=1 surface=notice", "its notice")
    s.screen("notice", {"panel": (0, 0), "notice": s.popup_at("notice")}, [])
    s.press_panel("menu")
    s.until("desktop", r"open=menu", "the launcher", 5)
    s.settle()
    s.tap("end")
    s.tap("ret")
    s.until("desktop", r"exit pid=\d+ id=fails status=256", "the failing program")
    s.settle()
    if s.count("desktop", r"frame=1 surface=notice") != 1:
        raise AssertionError("an ordinary exit produced a second notice")

    # The input method's slot.
    engine = socket.socket(socket.AF_UNIX)
    engine.settimeout(20)
    engine.connect(str(s.sockets / "user-1/panel.sock"))
    engine.sendall(b"OKPANEL1 IM label=" + "中".encode().hex().encode() + b"\n")
    s.until("desktop", r"surface=panel .* im=e4b8ad ", "the label")
    s.press_panel("im")
    if engine.recv(100) != b"OKPANEL1 TOGGLE\n":
        raise AssertionError("the slot's click did not reach the engine")
    engine.close()
    s.until("desktop", r"im=e4b8ad [\s\S]*surface=panel .* im=- ", "the empty slot")

    # Settings and the network follow their files.
    s.press_panel("menu")
    s.until("desktop", r"open=menu", "the launcher", 6)
    s.settle()
    for name in ("down", "right", "right", "ret"):
        s.tap(name)
    s.until("desktop", r"start=settings pid=\d+ result=0", "Settings")
    s.until_tasks(lambda t: [state for _, state in t] == [0, 1], "Settings")
    s.settle()
    for name in ("tab", "tab", "right"):
        s.tap(name)
    s.until("desktop", r"surface=background .* wallpaper=1$", "the other wallpaper")
    s.net.unlink()
    s.screen("desktop-paper", {"panel": (0, 0)}, [])
    if f"locale = {locale}" not in s.settings.read_text() or "wallpaper = paper" not in s.settings.read_text():
        raise AssertionError(f"Settings saved {s.settings.read_text()!r}")
    s.tap("left")
    s.until("desktop", r"surface=background .* wallpaper=0$", "the first wallpaper", 2)
    s.tap("q", "ctrl")
    s.until_tasks(lambda t: len(t) == 1, "Settings gone")

    # Lock and unlock after changing all three settings independently of login.
    look = s.change_appearance("paper", 1)
    s.press_panel("power")
    s.until("desktop", r"frame=1 surface=power", "the power menu")
    s.screen("power", {"panel": (0, 0), "power": s.popup_at("power")}, [])
    s.tap("ret")
    s.until("desktop", r"request=lock result=ok", "the lock")
    s.until("greeter", rf"mode=lock message=none .* {look} ", "the lock screen")
    s.screen("lock", {"greeter": (0, 0)}, ["users -", "lock ann", "dots 0 0"])
    s.type(WRONG)
    s.tap("ret")
    s.until("greeter", r"mode=lock message=denied", "the refusal")
    if s.count("compositor", r"unlocked id=1"):
        raise AssertionError("a wrong password unlocked the session")
    s.type(PASSWORD)
    s.tap("ret")
    s.until("compositor", r"unlocked id=1", "the unlock")
    s.settle()
    if len(s.tasks()) != 1:
        raise AssertionError(f"the session changed while it was locked: {s.tasks()}")

    # Log out: refused by a bare Enter, then confirmed.
    s.press_panel("power")
    s.until("desktop", r"open=power", "the power menu", 2)
    s.settle()
    s.tap("down")
    s.tap("ret")
    s.until("desktop", r"frame=1 surface=confirm", "the confirmation")
    s.screen("confirm", {"panel": (0, 0), "confirm": s.popup_at("confirm")}, [])
    s.tap("ret")
    s.until("desktop", r"close=confirm", "the cancelled confirmation")
    s.settle()
    if "LOGOUT" in d.requests:
        raise AssertionError("Enter alone confirmed the log out")
    s.press_panel("power")
    s.until("desktop", r"open=power", "the power menu", 3)
    s.settle()
    s.tap("down")
    s.tap("ret")
    s.until("desktop", r"open=confirm", "the confirmation", 2)
    s.settle()
    s.tap("tab")
    s.tap("ret")
    s.until("desktop", r"frame=1 surface=confirm .*windows=-2 ", "the force decision")
    s.tap("right")
    s.tap("ret")
    s.until("desktop", r"OK_DESKTOP exit=0 programs=[012]$", "the end of the session")
    if not d.ended.wait(20) or d.leader.returncode != 0:
        raise AssertionError("the leader did not end with status 0")
    for name in ("terminal", "input-method"):
        pid = int(re.search(rf"start={name} pid=(\d+)", s.text("desktop")).group(1))
        if Path(f"/proc/{pid}").exists():
            raise AssertionError(f"{name} outlived the session")

    # The same greeter logs in again, then shuts down.
    s.until("greeter", rf"mode=login message=none .*users=2 .* {s.login_look} ", "the login screen")
    s.screen("login", {"greeter": (0, 0)}, ["users root,ann", "dots 0 0"])
    s.type(PASSWORD)
    s.tap("ret")
    s.until("desktop", r"OK_DESKTOP ready .* session=2", "the second session")
    s.until("compositor", r"shown=user id=2", "the second session on the screen")
    s.settle()
    d.leader.terminate()
    if not d.ended.wait(20):
        raise AssertionError("the second session did not end")
    s.until("greeter", r"mode=login message=none .*users=2 .*\n(?:.*\n)*.*mode=opening(?:.*\n)*.*mode=login",
            "the login screen again")
    s.settle()
    # Backwards: the list of accounts, the language, the restart and the shutdown button.
    s.tap("tab", "shift")
    s.tap("tab", "shift")
    s.tap("tab", "shift")
    s.tap("ret")
    s.until("greeter", r"confirm=8 busy=0|confirm=7 busy=0", "the question")
    s.tap("tab")
    s.tap("ret")
    s.until("greeter", r"mode=power", "the shutdown")
    if not {"SHUTDOWN", "REBOOT"} & set(d.requests):
        raise AssertionError(f"no power request: {d.requests}")
    d.stop_greeter()
    s.until("greeter", r"OK_GREETER exit=0", "the greeter's end")
    result = s.finish([PASSWORD, WRONG])
    return result | {"requests": d.requests}


def scenario_restarts(work: Path, args, mode: tuple[int, int], locale: str) -> dict:
    s = Session(work, args, mode, locale, {"root": "x", "ann": PASSWORD}, persistent=False, delay=0.2)
    d = s.sessiond
    s.write_entry("stubborn", "/bin/sh " + str(work / "stubborn.sh"), "recovery", 5)
    (work / "stubborn.sh").write_text("trap '' TERM\nwhile :; do sleep 1; done\n")
    # sessiond is not there yet: the greeter waits and says so.
    path = d.path
    hidden = path.with_suffix(".away")
    path.rename(hidden)
    d.start()
    d.start_greeter()
    s.until("greeter", r"mode=starting message=no-service", "the missing service")
    hidden.rename(path)
    s.until("greeter", rf"mode=login message=none .*users=2 .* {s.login_look} ", "the login screen")
    if d.requests.count("USERS") != 1 or "STATE" in d.requests:
        raise AssertionError(f"expected one account snapshot: {d.requests}")
    s.type(PASSWORD)
    s.tap("ret")
    s.until("desktop", r"OK_DESKTOP ready .* session=1", "the desktop")
    s.until("compositor", r"shown=user id=1", "the session on the screen")
    s.settle()
    s.press_panel("menu")
    s.until("desktop", r"open=menu", "the launcher")
    s.settle()
    s.tap("ret")
    s.until("desktop", r"start=stubborn pid=(\d+) result=0", "the program that ignores SIGTERM")
    s.settle()
    # Lock starts another greeter; killing it leaves the session locked.
    look = s.change_appearance("plain", 2)
    s.press_panel("power")
    s.until("desktop", r"open=power", "the power menu")
    s.settle()
    s.tap("ret")
    s.until("greeter", rf"mode=lock message=none .* {look} ", "the lock screen")
    d.greeter.kill()
    d.greeter.wait()
    s.settle()
    s.type(PASSWORD)
    s.tap("ret")
    s.settle()
    if s.count("compositor", r"unlocked id=1") or s.count("compositor", r"shown=user id=1") != 1:
        raise AssertionError("the session showed without its lock screen")
    d.start_greeter(1)
    s.until("greeter", rf"mode=lock message=none .* {look} ", "the lock screen again", 2)
    s.settle()
    s.type(PASSWORD)
    s.tap("ret")
    s.until("compositor", r"unlocked id=1", "the unlock")
    d.ended.clear()
    started = time.monotonic()
    d.leader.terminate()
    if not d.ended.wait(20) or d.leader.returncode != 0:
        raise AssertionError("the leader did not end on SIGTERM")
    stubborn = int(re.search(r"start=stubborn pid=(\d+)", s.text("desktop")).group(1))
    if Path(f"/proc/{stubborn}").exists():
        raise AssertionError("a program that ignores SIGTERM outlived the session")
    took = time.monotonic() - started
    # The fourth greeter: login, two lock screens, login.
    s.until("greeter", rf"OK_GREETER ready(?:(?!OK_GREETER ready)[\s\S])*? mode=login message=none .*users=2 .* {s.login_look} ",
            "the login screen after the session", 2)
    return s.finish([PASSWORD]) | {"stop_seconds": round(took, 2)}


def end_all() -> None:
    """The process groups of a failed scenario: a leader's programs share its group."""
    for process in STARTED:
        if process.poll() is None:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("--desktop", "--compositor", "--fonts", "--output"):
        parser.add_argument(name, type=Path, required=True)
    parser.add_argument("--mode", action="append")
    parser.add_argument("--locale", action="append", choices=("zh", "en"))
    parser.add_argument("--shots", type=Path)
    parser.add_argument("--seeds", type=int, default=repaint_programs.SEEDS, help="of tests/desktop/repaint_programs.py")
    args = parser.parse_args()
    for name in ("desktop", "compositor", "fonts", "output"):
        setattr(args, name, getattr(args, name).resolve())
    args.output.mkdir(parents=True)
    if args.shots:
        args.shots.mkdir(parents=True, exist_ok=True)
        args.shots = args.shots.resolve()
    scratch = args.output / "scratch"
    scratch.mkdir()
    subprocess.run([str(args.desktop / "stage/bin/desktop_client_tests"), str(args.fonts)], check=True, cwd=scratch)
    unit = subprocess.run([str(args.desktop / "stage/bin/shell_tests"), str(args.fonts),
                           str(ROOT / "apps/gui/names/names.tsv"), str(ROOT / "apps/gui/entries"), str(scratch)],
                          capture_output=True, text=True)
    print(unit.stdout.strip() + unit.stderr[-2000:])
    if unit.returncode:
        return 1
    results: dict = {"scope": "model", "unit": unit.stdout.strip()}
    results["repaint"] = repaint_programs.compare(args.desktop, args.fonts, args.output / "repaint", repaint_programs.SHELL,
                                                  args.seeds)
    for mode in args.mode or ["1024x768", "1280x800"]:
        for locale in args.locale or ["zh", "en"]:
            size = tuple(map(int, mode.split("x")))
            for name, scenario in (("session", scenario_session), ("restarts", scenario_restarts)):
                label = f"{name}-{mode}-{locale}"
                try:
                    results[label] = scenario(args.output / label, args, size, locale)
                finally:
                    end_all()
                print(f"{label}: pass {json.dumps(results[label])}", flush=True)
    (args.output / "result.json").write_text(json.dumps(results, indent=2) + "\n")
    print("PASS scope=model")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
