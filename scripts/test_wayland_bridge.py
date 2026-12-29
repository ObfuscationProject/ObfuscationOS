#!/usr/bin/env python3
"""Optional Wayland package on a native desktop (scope=hardware, QEMU).

Use a pristine rootfs-desktop with the signed /srv/bridge fixture, or
--seed for a product disk whose signed store contains wayland-bridge.
--client is the same profile's unmodified compositor build stage/bin/wlgrow.
Only a disposable disk copy gets that test client and GUI reports.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import test_desktop_workflow as day
from compositor_features import Image, pattern_pixel, rgb
from static_elf import ELF_PROFILES, inspect_static_elf

START = r"^OK_SESSIOND event=program-start program=wayland-bridge pid=(\d+)$"
EXIT = r"^OK_SESSIOND event=program-exit program=wayland-bridge pid=(\d+)$"
APP = "org.obfuscationos.wlgrow"


def add_client(disk: Path, client: Path, arch: str) -> None:
    data = client.read_bytes()
    inspect_static_elf(data, arch)
    if client.name != "wlgrow":
        raise ValueError("--client must name wlgrow")
    subprocess.run(["debugfs", "-w", "-f", "-", disk], cwd=client.parent,
                   input="write wlgrow /bin/wlgrow\nset_inode_field /bin/wlgrow mode 0100755\n",
                   text=True, capture_output=True, check=True)
    if day.on_disk(disk, "/bin/wlgrow") != data:
        raise RuntimeError("failed to stage wlgrow")


def install(g: day.Guest, seed: bool) -> None:
    day.gate.account(g)
    day.gate.desktop(g, 1)
    if not g.native():
        raise RuntimeError("expected a native desktop")
    day.started(g, "terminal", "OK_TERM")
    day.output(g, 'echo before=$WAYLAND_DISPLAY; test ! -S $XDG_RUNTIME_DIR/wayland-$OK_DESKTOP; echo missing=$?',
               r"^missing=0 *$", "no listener without the package")
    day.output(g, None, r"^before= *$", "no Wayland display")
    repo = "" if seed else "-r /srv/bridge "
    g.type(f"admin pkg {repo}install wayland-bridge\n", "terminal")
    day.admin_password(g, 1, day.PASSWORD)
    day.output(g, None, r"^Installed wayland-bridge 1\.0\.", "installed")
    day.output(g, "pkg verify wayland-bridge", r"^wayland-bridge 1\.0: ok", "verified")
    day.gate.power(g, 1, "log out", True)
    g.expect(r"^OK_SESSIOND event=ended id=", "first session ended")
    g.expect(r"mode=login message=none .*user=1 users=2 ", "ordinary account selected")
    g.quiet()
    g.secret(day.PASSWORD)
    g.tap("ret")
    day.gate.desktop(g, 2)
    day.started(g, "terminal", "OK_TERM")
    day.output(g, 'test "$WAYLAND_DISPLAY" = wayland-$OK_DESKTOP && test -S $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY && echo socket=$(id -u)',
               r"^socket=1000 *$", "the session socket")
    if g.count(START):
        raise RuntimeError("bridge started before a client connected")


def terminal_id(g: day.Guest) -> str:
    name = "org.obfuscationos.terminal".encode().hex()
    return re.search(rf" (\d+):\d+:{name}:", g.state())[1]


def frame(g: day.Guest, offset: int, pattern: str, turn: int) -> None:
    marker = f"OK_WL_GROW frame={'DEF'.index(pattern) + 1} pattern={pattern} size=320x240".encode()
    g.until(lambda: marker in day.spoken(g)[offset:], f"frame {pattern} in the terminal")
    g.until_tasks(lambda tasks: (APP, 1) in tasks, "focused wlgrow")
    g.move(g.mode[0] - 4, g.mode[1] - 4)
    image = Image(*day.apps.read_ppm(g.picture(f"client-{turn}-{pattern}")))
    x, y, width, height = day.ds.native_window(g.text(), "wlgrow")
    if (width, height) != (320, 240):
        raise RuntimeError(f"unexpected client extent {width}x{height}")
    for v in range(height):
        for u in range(width):
            if image.at(x + u, y + v) != rgb(pattern_pixel(pattern, u, v, width, height)):
                raise RuntimeError(f"wrong {pattern} pixel at {u},{v}")


def clients(g: day.Guest) -> None:
    native = terminal_id(g)
    for turn in (1, 2, 3):
        offset = len(day.spoken(g))
        g.type("wlgrow &\n" if turn == 1 else "wlgrow\n", "terminal")
        pid = g.expect(START, "bridge started on demand", turn)[1]
        frame(g, offset, "D", turn)
        if turn == 1:
            day.show(g, "terminal")
            day.output(g, f"kill -9 {pid}; echo killed=$?", r"^killed=0 *$", "user killed the live bridge")
        else:
            for pattern in "EF":
                g.tap("spc")
                frame(g, offset, pattern, turn)
            g.tap("esc")
            g.until(lambda: b"OK_WL_GROW exit=0" in day.spoken(g)[offset:], "wlgrow exited normally")
        g.until_tasks(lambda tasks: tasks == [("org.obfuscationos.terminal", 1)], "native terminal alone")
        if g.expect(EXIT, "bridge reaped after crash" if turn == 1 else "idle bridge reaped", turn)[1] != pid:
            raise RuntimeError("unexpected bridge exit")
        day.output(g, f"echo live{turn}=$((6*7))", rf"^live{turn}=42 *$", "terminal still works")
        if terminal_id(g) != native or g.count(START) != turn:
            raise RuntimeError("native window replaced or bridge restarted without demand")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, choices=ELF_PROFILES)
    for name in ("qemu", "kernel", "rootfs", "reference", "client", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--seed", action="store_true")
    parser.add_argument("--timeout", type=float, default=1800)
    parser.add_argument("--memory")
    parser.add_argument("--smp", type=int, default=1)
    parser.set_defaults(clock_offset=0, size=day.DEFAULT_SIZE)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True)
    with tempfile.TemporaryDirectory(prefix="ok-bridge-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copyfile(args.rootfs, disk)
        day.ds.enable_reports(disk)
        add_client(disk, args.client.resolve(), args.arch)
        guest = day.Guest(args, disk, Path(directory) / "qmp.sock", out, "bridge")
        try:
            install(guest, args.seed)
            clients(guest)
            guest.powered_off()
        finally:
            guest.stop()
        day.clean(disk, out, "bridge")
    print(f"PASS scope=hardware arch={args.arch} package,activation,crash,idle,reconnect,wlgrow")


if __name__ == "__main__":
    main()
