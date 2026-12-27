#!/usr/bin/env python3
"""Guest gate: a locked session and the input method (scope=hardware).

  test_input_method_lock.py --arch ARCH --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img
                            --package DIR --out NEW_DIR [--native-profile] [--timeout S]

The desktop image, with seatd as a service and two test programs of the
compositor build installed offline (--package is its `stage` directory):
`wlshell --driver` plays sessiond and, as the greeter, reports every key it
gets; `text_client` is a hostile engine. The compositor runs in its session
mode as user 71 on seatd's lease; every key is a QMP key event.

1. wlime (--trace) and wledit in the session, Chinese, a composition with its
   candidate window, two keys held down; LOCK; the password typed at the
   greeter with Shift. wlime and wledit report no key, preedit or commit, the
   greeter exactly the password. Unlocked with Enter and Shift still down:
   their releases reach nobody, a Shift held for a while toggles the mode,
   and a character is composed and committed.
2. text_client in wlime's place asks for a new grab and sends keys,
   modifiers, an edit and a window while the session is locked and the
   greeter's Shift is down: no effect on either side. After the unlock its
   edit and its keys reach the editor again.

The saved document is read from the disk image afterwards.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

import desktop_session as ds
from compositor_session import ALL_EDGES, LOCK, layer
from test_compositor import guest_command
from test_compositor_session import Guest

DOCUMENT = "/root/lock.txt"
SERVICES = ("OK_SERVICE_MANIFEST 2\n"
            "service seatd notify /bin/seatd - 0 0\n"
            "service rundir notify /bin/wlshell - 0 0\n"
            "service console simple /bin/oksh - 0 0\n")
ENVIRONMENT = "export WAYLAND_DISPLAY=$1 XDG_RUNTIME_DIR=/run HOME=/root\n"
SCRIPTS = {
    "/bin/gate-editor": ENVIRONMENT + f"/bin/wlime --trace --learned - &\necho $! > /tmp/wlime.pid\n"
                                      f"exec /bin/wledit {DOCUMENT}\n",
    "/bin/gate-hostile": ENVIRONMENT + """/bin/text_client --end $(cat /tmp/wlime.pid)
