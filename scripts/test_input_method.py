#!/usr/bin/env python3
"""Guest gate of the Chinese input method (scope=hardware).

  test_input_method.py --arch ARCH --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img
                       --reference DIR --out NEW_DIR [--native-profile] [--timeout S]

The desktop image and reference renderer of scripts/test_desktop_apps.py. The
compositor runs wlime (--trace) and wledit on a new document; every key is a
QMP key event:

  boot 1  Ctrl+Space, a sentence typed in pinyin: the preedit and the
          candidate window at the caret, pixel for pixel in a QMP screendump;
          Space commits it; a comma, a candidate of the second page by its
          number, English after Shift; Ctrl+S. The words are learned and
          saved. Then a power cut (no shutdown, no sync).
  host    debugfs reads the document: the expected UTF-8 bytes.
  boot 2  The editor shows the document again; the sentence learned before
          the cut is offered first for its initials; saved and read back.

Every frame wledit and wlime reported is drawn again on the host by the same
code (tests/desktop/reference.c, tests/desktop/ime_reference.c) and compared
by digest.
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
import traceback

import desktop_session as ds
import test_desktop_apps as desk
from test_display_input import read_ppm

DOCUMENT = "/root/chinese.txt"
LEARNED = "/root/.config/okgui/pinyin-learned"
SENTENCE = "我爱北京天安门"
COMMAND = f"{desk.COMPOSITOR} /bin/sh -c '/bin/wlime --trace --learned {LEARNED} & exec /bin/wledit {DOCUMENT}'"


class Guest(desk.Guest):
    def press(self, text: str) -> None:
        """Type on the US layout; each key is confirmed by the engine, which
        has the keyboard while the editor's text has the focus."""
        for qcode, shift in ds.key_strokes(text):
            self.tap(qcode, "shift" if shift else None, ("OK_IME ev=", 4 if shift else 2))

    def one(self, qcode: str, modifier: str | None = None) -> None:
        self.tap(qcode, modifier, ("OK_IME ev=", 4 if modifier else 2))


def on_disk(disk: Path, path: str) -> bytes:
    return subprocess.run(["debugfs", "-R", f"cat {path}", str(disk)], capture_output=True).stdout


def start(guest: Guest) -> None:
    guest.shell(COMMAND)
    guest.until(lambda: "OK_IME ready" in guest.view() and "OK_EDIT io=load" in guest.view() and
                "OK_EDIT frame=" in guest.view(), "wlime and the editor")
    guest.until(lambda: re.search(r"OK_IME ev=\d+ reset", guest.view()) is not None, "the editor's text input")
    guest.settle()


def candidates(guest: Guest, reference: dict, learned: Path | None, name: str) -> dict:
    """The candidate window in the screendump is the replayed engine's, under the caret."""
    guest.settle()
    replay = ds.run_ime_reference(reference["ime"], reference["fonts"], reference["dictionary"], learned,
                                  guest.view(), guest.out / f"{name}-reference.ppm")
    place = ds.input_popup(guest.view())
    if not place:
        raise RuntimeError(f"{name}: no candidate window")
    x, y, width, height = place["caret"]
    if place["y"] < y + height or not 0 <= x - place["x"] < 640:
        raise RuntimeError(f"{name}: the window is not at the caret: {place}")
    dump = guest.screendump(name)
    differing = ds.compare_window(read_ppm(dump), read_ppm(replay["ppm"]), place["x"], place["y"])
    if differing:
        raise RuntimeError(f"{name}: the screendump's candidate window differs in {differing} pixels")
    return {"place": place, "frames": replay["frames"], "screendump": dump.name}


def save(guest: Guest, count: int) -> None:
    guest.one("s", "ctrl")
    guest.until(lambda: len(re.findall(r"OK_EDIT io=save .*result=0 ", guest.view())) == count, "the save")


def finish(guest: Guest, reference: dict, learned: Path | None) -> dict:
    """The editor's last frame on the screen, its exit, and every frame again."""
    shown = desk.checkpoint(guest, "editor", f"{guest.label}-editor", reference, alone=False)
    guest.tap("q", "ctrl")
    end = desk.end_session(guest, "OK_EDIT exit=0")
    guest.until(lambda: "OK_IME exit=0" in guest.view(), "wlime's exit")
    replay = ds.run_ime_reference(reference["ime"], reference["fonts"], reference["dictionary"], learned,
                                  guest.view(), guest.out / f"{guest.label}-ime-reference.ppm")
    return {"editor": desk.strip(shown), "ime_frames": replay["frames"], "keys": replay["events"], **end}


