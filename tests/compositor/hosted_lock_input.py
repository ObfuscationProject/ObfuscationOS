"""A locked session and the input method (scope=model; the compositor of
hosted_session.py, the raw clients of text_client.c).

The session's engine holds the keyboard grab with an active text input and a
composition when the session locks. While it is locked the password is typed
at the greeter, and the session's clients try everything they can send. No
key, modifier, preedit or commit may reach the session, nothing of theirs the
greeter, and after the unlock the grab works again with no key or modifier
left down."""
from __future__ import annotations

from pathlib import Path
import re

from hosted_session import Hosted, expect

from compositor_session import ALL_EDGES, LOCK, layer

SHIFT, ENTER, KEY_Q, KEY_A, KEY_S, KEY_D, KEY_Z = 42, 28, 16, 30, 31, 32, 44
PASSWORD = (KEY_Q, KEY_D, 2, 3)  # the second with Shift


def reports(peer: Hosted, name: str) -> list[str]:
    """What the client reported since the last action."""
    return re.findall(rf"^OK_TEXT {name} (.*)$", peer.text()[peer.since:], re.M)


def greeter_keys(peer: Hosted) -> list[tuple[int, int]]:
    return [(int(code), int(state)) for code, state in
            re.findall(r"^OK_WLSHELL name=greeter key key=lock code=(\d+) state=(\d)", peer.text()[peer.since:], re.M)]


def scenario_lock_input(work: Path, bin_dir: Path, xkb_root: Path) -> dict:
    peer = Hosted(work, bin_dir, xkb_root)

    def said(name: str, *wanted: str) -> None:
        for line in wanted:
            peer.wait(rf"(?m)^OK_TEXT {name} {re.escape(line)}$", f"{name}: {line}")

    def typed_at_greeter(marker: int) -> list[tuple[int, int]]:
        """A last key to the greeter, after which all earlier events arrived."""
        peer.tap(marker)
        peer.wait(rf"name=greeter key key=lock code={marker} state=0\n", "the greeter's last key")
        return greeter_keys(peer)

    try:
        greeter = peer.ctl(f"GREETER uid={peer.greeter_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
        peer.client("greeter", peer.greeter_uid, greeter)
        layer(peer, "greeter", "lock", "lock", ALL_EDGES, (0, 0), 0, 2, LOCK)
        display = peer.ctl(f"START id=1 uid={peer.user_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
        peer.act()
        peer.spawn("app", [str(bin_dir / "text_client"), "app", "300", "200"], display)
        said("app", "ready", "focus=1", "ti-enter")
        peer.spawn("im", [str(bin_dir / "text_client"), "im", "engine"], display)
        said("im", "ready")
        for line in ("grab", "keyboard", "keymap"):
            peer.to_client("im", line)
        said("im", "grab-keymap=ok")
        peer.to_client("app", "enable 0 0 5 5 1 16 0 0 -")
        said("im", "activate", "imdone=1", "grab-mods=0")
        # A composition with its window, and two keys down in the grab.
        for line in ("edit 0 0 2 2 - ni", "popup 60 40"):
            peer.to_client("im", line)
        said("app", "preedit=ni begin=2 end=2")
        peer.wait(r"input_popup=mapped")
        peer.key(SHIFT, True)
        peer.key(KEY_A, True)
        said("im", f"grab-key={SHIFT} state=1", "grab-mods=1", f"grab-key={KEY_A} state=1")

        peer.ctl("LOCK id=1")
        said("im", "deactivate")
        said("app", "ti-leave", "focus=0")
        peer.wait(r"input_popup=unmapped")
        peer.act()
        peer.key(KEY_A, False)
        peer.key(SHIFT, False)
        peer.tap(PASSWORD[0])
        peer.key(SHIFT, True)
        peer.tap(PASSWORD[1])
        # With the password's Shift down: a new grab, edits, keys, modifiers, a
        # window, a text input enabled again. The stale edit is the last word.
        peer.to_client("app", "enable 0 0 5 5 1 16 0 0 spy")
        for line in ("ungrab", "grab", f"key {KEY_S} 1", f"key {KEY_S} 0", f"key {KEY_Z} 1", "mods 4", "popup 80 50",
                     "edit 0 0 0 0 leaked -"):
            peer.to_client("im", line)
        said("im", "grab-keymap=ok")
        peer.wait(r"input_method=stale serial=2\n", "the edit of a locked session dropped")
        for code in PASSWORD[2:]:
            peer.tap(code)
        peer.key(SHIFT, False)
        password = [(code, state) for code in PASSWORD[:1] for state in (1, 0)] + [(SHIFT, 1)] + \
                   [(code, state) for code in PASSWORD[1:] for state in (1, 0)] + [(SHIFT, 0)]
        expect(typed_at_greeter(KEY_Z), password + [(KEY_Z, 1), (KEY_Z, 0)], "the greeter's keys")
        expect(reports(peer, "im"), ["grab-keymap=ok"], "the engine while the session is locked")
        expect(reports(peer, "app"), [], "the application while the session is locked")
        peer.absent(r"input_popup=mapped|text_input=active", "the session's input while it is locked")
        peer.absent(r"input=key code=\d", "a key of the password in the trace")

        # Unlocked with keys of the lock screen down, one of them a key the
        # grab had when the session locked: their releases are nobody's.
        for code in (KEY_A, ENTER, SHIFT):
            peer.key(code, True)
        peer.wait(rf"name=greeter key key=lock code={ENTER} state=1\n", "Enter at the greeter")
        peer.act()
        peer.ctl_send("UNLOCK id=1")
        said("app", "focus=1", "mods=1", "ti-enter")
        peer.to_client("app", "enable 0 0 5 5 1 16 0 0 -")
        said("im", "activate", "grab-mods=1")   # Shift is down, and will be released
        for code in (KEY_A, ENTER, SHIFT):
            peer.key(code, False)
        said("im", "grab-mods=0")
        peer.tap(KEY_D)
        said("im", f"grab-key={KEY_D} state=1", f"grab-key={KEY_D} state=0")
        expect([line for line in reports(peer, "im") if line.startswith("grab-")],
               ["grab-mods=1", "grab-mods=0", f"grab-key={KEY_D} state=1", f"grab-key={KEY_D} state=0"],
               "the grab after the unlock")
        for line in (f"key {KEY_S} 1", f"key {KEY_S} 0", "edit 0 0 0 0 back -"):
            peer.to_client("im", line)
        said("app", f"key={KEY_S} state=1", f"key={KEY_S} state=0", "commit=back")
        expect([line for line in reports(peer, "app") if line.startswith(("key=", "commit="))],
               [f"key={KEY_S} state=1", f"key={KEY_S} state=0", "commit=back"], "the application after the unlock")
        expect(greeter_keys(peer), [], "the hidden greeter's keys")
        expect(peer.finish(), 0, "exit after SIGTERM")
        return {"password_keys": len(PASSWORD), "grab": "pass"}
    except BaseException:
        if peer.process.poll() is None:
            peer.close()
        raise
