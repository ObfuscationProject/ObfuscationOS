#!/usr/bin/env python3
"""Guest gate of the greeter and the desktop shell (scope=hardware: QEMU
emulated devices; docs/DESKTOP_SHELL.md).

The image is `rootfs-desktop`: the journalled root that boots the graphical
service graph (config/services-desktop.conf) with the compositor, the desktop
build and the BusyBox userland. Nothing is typed on the serial console; keys
and the pointer travel QMP -> virtio-input -> seat0 -> the compositor.

  account    a fresh install shows the first-account form; two different
             passwords are refused; the account is made and logged in
  desktop    wallpaper and panel; the launcher starts the terminal, a command
             there runs in the session, as the ordinary user (uid 1000) and in
             that user's home; the terminal is minimised
             and restored
  settings   Settings, started from the launcher, switches the running
             desktop to Chinese, fun names and the paper wallpaper
  lock       the lock screen uses all three choices; a wrong
             password leaves it locked, the right one shows the same terminal
  log out    Enter alone cancels; confirmed, every program ends and the
             greeter lists the account with the system settings
  shut down  after a second login, from the desktop: QEMU exits by itself and
             e2fsck finds the root clean

Every frame both programs report is redrawn by the hosted reference
(tests/desktop/shell_reference.c in --reference, a tools/build_desktop.py host
build) and compared by digest; at checkpoints the QMP screendump must show
the reference's pixels. The passwords must not appear on the serial console,
in clear or in hex.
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
import traceback

import desktop_session as ds
import desktop_shell as shell
import test_desktop_apps as apps
from qemu_distro import qemu_exit
from qemu_desktop import check_desktop_smp, check_poweroff

ROOT = Path(__file__).resolve().parents[1]
ADMINISTRATOR = "root"  # made with the first account
USER, PASSWORD, WRONG = "ann", "Seal-7 ink", "seal-7 ink"
BUTTONS = {0x110: "left", 0x112: "middle"}


class Guest(apps.Guest, shell.PanelDriver):
    def __init__(self, args, disk: Path, qmp_path: Path, out: Path, label: str = "boot"):
        super().__init__(args, disk, qmp_path, out, label)
        self.reference, self.entries = args.reference.resolve(), ROOT / "apps/gui/entries"
        self.mode, self.pointer_at = (0, 0), None

    # What the two display servers' reports call the same things.
    def native(self) -> bool:
        return ds.native(self.view())

    def shown(self) -> str:
        return r"^OK_SESSIOND event=ready id=" if self.native() else r"^OK_COMPOSITOR shown=user "

    def unlocked(self) -> str:
        return r"^OK_SESSIOND event=unlocked id=" if self.native() else r"^OK_COMPOSITOR .*unlocked id="

    # The parts of shell.PanelDriver
    def text(self, _name: str = "") -> str:
        text = self.view()
        return text[:text.rfind("\n") + 1]

    def tools(self) -> dict:
        return {"reference": self.reference / "stage/bin/shell_reference",
                "fonts": self.reference / "stage/share/fonts/okgui", "names": ROOT / "apps/gui/names/names.tsv"}

    def wait(self, predicate, what: str) -> None:
        self.until(predicate, what)

    def expect(self, pattern: str, what: str, at_least: int = 1) -> re.Match:
        found: list[re.Match] = []

        def seen() -> bool:
            found[:] = re.finditer(pattern, self.text(), re.M)
            return len(found) >= at_least
        self.until(seen, what)
        print(f"  {what}", flush=True)
        return found[-1]

    def count(self, pattern: str) -> int:
        return len(re.findall(pattern, self.text(), re.M))

    def quiet(self) -> None:
        self.settle(marker="OK_WINDOW_COMPOSITOR frame=" if self.native() else "OK_COMPOSITOR frame=")

    def move(self, x: int, y: int) -> None:
        self.pointer(-9000, -9000)
        self.pointer(x, y)
        self.pointer_at = (x, y)

    def click(self, x: int, y: int, button: int = 0x110) -> None:
        self.move(x, y)
        for down in (True, False):
            self.qmp.command("input-send-event", device="gpu0",
                             events=[{"type": "btn", "data": {"down": down, "button": BUTTONS[button]}}])

    def secret(self, text: str) -> None:
        """Each character is a frame with one dot more."""
        for qcode, shift in ds.key_strokes(text):
            self.tap(qcode, "shift" if shift else None, ("OK_GREETER frame=", 1))

    def screen(self, name: str, at: dict[str, tuple[int, int]], context: list[str]) -> None:
        """Wait for a stable clock frame before comparing the screen once."""
        for _ in range(3):
            self.quiet()
            before = [shell.frames(self.text(), surface, self.mode)[-1].line for surface in at]
            dump = self.screendump(name)
            self.pump(0.2)
            if before != [shell.frames(self.text(), surface, self.mode)[-1].line for surface in at]:
                continue
            lines, places = list(context), []
            for surface, line in zip(at, before):
                path = self.out / f"{name}-{surface}-reference.ppm"
                lines += [line, f"ppm {path}"]
                places.append((path, at[surface]))
            shell.run_reference(self.tools(), lines, self.entries, self.out / f"{name}-reference.txt")
            shell.compare_screen(dump, places, self.pointer_at)
            shell.write_png(dump, self.out / f"{name}.png")
            return
        raise RuntimeError(f"{name}: the screen did not settle")


def account(g: Guest) -> None:
    ready = g.expect(r"^OK_GREETER ready output=(\d+)x(\d+)", "the greeter")
    g.mode = (int(ready.group(1)), int(ready.group(2)))
    g.expect(r"^OK_GREETER frame=\d+ .*mode=enroll ", "the first-account form")
    g.move(20, 300)
    g.quiet()
    g.secret(USER)
    g.tap("ret")
    g.secret(PASSWORD)
    g.tap("ret")
    g.secret(WRONG)
    g.tap("ret")
    g.expect(r"mode=enroll message=mismatch", "two different passwords refused")
    g.screen("first-account", {"greeter": (0, 0)}, ["users -", f"name {USER}", f"dots {len(PASSWORD)} 0"])
    g.secret(PASSWORD)
    g.tap("ret")
    g.expect(r"^OK_GREETER reply=created", "the account made and logged in")


def desktop(g: Guest, session: int) -> None:
    g.expect(rf"^OK_DESKTOP ready output={g.mode[0]}x{g.mode[1]} entries=\d+ skipped=0 session=\d+", "the desktop",
             session)
    g.expect(r"^OK_DESKTOP frame=1 surface=panel ", "the panel", session)
    g.expect(g.shown(), "the session on the screen", session)


def terminal(g: Guest) -> None:
    g.press_panel("menu")
    g.expect(r"^OK_DESKTOP frame=1 surface=menu ", "the launcher")
    g.move(g.mode[0] - 200, g.mode[1] - 100)
    g.screen("launcher", {"panel": (0, 0), "menu": g.popup_at("menu")}, [])
    g.tap("ret")
    g.expect(r"^OK_DESKTOP start=terminal(?: pid=\d+)? result=0", "the terminal started")
    g.until_tasks(lambda tasks: tasks == [("org.obfuscationos.terminal", 1)], "the terminal")
    g.quiet()
    g.type("echo $OK_SESSION_ID-$((6*7))-$(id -u)$PWD", "terminal")
    g.tap("ret")
    g.expect(r"^OK_TERM row=\d+ text=(?:3[0-9])+2d3432" + f"-1000/home/{USER}".encode().hex() + r"(?:20)* ", "the command's output")
    g.type("if stty -echo; then reset; echo $?-$(id -un)-$(id -gn); fi\n", "terminal")
    g.expect(r"^OK_TERM row=\d+ text=" + f"0-{USER}-{USER}".encode().hex() + r"(?:20)* ",
             "terminal reset and ordinary account names")
    g.press_panel("task", 0)
    g.until_tasks(lambda tasks: tasks[0][1] == 2, "the minimised terminal")
    g.press_panel("task", 0)
    g.until_tasks(lambda tasks: tasks[0][1] == 1, "the terminal back")


def launch(g: Guest, name: str) -> None:
    """From the launcher, with the keyboard."""
    menus, starts = g.count(r"^OK_DESKTOP frame=1 surface=menu "), g.count(rf"^OK_DESKTOP start={name}(?: pid=\d+)? result=0")
    order = sorted((int(re.search(r"^ORDER=(\d+)", path.read_text(), re.M)[1]), path.stem) for path in g.entries.iterdir())
    g.press_panel("menu")
    g.expect(r"^OK_DESKTOP frame=1 surface=menu ", "the launcher again", menus + 1)
    g.quiet()
    for _ in range([entry for _, entry in order].index(name)):
        g.tap("tab")
    g.tap("ret")
    g.expect(rf"^OK_DESKTOP start={name}(?: pid=\d+)? result=0", f"{name} started", starts + 1)


def help_copy(g: Guest) -> None:
    heading = b"Desktop quick guide"
    launch(g, "help")
    g.expect(r"^OK_EDIT io=load path=" + b"/usr/share/desktop-apps/guide-en.txt".hex() + " result=0 ", "Help")
    g.quiet()
    g.tap("end", "shift")
    g.chord("c", "ctrl")
    g.expect(rf"^OK_EDIT copy bytes={len(heading)} .*result=0", "the guide heading copied")
    g.tap("q", "ctrl")
    g.until_tasks(lambda tasks: len(tasks) == 1, "Help closed")
    launch(g, "editor")
    g.expect(r"^OK_EDIT ready ", "a fresh editor", 2)
    g.expect(r"^OK_EDIT io=load ", "the editor's document", 2)
    g.quiet()
    g.chord("v", "ctrl")
    g.expect(r"^OK_EDIT ev=\d+ paste=" + heading.hex() + " ", "paste after closing Help")
    g.chord("z", "ctrl")
    g.tap("q", "ctrl")
    g.until_tasks(lambda tasks: len(tasks) == 1, "the editor closed")


def settings(g: Guest) -> None:
    before = len(g.tasks())
    launch(g, "settings")
    g.until_tasks(lambda tasks: ("org.obfuscationos.settings", 1) in tasks, "Settings")
    g.quiet()
    g.expect(r"^OK_PREFS frame=1 .* locale=0 ", "no language of the user's own yet")
    g.tap("left", delivered=("OK_PREFS ev=", 2))
    for name in ("tab", "right"):
        g.tap(name, delivered=("OK_PREFS ev=", 2))
    g.expect(r"^OK_DESKTOP frame=\d+ surface=panel .* locale=1 style=1 ", "the panel in Chinese with fun names")
    for name in ("tab", "right"):
        g.tap(name, delivered=("OK_PREFS ev=", 2))
    g.expect(r"^OK_DESKTOP frame=\d+ surface=background .* locale=1 style=1 wallpaper=1$", "the paper wallpaper")
    g.screen("desktop", {"panel": (0, 0)}, [])
    g.tap("q", "ctrl")
    g.until_tasks(lambda tasks: len(tasks) == before, "Settings gone")


def files(g: Guest) -> None:
    """A program started after the change speaks the chosen language. Its
    frames are scripts/test_desktop_apps.py's to check."""
    launch(g, "files")
    g.expect(r"^OK_FILES ready .* language=1 ", "Files in Chinese")
    g.until_tasks(lambda tasks: [state for _, state in tasks] == [0, 1], "Files")
    g.quiet()
    shell.write_png(g.screendump("files"), g.out / "files.png")
    g.tap("q", "ctrl")
    g.until_tasks(lambda tasks: len(tasks) == 1, "Files gone")


