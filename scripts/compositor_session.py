#!/usr/bin/env python3
"""The compositor's session mode, step by step (docs/plans/DESKTOP_CONTRACT.md).

One scenario for two harnesses: tests/compositor/hosted_session.py plays
sessiond on the host against the in-memory seat (scope=model), and
scripts/test_compositor_session.py drives a QEMU guest through
`wlshell --driver` (scope=hardware, emulated devices). A Peer gives the
scenario OKCOMP1, clients (apps/wlshell) of chosen uids, input and images.
"""
from __future__ import annotations

import re
import time

# Flat colours of the test surfaces; none is a colour of the theme.
LOCK, WALL, PANEL, ONE, TWO, MENU, OTHER = (0x102030, 0x305070, 0x704020, 0x20a040, 0xa020c0, 0xc0c020, 0x20c0c0)
KEY_A, KEY_B, KEY_C = 30, 48, 46
BTN_LEFT = 272
TITLE, BORDER = 32, 2
PANEL_HEIGHT = 48
ALL_EDGES = 15
LAYER = {"background": 0, "panel": 1, "overlay": 2, "lock": 3}


def rgb(value: int) -> tuple[int, int, int]:
    return (value >> 16) & 255, (value >> 8) & 255, value & 255


class Peer:
    """What the scenario needs from a harness. `text()` is everything the
    compositor, the clients and the driver printed so far."""

    greeter_uid = user_uid = 0
    other_uid = 1          # a uid that no session of the scenario has
    other_session_uid = 0  # the second session's
    mode = (640, 480)
    background = 0x161a24  # theme.h OK_THEME_INK
    idle_period = 2        # the compositor's --idle-period

    def __init__(self):
        self.since = 0

    # The harness's part.
    def text(self) -> str: raise NotImplementedError
    def pump(self) -> None: raise NotImplementedError
    def ctl_send(self, request: str) -> None: raise NotImplementedError
    def connect(self) -> None: raise NotImplementedError
    def drop(self) -> None: raise NotImplementedError
    def start_client(self, name: str, uid: int, display: str) -> None: raise NotImplementedError
    def to_client(self, name: str, line: str) -> None: raise NotImplementedError
    def key(self, code: int, down: bool) -> None: raise NotImplementedError
    def rel(self, dx: int, dy: int) -> None: raise NotImplementedError
    def button(self, down: bool) -> None: raise NotImplementedError
    def pixel(self, x: int, y: int) -> tuple[int, int, int]: raise NotImplementedError

    # Common.
    def act(self) -> None:
        """From here on `wait` and `absent` look at new output only."""
        self.pump()
        self.since = len(self.text())

    def wait(self, pattern: str, what: str = "", timeout: float = 30.0) -> re.Match:
        deadline = time.monotonic() + timeout
        while True:
            match = re.compile(pattern).search(self.text(), self.since)
            if match:
                return match
            if time.monotonic() > deadline:
                raise AssertionError(f"timeout: {what or pattern}\n--- output since the last action\n"
                                     f"{self.text()[self.since:][-3000:]}")
            self.pump()

    def absent(self, pattern: str, what: str) -> None:
        self.pump()
        match = re.compile(pattern).search(self.text(), self.since)
        if match:
            raise AssertionError(f"{what}: {match.group(0)!r}")

    def ctl(self, request: str, reply: str = "OKCOMP1 OK", timeout: float = 30.0) -> re.Match:
        self.act()
        self.ctl_send(request)
        return self.wait(rf"reply={reply}\n", f"{request} -> {reply}", timeout)

    def client(self, name: str, uid: int, display: str) -> None:
        self.act()
        self.start_client(name, uid, display)
        self.wait(rf"OK_WLSHELL name={name} ready\n", f"client {name}")

    def tell(self, name: str, line: str) -> None:
        self.act()
        self.to_client(name, line)

    def tap(self, code: int) -> None:
        self.key(code, True)
        self.key(code, False)

    def pixels(self, points: dict[tuple[int, int], int], what: str, timeout: float = 10.0) -> None:
        """The screen shows these colours, now or in a frame about to be presented."""
        deadline = time.monotonic() + timeout
        while True:
            found = {point: self.pixel(*point) for point in points}
            if all(found[point] == rgb(colour) for point, colour in points.items()):
                return
            if time.monotonic() > deadline:
                raise AssertionError(f"{what}: {found}, expected { {p: rgb(c) for p, c in points.items()} }")
            self.pump()


