#!/usr/bin/env python3
"""Check the panel calendar, session reminders and notification audio in native QEMU."""
import argparse
from contextlib import closing
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import wave

import desktop_session as session
import desktop_shell
from qemu_desktop import desktop_command
import test_desktop_shell as shell
import test_desktop_workflow as workflow
from test_display_input import QmpPipes


class Guest(shell.Guest):
    use_tablet = workflow.Guest.use_tablet
    move = workflow.Guest.move
    since = workflow.Guest.since
    expect_since = workflow.Guest.expect_since

    def machine(self, args, disk, control):
        command = desktop_command(args.qemu.resolve(), "x86_64", args.kernel.resolve(), disk,
                                  sound_wav=args.out / "notice.wav")
        return [*command, "-icount", "shift=0,sleep=on", "-qmp", f"pipe:{control.path}"], ()

    def clock(self, pattern, what):
        self.expect_since("OK_CLOCK ready", "^OK_CLOCK " + pattern, what)

    def opened(self, count):
        self.expect(r"^OK_CLOCK ready ", "Clock opened", count)
        self.clock(r"frame=\d+ page=0 ", "the month")
        self.until_tasks(lambda tasks: ("org.obfuscationos.clock", 1) in tasks, "Clock focused")
        self.quiet()

    def reminder(self, kind, number, body):
        marker = f"OK_DESKTOP ring={kind} id={number}"
        self.expect_since("OK_CLOCK exit=0", "^" + marker, f"{kind} outside the window")
        title = "Clock".encode().hex()
        self.expect_since(marker, rf"^OK_DESKTOP frame=\d+ surface=notice .* title={title} body={body.encode().hex()} ",
                          f"{kind} notification")

    def page(self, number):
        self.tap(str(number), "ctrl")
        self.clock(rf"frame=\d+ page={number - 1} .*pending=0 ", f"page {number}")

    def enter(self, value):
        self.tap("tab", delivered=("OK_CLOCK frame=", 1))
        for key, shift in session.key_strokes(value):
            self.tap(key, "shift" if shift else None, ("OK_CLOCK frame=", 1))
        self.tap("ret")


def check(g):
    shell.account(g)
    shell.desktop(g, 1)
    g.quiet()
    g.press_panel("clock")
    g.expect(r"^OK_DESKTOP frame=1 surface=sheet ", "the calendar")
    g.move(2, 300)
    width = desktop_shell.frames(g.text(), "sheet")[-1].size[0]
    g.screen("calendar", {"sheet": (g.mode[0] - 8 - width, 40)}, [])
    g.tap("end")
    g.tap("ret")
    g.expect(r"^OK_DESKTOP start=clock(?: pid=\d+)? result=0", "Clock from the calendar")
    g.opened(1)
    g.page(5)
    g.page(4)
    g.quiet()
    reference = g.out / "stopwatch-reference.ppm"
    with reference.open("wb") as output:
        subprocess.run([g.reference / "stage/bin/clock_tests", g.tools()["fonts"], "--stopwatch"],
                       stdout=output, check=True)
    x, y, _, _ = session.window_of(g.text(), "clock")
    diff = session.compare_window(desktop_shell.read_ppm(g.screendump("stopwatch")),
                                  desktop_shell.read_ppm(reference), x, y)
    if diff:
        raise RuntimeError(f"stopwatch differs from the reference in {diff} pixels")
    g.tap("tab")
    g.tap("ret")
    g.clock(r"frame=\d+ .*running=1 ", "stopwatch started")
    g.tap("ret")
    g.expect_since("running=1 ", r"^OK_CLOCK frame=\d+ page=3 .*running=0 ", "stopwatch paused")
    g.page(2)
    g.clock("request=G result=ok", "session lookup")
    hour, minute = map(int, re.search(r"time=\d+-\d+-\d+-(\d+)-(\d+)", g.state()).groups())
    due = (60 * hour + minute + 2) % 1440
    alarm = f"{due // 60:02d}:{due % 60:02d}"
    g.enter(alarm)
    g.clock("request=A result=ok", "daily alarm accepted")
    g.page(3)
    g.enter("4")
    g.clock("request=T result=ok", "countdown accepted")
    g.tap("q", "ctrl")
    g.clock("exit=0", "Clock closed")
    g.reminder("timer", 2, "Timer 2 finished")
    g.reminder("alarm", 1, f"Alarm · {alarm}")
    shell.launch(g, "clock")
    g.opened(2)
    g.page(2)
    g.clock(r"frame=\d+ page=1 alarms=1 timers=0 .*pending=0 ", "only the daily alarm remains")
    g.tap("q", "ctrl")
    g.clock("exit=0", "second close")
    g.until_tasks(lambda tasks: not tasks, "Clock removed")
    g.quiet()
    shell.log_out(g)
    g.secret(shell.PASSWORD)
    g.tap("ret")
    shell.desktop(g, 2)
    g.quiet()
    shell.launch(g, "clock")
    g.opened(3)
    g.page(2)
    g.clock("request=G result=ok", "fresh session lookup")
    g.clock(r"frame=\d+ page=1 alarms=0 timers=0 .*pending=0 ", "empty session")
    g.tap("q", "ctrl")
    g.clock("exit=0", "last close")
    g.until_tasks(lambda tasks: not tasks, "Clock removed")
    g.quiet()
    shell.power_off(g)


def check_audio(path):
    with wave.open(str(path), "rb") as capture:
        if capture.getparams()[:3] != (2, 2, 48000):
            raise RuntimeError("expected stereo 48 kHz S16 playback")
        samples = struct.iter_unpack("<hh", capture.readframes(capture.getnframes()))
        # QEMU omits idle time. Count sound separated by at least 10 ms of silence.
        previous = -481
        bursts = []
        for frame, (left, right) in enumerate(samples):
            if left or right:
                if frame - previous > 480:
                    bursts.append(0)
                bursts[-1] += 1
                previous = frame
        if len(bursts) != 2 or min(bursts) < 960:
            raise RuntimeError(f"expected two notification sounds, got {bursts} non-silent frames")
        print(f"  timer and alarm audio: {bursts} non-silent frames")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("qemu", "kernel", "rootfs", "reference", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=1200)
    args = parser.parse_args()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory() as directory:
        disk = Path(directory) / "disk.img"
        shutil.copyfile(args.rootfs, disk)
        session.enable_reports(disk)
        with closing(QmpPipes(Path(directory) / "qmp")) as control:
            guest = Guest(args, disk, control, args.out)
            try:
                check(guest)
            finally:
                guest.stop()
    check_audio(args.out / "notice.wav")
    print("CLOCK PASS calendar, stopwatch, reminders after close, audio, logout and shutdown")


if __name__ == "__main__":
    main()