def lock(g: Guest) -> None:
    before = g.count(g.unlocked())
    g.press_panel("power")
    g.expect(r"^OK_DESKTOP frame=1 surface=power ", "the power menu")
    g.quiet()
    g.tap("ret")
    g.expect(r"^OK_DESKTOP request=lock result=ok", "the lock")
    g.expect(r"mode=lock message=none .* locale=1 style=1 wallpaper=1 ", "the lock screen with the user's settings")
    g.screen("lock", {"greeter": (0, 0)}, ["users -", f"lock {USER}", "dots 0 0"])
    g.secret(WRONG)
    g.tap("ret")
    g.expect(r"mode=lock message=denied", "a wrong password refused")
    if g.count(g.unlocked()) != before:
        raise RuntimeError("a wrong password unlocked the session")
    g.quiet()
    g.secret(PASSWORD)
    g.tap("ret")
    g.expect(g.unlocked(), "the unlock", before + 1)
    g.quiet()
    if [app for app, _ in g.tasks()] != ["org.obfuscationos.terminal"]:
        raise RuntimeError(f"the session changed while it was locked: {g.tasks()}")


def power(g: Guest, item: int, name: str, confirm: bool) -> None:
    forces = g.count(r"^OK_DESKTOP frame=1 surface=confirm .*windows=-2 ")
    menus, dialogs = (g.count(rf"^OK_DESKTOP frame=1 surface={surface} ") for surface in ("power", "confirm"))
    g.press_panel("power")
    # Its first frame, not "open=power": that comes before the menu is mapped
    # and has the keyboard, and on a loaded host the keys below were lost.
    g.expect(r"^OK_DESKTOP frame=1 surface=power ", "the power menu", menus + 1)
    g.quiet()
    for _ in range(item):
        g.tap("down")
    g.tap("ret")
    g.expect(r"^OK_DESKTOP frame=1 surface=confirm ", f"the confirmation of {name}", dialogs + 1)
    if not dialogs:
        g.screen("confirm", {"panel": (0, 0), "confirm": g.popup_at("confirm")}, [])
    if confirm:
        g.tap("tab")
    g.tap("ret")
    if confirm:
        g.expect(r"^OK_DESKTOP frame=1 surface=confirm .*windows=-2 ", "the force decision",
                 forces + 1)
        g.tap("right")
        g.tap("ret")