def write(guest: Guest, reference: dict) -> tuple[dict, str]:
    start(guest)
    guest.one("spc", "ctrl")
    guest.until(lambda: "OK_IME mode=chinese" in guest.view(), "Chinese")
    guest.press("woaibeijingtiananmen")
    sentence = candidates(guest, reference, None, "sentence")
    guest.press(" ,shi")
    guest.one("pgdn")
    page = candidates(guest, reference, None, "second-page")
    guest.press("3")
    guest.one("shift")
    guest.until(lambda: "OK_IME mode=english" in guest.view(), "English")
    guest.press(" ok\n")
    save(guest, 1)
    guest.until(lambda: "OK_IME saved entries=" in guest.view(), "the learned words saved")
    if "OK_IME saved entries=0" in guest.view() or not re.search(r"OK_IME saved entries=\d+ result=0", guest.view()):
        raise RuntimeError("the learned words were not saved")
    commits = [bytes.fromhex(text).decode() for text in
               re.findall(r"OK_EDIT ev=\d+ text preedit=- caret=\S+ commit=([0-9a-f]+) ", guest.view())]
    if len(commits) != 3 or commits[:2] != [SENTENCE, "，"] or len(commits[2]) != 1:
        raise RuntimeError(f"committed {commits}")
    result = finish(guest, reference, None)
    return {"sentence": sentence, "page": page, **result}, "".join(commits) + " ok\n"


def again(guest: Guest, reference: dict, learned: Path) -> dict:
    start(guest)
    guest.one("end", "ctrl")
    guest.one("shift")
    guest.press("woaibjtiananm")
    offered = candidates(guest, reference, learned, "learned")
    guest.press(" ")
    save(guest, 1)
    return {"offered": offered, **finish(guest, reference, learned)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The distribution's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.ext4.img with the desktop staged")
    parser.add_argument("--reference", required=True, type=Path, help="tools/build_desktop.py host build")
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs, screendumps and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=900, help="Seconds per boot")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    stage = args.reference.resolve() / "stage"
    reference = {"tool": stage / "bin/reference", "ime": stage / "bin/ime_reference",
                 "fonts": stage / "share/fonts/okgui", "dictionary": stage / "share/okgui/pinyin.dat"}
    desk.FAILURES += (b"OK_IME fail=", b"OK_IME learned=damaged")
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running",
                    "rootfs_sha256": ds.sha256_file(args.rootfs), "kernel_sha256": ds.sha256_file(args.kernel)}
    guest = None
    with tempfile.TemporaryDirectory(prefix="ok-ime-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        try:
            guest = Guest(args, disk, Path(directory) / "qmp1.sock", out, "boot1")
            result["command"] = guest.command
            result["boot1"] = {"storage": desk.boot(guest)}
            written, expected = write(guest, reference)
            result["boot1"] |= written
            guest.stop()  # a power cut
            guest = None
            result["document"] = expected
            if on_disk(disk, DOCUMENT) != expected.encode():
                raise RuntimeError(f"{DOCUMENT} holds {on_disk(disk, DOCUMENT)!r}, expected {expected.encode()!r}")
            learned = out / "learned"
            learned.write_bytes(on_disk(disk, LEARNED))
            if f" wo ai bei jing tian an men {SENTENCE}\n" not in learned.read_text():
                raise RuntimeError(f"learned: {learned.read_text()!r}")
            guest = Guest(args, disk, Path(directory) / "qmp2.sock", out, "boot2")
            result["boot2"] = {"storage": desk.boot(guest)} | again(guest, reference, learned)
            guest.stop()
            guest = None
            if on_disk(disk, DOCUMENT) != (expected + SENTENCE).encode():
                raise RuntimeError(f"after the second boot: {on_disk(disk, DOCUMENT)!r}")
            fsck = subprocess.run(["e2fsck", "-fn", str(disk)], capture_output=True, text=True)
            (out / "e2fsck.txt").write_text(fsck.stdout + fsck.stderr)
            result["e2fsck_exit"] = fsck.returncode
            result["status"] = "passed"
            boots = result["boot1"], result["boot2"]
            print(f"PASS scope=hardware arch={args.arch} sentence={SENTENCE} bytes={len((expected + SENTENCE).encode())} "
                  f"durable=pass learned=pass screendumps=5 keys={sum(b['keys'] for b in boots)} "
                  f"candidate_windows={sum(b['ime_frames'] for b in boots)}", flush=True)
            return 0
        except BaseException as error:
            result["status"], result["error"], result["traceback"] = "failed", repr(error), traceback.format_exc()
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            if guest is not None:
                guest.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    sys.exit(main())