sleep 2
{
echo grab; echo keyboard; echo keymap
while [ ! -e /tmp/locked ]; do sleep 1; done
echo ungrab; echo grab; echo 'key 31 1'; echo 'key 31 0'; echo 'key 44 1'; echo 'mods 4'; echo 'popup 80 50'
echo 'edit 0 0 0 0 leaked -'
while [ ! -e /tmp/again ]; do sleep 1; done
echo 'edit 0 0 0 0 back -'; echo 'key 45 1'; echo 'key 45 0'
echo 'mods 4'; echo 'key 31 1'; echo 'key 31 0'; echo 'mods 0'
while :; do sleep 60; done
} | /bin/text_client im engine
""",
}
CODES = {"q": 16, "d": 32, "2": 3, "z": 44, "shift": 42, "ret": 28}
# What a session's client would report of keys and text.
SESSION = r"OK_IME ev=\d+ [^\n]*|OK_IME mode=[^\n]*|OK_EDIT ev=\d+ [^\n]*|OK_TEXT im [^\n]*"
SHOWN = r"input_popup=(?:mapped|placed)|text_input=active|input_method=edit|input=key code=\d"


def install(disk: Path, package: Path, directory: Path) -> None:
    files = [(package / "bin" / name, f"/bin/{name}", 0o755) for name in ("wlshell", "text_client")]
    for target, text in {"/etc/services.conf": SERVICES, **SCRIPTS}.items():
        source = directory / Path(target).name
        source.write_text(text)
        files.append((source, target, 0o644))
    commands = ["rm /etc/services.conf"]
    for source, target, mode in files:
        commands += [f"write {source} {target}", f"sif {target} uid 0", f"sif {target} gid 0",
                     f"sif {target} mode 0100{mode:o}"]
    script = directory / "debugfs.cmd"
    script.write_text("\n".join(commands) + "\n")
    subprocess.run(["debugfs", "-w", "-f", str(script), str(disk)], check=True, capture_output=True)
    for source, target, _ in files:
        data = subprocess.run(["debugfs", "-R", f"cat {target}", str(disk)], check=True, capture_output=True).stdout
        if data != source.read_bytes():
            raise RuntimeError(f"debugfs did not install {target} (is the image full?)")
    if subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True).returncode:
        raise RuntimeError("the edited image is not clean")


def greeter_keys(peer: Guest) -> list[tuple[int, int]]:
    return [(int(code), int(state)) for code, state in
            re.findall(r"^OK_WLSHELL name=greeter key key=lock code=(\d+) state=(\d)", peer.text()[peer.since:], re.M)]


def session_reports(peer: Guest) -> list[str]:
    return re.findall(rf"^(?:{SESSION})$", peer.text()[peer.since:], re.M)


def press(peer: Guest, *keys: tuple[str, bool]) -> None:
    """At the greeter, which confirms each key."""
    for name, down in keys:
        before = len(greeter_keys(peer))
        peer.key(name, down)
        deadline = time.monotonic() + 30
        while len(greeter_keys(peer)) == before:
            if time.monotonic() > deadline:
                raise AssertionError(f"the greeter did not get {name}")
            peer.pump()


def quiet(peer: Guest, seconds: float) -> None:
    """Until nothing was printed for so long."""
    size, stamp = len(peer.serial), time.monotonic()
    while time.monotonic() - stamp < seconds:
        peer.pump()
        if len(peer.serial) != size:
            size, stamp = len(peer.serial), time.monotonic()


def tap(peer: Guest, name: str, pattern: str) -> None:
    peer.act()
    peer.key(name, True)
    peer.key(name, False)
    peer.wait(pattern, f"key {name}")


def check_locked(peer: Guest, wanted_keys: list[tuple[str, bool]], reports: list[str]) -> None:
    time.sleep(2)  # a held key would repeat, a late event arrive
    peer.pump()
    keys = [(CODES[name], int(down)) for name, down in wanted_keys]
    if greeter_keys(peer) != keys:
        raise AssertionError(f"the greeter got {greeter_keys(peer)}, expected {keys}")
    if session_reports(peer) != reports:
        raise AssertionError(f"the locked session reported {session_reports(peer)}, expected {reports}")
    peer.absent(SHOWN, "input for the locked session")


def begin(peer: Guest) -> str:
    peer.wait(r"oksh> ", "the console", 240)
    peer.act()
    peer.line("/bin/wlshell --driver")
    peer.wait(r"OK_DRIVER up\n", "the driver")
    peer.act()
    peer.line("start /bin/compositor --trace --idle-period 600")
    peer.wait(r"OK_DRIVER ready=1\n", "the compositor", 120)
    peer.mode = tuple(map(int, peer.wait(r"OK_COMPOSITOR ready control=\S+ output=\S+ mode=(\d+)x(\d+)").groups()))
    peer.wait(r"OK_COMPOSITOR seat=enabled grant=\d+ generation=\d+\n", "its seat", 60)
    peer.connect()
    greeter = peer.ctl(f"GREETER uid={peer.greeter_uid}", r"OKCOMP1 OK display=(\S+)").group(1)
    peer.client("greeter", peer.greeter_uid, greeter)
    layer(peer, "greeter", "lock", "lock", ALL_EDGES, (0, 0), 0, 2, LOCK)
    return peer.ctl("START id=1 uid=0", r"OKCOMP1 OK display=(\S+)").group(1)


def engine(peer: Guest, display: str) -> dict:
    """wlime with a composition when the session locks."""
    peer.act()
    peer.line(f"run /bin/sh /bin/gate-editor {display}")
    peer.wait(r"OK_COMPOSITOR shown=user id=1\n", "the session", 120)
    peer.wait(r"OK_COMPOSITOR input_method=grab\n", "wlime's grab", 60)
    peer.wait(r"OK_COMPOSITOR text_input=active ", "the editor's text input", 60)
    quiet(peer, 1.5)
    peer.act()
    for name, down in (("ctrl", True), ("spc", True), ("spc", False), ("ctrl", False)):
        peer.key(name, down)
    peer.wait(r"OK_IME mode=chinese\n", "Chinese")
    tap(peer, "n", r"OK_COMPOSITOR input_popup=mapped ")
    peer.act()
    peer.key("i", True)  # composed, and repeating until Shift goes down
    peer.wait(r"OK_IME ev=\d+ key=23 mods=\d+ pressed=1\n", "a key held in the grab")
    peer.key("shift", True)
    peer.wait(r"OK_IME ev=\d+ key=42 mods=\d+ pressed=1\n", "Shift held in the grab")

    peer.ctl_send("LOCK id=1")
    peer.wait(r"reply=OKCOMP1 OK\n", "the lock's answer")
    peer.wait(r"OK_COMPOSITOR input_popup=unmapped ", "the candidate window gone")
    peer.wait(r"OK_IME ev=\d+ reset\n", "the engine's composition dropped")
    peer.wait(r"name=greeter focus key=lock\n", "the greeter's focus")
    quiet(peer, 1.0)
    peer.act()
    peer.key("i", False)  # these releases are nobody's
    peer.key("shift", False)
    password = [("q", True), ("q", False), ("shift", True), ("d", True), ("d", False), ("shift", False),
                ("2", True), ("2", False)]
    press(peer, *password)
    check_locked(peer, password, [])

    press(peer, ("shift", True), ("ret", True))
    quiet(peer, 0.5)
    peer.act()
    peer.ctl_send("UNLOCK id=1")
    peer.wait(r"OK_COMPOSITOR text_input=active ", "the text input after the unlock")
    peer.wait(r"OK_IME ev=\d+ reset\n", "the engine active again")
    quiet(peer, 1.0)
    peer.act()
    peer.key("ret", False)
    peer.key("shift", False)
    time.sleep(1)
    peer.pump()
    if session_reports(peer) or greeter_keys(peer):
        raise AssertionError(f"releases of the lock screen's keys: {session_reports(peer)} {greeter_keys(peer)}")
    # No key or modifier is stuck: Shift alone, held until the editor has it,
    # toggles the mode, twice.
    for mode in ("english", "chinese"):
        peer.act()
        peer.key("shift", True)
        peer.wait(r"OK_EDIT ev=\d+ key=42 mods=\d+ pressed=1\n", "a held Shift at the editor")
        peer.key("shift", False)
        peer.wait(rf"OK_IME mode={mode}\n", f"Shift: {mode}")
        peer.wait(r"OK_EDIT ev=\d+ key=42 mods=\d+ pressed=0\n", "Shift released at the editor")
    tap(peer, "n", r"OK_COMPOSITOR input_popup=mapped ")
    tap(peer, "i", r"OK_IME ev=\d+ key=23 mods=0 pressed=0\n")
    quiet(peer, 0.5)
    tap(peer, "spc", rf"OK_EDIT ev=\d+ text [^\n]*commit={'你'.encode().hex()} ")
    return {"password_keys": len(password)}


def hostile(peer: Guest, display: str) -> dict:
    """An engine that tries everything while the session is locked."""
    quiet(peer, 1.0)
    peer.act()
    peer.line(f"run /bin/sh /bin/gate-hostile {display}")
    peer.wait(r"OK_COMPOSITOR input_method=gone session=1\n", "wlime's end")
    peer.wait(r"OK_TEXT im grab-mods=0\n", "the hostile engine's grab", 60)
    quiet(peer, 1.0)
    peer.act()
    peer.ctl_send("LOCK id=1")
    peer.wait(r"reply=OKCOMP1 OK\n", "the lock's answer")
    peer.wait(r"OK_TEXT im imdone=\d+\n", "its deactivation")
    peer.wait(r"name=greeter focus key=lock\n", "the greeter's focus")
    quiet(peer, 1.0)
    peer.act()
    first = [("q", True), ("q", False), ("shift", True)]
    press(peer, *first)
    peer.line("run /bin/touch /tmp/locked")
    peer.wait(r"OK_COMPOSITOR input_method=stale serial=\d+\n", "its edit dropped", 60)
    second = [("d", True), ("d", False), ("shift", False), ("z", True), ("z", False)]
    press(peer, *second)
    check_locked(peer, first + second, ["OK_TEXT im grab-keymap=ok"])
    peer.act()
    peer.ctl_send("UNLOCK id=1")
    peer.wait(r"OK_TEXT im grab-mods=0\n", "the grab after the unlock")
    quiet(peer, 1.0)
    tap(peer, "d", r"OK_TEXT im grab-key=32 state=1\nOK_TEXT im grab-key=32 state=0\n")
    peer.act()
    peer.line("run /bin/touch /tmp/again")
    peer.wait(rf"OK_EDIT ev=\d+ text [^\n]*commit={b'back'.hex()} ", "its edit after the unlock", 60)
    peer.wait(r"OK_EDIT ev=\d+ key=45 mods=0 pressed=0\n", "its key after the unlock")
    peer.wait(r"OK_EDIT io=save [^\n]*result=0 ", "the save")
    return {"password_keys": len(first + second)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.ext4.img with the desktop staged")
    parser.add_argument("--package", required=True, type=Path, help="tools/build_compositor.py build: DIR/stage")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=900)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "failed"}
    with tempfile.TemporaryDirectory(prefix="ok-ime-lock-") as name:
        directory = Path(name)
        disk = directory / "disk.img"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        install(disk, args.package.resolve(), directory)
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, directory / "qmp.sock",
                                args.native_profile)
        result["command"] = command
        peer = Guest(command, directory / "qmp.sock", out, args.timeout)
        try:
            display = begin(peer)
            result["engine"] = engine(peer, display)
            result["hostile"] = hostile(peer, display)
            peer.stop()
            text = peer.text()
            if "leaked" in text or b"leaked".hex() in text:
                raise AssertionError("text of the locked session's engine was delivered")
            document = subprocess.run(["debugfs", "-R", f"cat {DOCUMENT}", str(disk)], capture_output=True).stdout
            if document != "你backx".encode():
                raise AssertionError(f"{DOCUMENT} holds {document!r}")
            result["status"] = "passed"
            print(f"PASS scope=hardware arch={args.arch} locked: engine=silent editor=silent hostile=refused "
                  f"greeter_keys={result['engine']['password_keys']}+{result['hostile']['password_keys']} "
                  f"after: grab=pass held_shift=pass stuck=none document=pass", flush=True)
            return 0
        except (AssertionError, RuntimeError, OSError) as error:
            result["error"] = str(error)
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            if peer.process.poll() is None:
                peer.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")


if __name__ == "__main__":
    sys.exit(main())