def log_out(g: Guest) -> None:
    power(g, 1, "log out", False)
    g.expect(r"^OK_DESKTOP close=confirm", "the cancelled log out")
    g.quiet()
    if g.count(r"^OK_DESKTOP request=logout"):
        raise RuntimeError("Enter alone confirmed the log out")
    login = r"mode=login message=none .*users=2 .* locale=1 style=0 wallpaper=0 "
    before = g.count(login)
    power(g, 1, "log out", True)
    g.expect(r"^OK_SESSIOND event=ended id=\d+ leader=\d+ runtime=", "the end of the session")
    g.expect(login, "the login screen", before + 1)
    g.screen("login", {"greeter": (0, 0)}, [f"users {ADMINISTRATOR},{USER}", "dots 0 0"])


def shut_down(g: Guest) -> None:
    g.secret(PASSWORD)
    g.tap("ret")
    desktop(g, 2)
    g.quiet()
    power_off(g)


def power_off(g: Guest) -> None:
    """From the panel: QEMU exits by itself."""
    start = len(g.serial)
    power(g, 3, "shut down", True)
    g.expect(r"^(?:OK_SHUTDOWN clean=1 action=poweroff|OK_SESSIOND event=power operation=poweroff result=refused)$",
             "the shutdown decision")
    check_poweroff(apps.client_view(bytes(g.serial[start:])).decode(errors="replace").replace("\r", ""))
    try:
        while g.process.poll() is None:
            if time.monotonic() >= g.deadline:
                raise TimeoutError
            g.pump(0.2)
    except TimeoutError:
        raise RuntimeError("the guest did not power off") from None
    except RuntimeError as error:
        if "QEMU exited" not in str(error):
            raise
    if g.process.wait(20) != 0:
        raise RuntimeError(qemu_exit(g.process.returncode))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.desktop.img (xmake -b rootfs-desktop)")
    parser.add_argument("--reference", required=True, type=Path, help="tools/build_desktop.py host build")
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs, pictures and the result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=1800)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    # A request that never reached sessiond would leave the gate waiting for
    # an answer until its time limit.
    apps.FAILURES += (b"OK_WINDOW_COMPOSITOR fail=", b"OK_GREETER fail=", b"OK_DESKTOP fail=", b"result=errno=")
    result: dict = {"architecture": args.arch, "cpus": args.smp, "scope": "hardware (QEMU emulated devices)", "status": "running",
                    "rootfs_sha256": ds.sha256_file(args.rootfs), "kernel_sha256": ds.sha256_file(args.kernel)}
    guest = None
    with tempfile.TemporaryDirectory(prefix="ok-shell-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        try:
            guest = Guest(args, disk, Path(directory) / "qmp.sock", out)
            result["command"] = guest.command
            for step in (account, lambda g: desktop(g, 1), terminal, help_copy, settings, files, lock, log_out, shut_down):
                started = time.monotonic()
                step(guest)
                result.setdefault("seconds", []).append(round(time.monotonic() - started, 1))
            guest.stop()
            if args.smp > 1:
                result["smp"] = check_desktop_smp(guest.serial, args.arch, args.smp)
            text = guest.text()
            for secret in (PASSWORD, WRONG):
                if secret in text or secret.encode().hex() in text:
                    raise RuntimeError("a password is on the serial console")
            found = shell.frames(text, None, guest.mode)
            result["replay"] = shell.replay(guest.tools(), found, guest.entries, out / "replay.txt",
                                            [f"users {ADMINISTRATOR},{USER}", f"lock {USER}"])
            fsck = subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True, text=True)
            (out / "e2fsck.txt").write_text(fsck.stdout + fsck.stderr)
            if fsck.returncode:
                raise RuntimeError(f"e2fsck -fn exits with {fsck.returncode}")
            result["status"] = "passed"
            print(f"PASS scope=hardware arch={args.arch} account,login,launcher,terminal,settings,files,lock,unlock,logout,"
                  f"login,shutdown frames={result['replay']['frames']} replayed={result['replay']['checked']} "
                  f"seconds={sum(result['seconds']):.0f}", flush=True)
            return 0
        except BaseException as error:
            result["status"], result["error"], result["traceback"] = "failed", repr(error), traceback.format_exc()
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            if guest is not None:
                guest.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")


if __name__ == "__main__":
    sys.exit(main())