def layer(peer: Peer, name: str, key: str, where: str, anchor: int, size: tuple[int, int], zone: int, keyboard: int,
          colour: int) -> re.Match:
    peer.tell(name, f"layer {key} {LAYER[where]} {anchor} {size[0]} {size[1]} {zone} {keyboard} 0x{colour:06x}")
    peer.wait(rf"OK_WLSHELL name={name} presented key={key}\n", f"{key} shown")
    return re.compile(rf"layer=mapped surface=(\d+) layer={where} x=(-?\d+) y=(-?\d+) width=(\d+) height=(\d+)").search(
        peer.text(), peer.since)


def window(peer: Peer, name: str, key: str, size: tuple[int, int], colour: int) -> tuple[int, int, int, int]:
    peer.tell(name, f"window {key} {size[0]} {size[1]} 0x{colour:06x}")
    found = peer.wait(rf"toplevel=mapped surface=\d+ title={key} app_id={name} x=(-?\d+) y=(-?\d+) width=(\d+) "
                      rf"height=(\d+) decoration=server\n", f"window {key}")
    peer.wait(rf"OK_WLSHELL name={name} focus key={key}\n", f"{key} focused")
    return tuple(int(value) for value in found.groups())


def refused(peer: Peer, name: str, uid: int, display: str, command: str, code: int) -> None:
    peer.client(name, uid, display)
    peer.tell(name, command)
    peer.wait(rf"OK_WLSHELL name={name} error interface=ok_\w+ code={code}\n", f"{command!r} refused")


def move_pointer(peer: Peer, x: int, y: int) -> None:
    """To absolute coordinates: into the top-left corner first, wherever it was."""
    peer.rel(-4 * peer.mode[0], -4 * peer.mode[1])
    peer.rel(x, y)


