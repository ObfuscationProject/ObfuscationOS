#!/usr/bin/env python3
"""Exercise a disposable live session, then boot exactly the disk it wrote."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

import desktop_session as ds
from qemu_desktop import desktop_command, MMIO
from qemu_distro import disk_args, storage_options
from test_desktop_apps import Guest
from test_tablet_input import axis_value

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from partition_image import pack


class SetupGuest(Guest):
    def machine(self, args, disk, qmp_path):
        live = self.label == "live"
        kernel = args.setup_kernel if live else args.kernel
        cmd = desktop_command(args.qemu.resolve(), args.arch, kernel.resolve(), disk, size=(1024, 768),
                              storage="virtio" if live else args.storage)
        if live:
            cmd.extend(item.replace("id=fsdisk", "id=targetdisk").replace("drive=fsdisk", "drive=targetdisk")
                       for item in disk_args(self.out / "target.img", args.storage, args.arch in MMIO, ()))
        return [*cmd, "-qmp", f"unix:{qmp_path},server=on,wait=off"], ()

    def expect(self, pattern: str) -> re.Match:
        self.until(lambda: re.search(pattern, self.view()), pattern)
        return re.search(pattern, self.view())

    def text(self, string: str, marker: str) -> None:
        for code, shift in ds.key_strokes(string):
            self.tap(code, "shift" if shift else None, (marker, 1))

    def launcher(self):
        mice = self.qmp.command("query-mice")
        tablet = next(m for m in mice if m["name"] == "QEMU Virtio Tablet")
        if mice[-1] != tablet:
            self.qmp.command("human-monitor-command", **{"command-line": f"mouse_set {tablet['index']}"})
        self.qmp.command("input-send-event", device="gpu0", events=[
            {"type": "abs", "data": {"axis": axis, "value": axis_value(16, extent)}}
            for axis, extent in zip("xy", (1024, 768))])
        self.click()
        self.expect(r"OK_DESKTOP frame=1 surface=menu ")
        self.tap("ret")
        self.expect(r"OK_DESKTOP start=installer (?:pid=\d+ )?result=0")
        self.expect(r"OK_INSTALL page=0 ")

    def desktop(self):
        self.expect(r"OK_DESKTOP ready output=1024x768 entries=\d+ skipped=0 session=")
        self.expect(r"OK_DESKTOP frame=1 surface=panel ")


def install(g: SetupGuest, partition: bool):
    g.desktop()
    g.expect(r"OK_INSTALL page=0 ")
    g.tap("q", "ctrl")
    g.expect(r"OK_INSTALL closed")
    g.start = len(g.serial)
    g.launcher()
    g.screendump("installer")
    g.tap("f2", delivered=("OK_INSTALL page=", 1))
    g.tap("ret")
    g.expect(r"OK_INSTALL page=1 ")
    g.tap("ret")
    g.expect(r"OK_INSTALL page=7 .*rows=[2-9]")
    g.screendump("disks")
    if partition:
        g.tap("down", delivered=("OK_INSTALL page=7 ", 1))
    g.tap("ret")
    target = g.expect(r"OK_INSTALL page=8 .*target=([a-z0-9-]+)\n")[1]
    if target.endswith("-1") != partition:
        raise RuntimeError(f"unexpected reviewed destination {target}")
    g.tap("ret")
    g.expect(r"OK_INSTALL page=8 .*error=9 ")
    g.screendump("review")
    g.text(target, "OK_INSTALL page=8 ")
    g.tap("ret")
    done = g.expect(r"OK_INSTALL page=(10|11) .*error=(\d+)")
    if done[1] != "10":
        raise RuntimeError(f"installation stopped with error {done[2]}")
    g.tap("f3", delivered=("OK_INSTALL page=10 ", 1))
    g.tap("s", "ctrl")
    g.expect(r"OK_INSTALL page=10 .*saved=2 ")
    g.screendump("verified-log")
    g.tap("esc", delivered=("OK_INSTALL page=10 ", 1))
    g.tap("ret")
    while g.process.poll() is None and time.monotonic() < g.deadline:
        try:
            g.pump(0.2)
        except RuntimeError as error:
            if "QEMU exited" not in str(error):
                raise
            break
    if g.process.wait(timeout=5):
        raise RuntimeError("live restart failed")


def first_start(g: SetupGuest):
    for step in range(4):
        g.expect(rf"OK_GREETER frame=.* setup={step}\b")
        if step == 0:
            g.tap("down", delivered=("OK_GREETER frame=", 1))
            g.tap("f2", delivered=("OK_GREETER frame=", 1))
        if step == 2:
            g.tap("down", delivered=("OK_GREETER frame=", 1))
        g.tap("ret")
    g.expect(r"OK_GREETER frame=.* mode=enroll ")
    g.screendump("account-zh")
    password = "fern395"
    for text in ("ann", password, password):
        g.text(text, "OK_GREETER frame=")
        g.tap("ret")
    g.expect(r"OK_GREETER frame=.* secret=filled digest=- setup=5\b")
    g.screendump("network-zh")
    g.tap("ret")
    g.expect(r"OK_GREETER reply=created")
    g.desktop()
    g.screendump("desktop-zh")
    if password.encode() in g.serial or password.encode().hex().encode() in g.serial:
        raise RuntimeError("test password appeared on the console")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("qemu", "kernel", "setup-kernel", "live", "payload", "out"):
        parser.add_argument(f"--{option}", required=True, type=lambda path: Path(path).resolve())
    parser.add_argument("--arch", required=True)
    parser.add_argument("--timeout", default=900, type=int)
    parser.add_argument("--partition", choices=("mbr", "gpt"))
    storage_options(parser, extras=False)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    os.chdir(out)
    live, target, volume = out / "live.img", out / "target.img", out / "volume.img"
    shutil.copyfile(args.live.resolve(), live)
    ds.enable_reports(live)
    with volume.open("xb") as file:
        file.truncate(args.payload.stat().st_size)
    offset = 0
    if args.partition:
        offset = pack(target, [volume], args.partition, 512)[0][0] * 512
    else:
        volume.rename(target)
    guest = SetupGuest(args, live, Path("live.qmp"), out, "live")
    try:
        install(guest, bool(args.partition))
    finally:
        guest.stop()

    with target.open("rb") as written, args.payload.open("rb") as expected, volume.open("wb") as extracted:
        written.seek(offset)
        if written.read(512) != b"OK-SYSTEM-1\0".ljust(512, b"\0"):
            raise RuntimeError("missing commit sector")
        written.seek(offset)
        size = args.payload.stat().st_size
        for position in range(0, size, 65536):
            block = written.read(min(65536, size - position))
            original = expected.read(len(block))
            skip = 512 if not position else 0
            if not block or block[skip:] != original[skip:]:
                raise RuntimeError(f"installed data differ at block offset {position}")
            extracted.write(block)
    subprocess.run(["e2fsck", "-fn", volume], check=True)
    ds.enable_reports(volume)
    with target.open("r+b") as disk, volume.open("rb") as source:
        disk.seek(offset)
        shutil.copyfileobj(source, disk)
    guest = SetupGuest(args, target, Path("installed.qmp"), out, "installed")
    try:
        first_start(guest)
    finally:
        guest.stop()


if __name__ == "__main__":
    main()
