#!/usr/bin/env python3
"""Open a file from Files in a fresh x86_64 native desktop and check the QEMU WAV capture."""
import argparse
from contextlib import closing
import io
from pathlib import Path
import shutil
import struct
import tempfile
import wave

import desktop_session as session
import desktop_shell
from qemu_desktop import desktop_command
import test_audio_playback as audio
import test_desktop_shell as shell
import test_desktop_workflow as workflow
from test_display_input import QmpPipes
from test_session_devices import install


class Guest(shell.Guest):
    # The desktop machine uses an absolute tablet.
    use_tablet = workflow.Guest.use_tablet
    move = workflow.Guest.move
    since = workflow.Guest.since

    def machine(self, args, disk, control):
        command = desktop_command(args.qemu.resolve(), "x86_64", args.kernel.resolve(), disk,
                                  sound_wav=args.out / "music.wav")
        # Keep the mixer clock independent of host contention under TCG.
        return [*command, "-icount", "shift=0,sleep=on", "-qmp", f"pipe:{control.path}"], ()


def recording():
    data = io.BytesIO()
    with wave.open(data, "wb") as wav:
        wav.setparams((2, 2, 48000, 0, "NONE", ""))
        wav.writeframes(b"".join(struct.pack("<hh", *audio.expected(i)) for i in range(audio.TONE_FRAMES)))
    return data.getvalue()


def run(args, work):
    disk = work / "disk.img"
    shutil.copyfile(args.rootfs, disk)
    # The extension gives Files no hint about the reader.
    install(disk, work, {"/check.data": recording()})
    session.enable_reports(disk)
    with closing(QmpPipes(work / "qmp")) as control:
        play(args, Guest(args, disk, control, args.out))


def play(args, guest):
    try:
        shell.account(guest)
        shell.desktop(guest, 1)
        workflow.started(guest, "terminal", "OK_TERM")
        guest.type("wlfiles --select check.data /\n", "terminal")
        workflow.output(guest, None, r"^OK_FILES frame=\d+ .*entries=[1-9]\d* selected=\d+ ", "file selected")
        guest.quiet()
        guest.tap("ret")
        workflow.output(guest, None, r"^OK_FILES io=play path=" + b"/check.data".hex() + r" to=- result=0", "Files started Music")
        workflow.output(guest, None, r"^OK_MUSIC ready ", "Music window")
        guest.until_tasks(lambda tasks: ("org.obfuscationos.music", 1) in tasks, "Music focused")
        workflow.output(guest, None, r"^OK_MUSIC frame=\d+ tracks=1 current=0 playing=0 ", "playback ended")
        guest.quiet()
        desktop_shell.write_png(guest.screendump("music"), args.out / "music.png")
        guest.tap("q", "ctrl")
        workflow.output(guest, None, r"^OK_MUSIC exit=0", "Music closed")
        guest.qmp.command("quit")
        if guest.process.wait(timeout=20):
            raise RuntimeError("QEMU failed to finalize the capture")
    finally:
        guest.stop()
        if guest.process.returncode:
            print(f"QEMU exit status {guest.process.returncode}", flush=True)
    # Music starts at 80%, both mixer gains at unity for the new account.
    leading = audio.compare_wav(args.out / "music.wav", gain=0.8)
    print(f"MUSIC PASS frames={audio.TONE_FRAMES} leading={leading}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("qemu", "kernel", "rootfs", "reference", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=300)
    args = parser.parse_args()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory() as directory:
        run(args, Path(directory))