def run_scenario(peer: Peer) -> dict:
    width, height = peer.mode
    centre = (width // 2 - 8, height // 2 - 8)  # beside the pointer, which starts at the centre
    checks = []

    def passed(name: str) -> None:
        checks.append(name)

    # The control protocol: state, refusals, order.
    peer.ctl("STATUS", "OKCOMP1 STATUS active=0 locked=0 greeter=0 sessions=0 ready=0")
    for request in ("HELLO", "GREETER", "GREETER uid=", "GREETER uid=4294967295", "GREETER uid=07", "GREETER uid=1 x",
                    "START id=0 uid=1", "START id=1", "START uid=1 id=1", "LOCK id=01", "LOCK", "STATUS ", "status"):
        peer.ctl(request, "OKCOMP1 ERROR code=invalid")
    for request in ("LOCK id=9", "UNLOCK id=9", "END id=9"):
        peer.ctl(request, "OKCOMP1 ERROR code=unknown")
    passed("control-refusals")

    # The greeter: its lock layer over nothing, and nothing but that layer.
    greeter = peer.ctl(f"GREETER uid={peer.greeter_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
    peer.ctl(f"GREETER uid={peer.greeter_uid}", re.escape(f"OKCOMP1 OK display={greeter}"))
    peer.ctl(f"GREETER uid={peer.greeter_uid + 1}", "OKCOMP1 ERROR code=exists")
    peer.client("greeter", peer.greeter_uid, greeter)
    layer(peer, "greeter", "lock", "lock", ALL_EDGES, (0, 0), 0, 2, LOCK)
    peer.pixels({centre: LOCK, (0, 0): LOCK, (width - 1, height - 1): LOCK}, "the greeter's screen")
    peer.act()
    peer.tap(KEY_A)
    peer.wait(rf"name=greeter key key=lock code={KEY_A} state=0\n", "a key at the greeter")
    peer.absent(rf"input=key code={KEY_A}", "a key typed into the greeter in the trace")
    for index, command in enumerate(("layer x 1 1 0 20 0 0 0xffffff", "layer x 0 15 0 0 0 0 0xffffff",
                                     "layer x 2 15 0 0 0 0 0xffffff", "list")):
        refused(peer, f"bad{index}", peer.greeter_uid, greeter, command, 0)
    passed("greeter-lock-layer-only")

    # A session: shown only when it has something to show.
    display = peer.ctl(f"START id=1 uid={peer.user_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
    peer.ctl(f"START id=1 uid={peer.user_uid}", "OKCOMP1 ERROR code=exists")
    if display == greeter or not display.endswith("/session-1"):
        raise AssertionError(f"session display {display}")
    peer.ctl("STATUS", "OKCOMP1 STATUS active=1 locked=0 greeter=1 sessions=1 ready=0")
    # A peer of another uid is closed at accept, in both directions.
    if peer.user_uid != peer.greeter_uid:
        for name, uid, path in (("spy1", peer.user_uid, greeter), ("spy2", peer.greeter_uid, display),
                                ("spy3", peer.other_uid, display), ("spy4", 0, display)):
            peer.act()
            peer.start_client(name, uid, path)
            peer.wait(rf"OK_WLSHELL name={name} (?:disconnected|error)", f"{name} refused")
            peer.wait(rf"client=refused session=\w+ id=\d uid={uid} ", f"{name} refused by its uid")
    else:
        foreign = peer.ctl(f"START id=7 uid={peer.other_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
        peer.act()
        peer.start_client("spy1", peer.user_uid, foreign)
        peer.wait(r"OK_WLSHELL name=spy1 (?:disconnected|error)", "the wrong uid refused")
        peer.wait(rf"client=refused session=user id=7 uid={peer.user_uid} expected={peer.other_uid}\n",
                  "the wrong uid's record")
        peer.ctl("END id=7")
        peer.ctl("UNLOCK id=1")
    peer.pixels({centre: LOCK}, "the greeter until the session maps")
    passed("peer-credentials")
    peer.client("desk", peer.user_uid, display)
    layer(peer, "desk", "wall", "background", ALL_EDGES, (0, 0), 0, 0, WALL)
    peer.wait(r"reply=OKCOMP1 EVENT ready id=1\n", "EVENT ready")
    peer.wait(r"shown=user id=1\n", "the session shown")
    panel = layer(peer, "desk", "panel", "panel", 2 | 4 | 8, (0, PANEL_HEIGHT), PANEL_HEIGHT, 0, PANEL)
    if [int(value) for value in panel.groups()[1:]] != [0, height - PANEL_HEIGHT, width, PANEL_HEIGHT]:
        raise AssertionError(f"the panel is at {panel.group(0)}")
    peer.pixels({(4, 4): WALL, (4, height - 4): PANEL}, "wallpaper and panel")
    refused(peer, "bad5", peer.user_uid, display, "layer x 3 15 0 0 0 2 0xffffff", 0)
    refused(peer, "bad6", peer.user_uid, display, "layer x 9 15 0 0 0 0 0xffffff", 2)
    refused(peer, "bad7", peer.user_uid, display, "layer x 1 1 0 20 0 0 0xffffff", 2)
    refused(peer, "bad8", peer.user_uid, display, "layer x 1 15 0 0 20 0 0xffffff", 2)
    passed("layers")

    # Toplevels, the task list, the exclusive zone.
    usable = (width, height - PANEL_HEIGHT)
    peer.tell("desk", "list")
    peer.wait(r"name=desk done\n", "the empty list")
    peer.client("app", peer.user_uid, display)
    one = window(peer, "app", "one", (200, 120), ONE)
    if one != ((usable[0] - 200) // 2, (usable[1] - 120) // 2, 200, 120):
        raise AssertionError(f"window one is at {one}, usable {usable}")
    peer.wait(r"name=desk toplevel id=1 state=1 app_id=app title=one\n", "one in the task list")
    two = window(peer, "app", "two", (200, 120), TWO)
    if two[:2] == one[:2]:
        raise AssertionError("window two hides window one")
    peer.wait(r"name=desk toplevel id=2 state=1 app_id=app title=two\n", "two in the task list")
    peer.wait(r"name=desk toplevel id=1 state=0 ", "one inactive in the task list")
    at_one, at_two = (one[0] + 5, one[1] + 5), (two[0] + 195, two[1] + 115)
    peer.pixels({at_one: ONE, at_two: TWO}, "both windows")
    peer.act()
    peer.tap(KEY_A)
    peer.wait(rf"name=app key key=two code={KEY_A} state=0\n", "a key at the active window")
    peer.tell("desk", "hide 2")
    peer.wait(r"name=desk toplevel id=2 state=2 ", "two minimized in the list")
    peer.wait(r"name=app focus key=one\n", "one focused")
    peer.pixels({at_two: WALL, at_one: ONE}, "two minimized")
    peer.tell("desk", "activate 2")
    peer.wait(r"name=desk toplevel id=2 state=1 ", "two active again")
    peer.pixels({at_two: TWO}, "two restored")
    peer.tell("app", "maximize one")
    peer.wait(rf"configured key=one width={usable[0] - 2 * BORDER} height={usable[1] - TITLE - BORDER} state=0x\w+\n",
              "one's maximized size")
    peer.tell("desk", "activate 1")
    corner = (width - BORDER - 1, usable[1] - BORDER - 1)
    peer.pixels({(BORDER, TITLE): ONE, corner: ONE, (4, height - 4): PANEL}, "one maximized")
    peer.tell("app", "unmaximize one")
    peer.wait(r"configured key=one width=200 height=120 state=0x\w+\n", "one's size restored")
    peer.pixels({at_one: ONE, corner: WALL}, "one restored")
    peer.tell("desk", "close 2")
    peer.wait(r"name=app close key=two\n", "two asked to close")
    peer.wait(r"name=desk removed id=2\n", "two gone from the list")
    # An unmapped window leaves the list and comes back as a new entry.
    peer.tell("app", "unmap one")
    peer.wait(r"name=desk removed id=1\n", "one gone from the list")
    peer.pixels({at_one: WALL}, "one unmapped")
    peer.tell("app", "map one")
    peer.wait(r"name=desk toplevel id=3 state=1 app_id=app title=one\n", "one in the list again")
    peer.pixels({at_one: ONE}, "one mapped again")
    passed("task-list")

    # An overlay: the keyboard while it is mapped, dismissed by a click elsewhere.
    layer(peer, "desk", "menu", "overlay", 2 | 4, (160, 120), 0, 2, MENU)
    peer.wait(r"name=desk focus key=menu\n", "the overlay focused")
    peer.act()
    move_pointer(peer, one[0] + 20, one[1] + 20)
    peer.button(True)
    peer.button(False)
    peer.wait(r"name=desk dismissed key=menu\n", "the overlay dismissed")
    peer.wait(rf"name=app button key=one code={BTN_LEFT} state=0\n", "the click passed on")
    peer.tell("desk", "unmap menu")
    peer.wait(r"name=app focus key=one\n", "the focus back at the window")
    peer.tell("desk", "map menu")
    peer.wait(r"name=desk presented key=menu\n", "the overlay again")
    peer.tell("desk", "unmap menu")
    peer.wait(r"name=app focus key=one\n", "the focus back again")
    passed("overlay")

    # The lock.
    peer.act()
    peer.key(KEY_B, True)
    peer.wait(rf"name=app key key=one code={KEY_B} state=1\n", "a key held at the session")
    peer.ctl("LOCK id=1")
    lock_record = peer.wait(r"lock=answered id=1 after=(\w+) frame=(\d+)\n", "the lock's record")
    peer.pixels({centre: LOCK, (4, 4): LOCK, (4, height - 4): LOCK, at_one: LOCK}, "locked", timeout=1.0)
    peer.wait(r"name=greeter focus key=lock\n", "the greeter focused")
    peer.act()
    peer.key(KEY_B, False)
    peer.tap(KEY_C)
    peer.wait(rf"name=greeter key key=lock code={KEY_C} state=0\n", "keys at the greeter")
    peer.absent(rf"name=greeter key key=lock code={KEY_B}", "a release without its press")
    peer.absent(r"name=(?:app|desk) (?:key|button)", "input at a locked session")
    peer.ctl("LOCK id=1")
    peer.tell("app", f"window late 100 80 0x{OTHER:06x}")
    peer.wait(r"toplevel=mapped surface=\d+ title=late ", "a window of the locked session")
    peer.button(True)
    peer.button(False)
    peer.wait(rf"name=greeter button key=lock code={BTN_LEFT} state=0\n", "a click at the greeter")
    peer.absent(r"name=app (?:key|button|focus|presented)", "the locked session's window")
    peer.pixels({centre: LOCK}, "still locked", timeout=1.0)
    passed("lock")
    # A lost control connection, then a lost greeter, change nothing about it.
    peer.act()
    peer.drop()
    peer.wait(r"control=disconnected reason=eof\n", "the lost connection")
    peer.pixels({centre: LOCK, at_one: LOCK}, "locked without sessiond", timeout=1.0)
    peer.act()
    peer.connect()
    peer.wait(r"control=connected pid=\d+\n", "sessiond back")
    peer.ctl("STATUS", "OKCOMP1 STATUS active=1 locked=1 greeter=1 sessions=1 ready=1")
    peer.tell("greeter", "exit")
    peer.wait(r"layer=unmapped", "the greeter's end")
    time.sleep(0.3)
    if peer.pixel(*centre) in map(rgb, (ONE, WALL, PANEL, OTHER)):
        raise AssertionError("session pixels without a greeter")
    peer.client("greeter2", peer.greeter_uid, greeter)
    layer(peer, "greeter2", "lock", "lock", ALL_EDGES, (0, 0), 0, 2, LOCK)
    peer.pixels({centre: LOCK, at_one: LOCK}, "the new greeter")
    passed("lock-survives")
    peer.ctl("UNLOCK id=1")
    peer.wait(r"name=app focus key=late\n", "the session's focus after the unlock")
    peer.pixels({centre: OTHER, at_one: ONE, (4, 4): WALL}, "unlocked")
    peer.act()
    peer.tap(KEY_A)
    peer.wait(rf"name=app key key=late code={KEY_A} state=0\n", "a key after the unlock")
    peer.absent(r"name=greeter2 key", "a key at the hidden greeter")
    passed("unlock")

    # A second session: nothing of the first reaches it.
    other = peer.ctl(f"START id=2 uid={peer.other_session_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
    peer.client("guest", peer.other_session_uid, other)
    window(peer, "guest", "solo", (160, 100), OTHER)
    peer.tell("guest", "list")
    peer.wait(r"name=guest done\n", "the second session's list")
    listed = re.findall(r"name=guest toplevel id=(\d+) state=\d+ app_id=(\S+)", peer.text()[peer.since:])
    if listed != [("1", "guest")]:
        raise AssertionError(f"the second session's task list: {listed}")
    peer.pixels({(4, 4): peer.background, (4, height - 4): peer.background}, "only the second session")
    peer.ctl("STATUS", "OKCOMP1 STATUS active=2 locked=0 greeter=1 sessions=2 ready=1")
    peer.tell("guest", "stubborn solo")
    began = time.monotonic()
    peer.act()
    peer.ctl_send("END id=2")
    peer.wait(r"name=guest close key=solo\n", "the close request at the end of the session")
    peer.wait(r"reply=OKCOMP1 OK\n", "the end of the session")
    grace = time.monotonic() - began
    if not 4.5 <= grace <= 20:
        raise AssertionError(f"END took {grace:.1f} s with a window that stays")
    peer.wait(r"name=guest disconnected\n", "its client gone")
    peer.pixels({centre: LOCK}, "the greeter after the session")
    peer.ctl("UNLOCK id=1")
    peer.pixels({centre: OTHER, (4, 4): WALL}, "the first session again")
    passed("sessions-apart")

    # Idle time, then the orderly end.
    peer.act()
    first = int(peer.wait(r"reply=OKCOMP1 EVENT idle seconds=(\d+)\n", "EVENT idle", 60).group(1))
    peer.wait(rf"reply=OKCOMP1 EVENT idle seconds={first + peer.idle_period}\n", "the next EVENT idle", 60)
    peer.act()
    peer.tap(KEY_A)
    peer.wait(rf"reply=OKCOMP1 EVENT idle seconds={peer.idle_period}\n", "idle time after a key", 60)
    passed("idle")
    began = time.monotonic()
    peer.ctl("END id=1")
    if time.monotonic() - began > 4:
        raise AssertionError("END waited although every window closed")
    peer.ctl("STATUS", "OKCOMP1 STATUS active=0 locked=0 greeter=1 sessions=0 ready=0")
    peer.pixels({centre: LOCK}, "the greeter at the end")
    passed("end")
    return {"checks": checks, "lock": {"after": lock_record.group(1), "frame": int(lock_record.group(2))},
            "end_grace_seconds": round(grace, 1)}
