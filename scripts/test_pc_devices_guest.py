#!/usr/bin/env python3
"""Boot a maintenance root with snapshot USB disks and one playback path.

`--backend wav` also captures what the device played and compares every frame."""
from __future__ import annotations

import argparse
from pathlib import Path
import re

from qemu_desktop import desktop_command
from qemu_distro import normalize_arch
from test_audio_playback import compare_wav, run
from test_display_input import MMIO, client_view


def machine(args: argparse.Namespace) -> tuple[list[str], bytes]:
    absent = args.arch in MMIO
    usb = args.device == "usb-audio"
    extra = {}
    if not absent:
        extra = dict(usb_hub=True, usb_tablet=True, usb_storage=args.out / "bot.raw",
                     usb_uas=args.out / "uas.raw", usb_audio=usb,
                     intel_hda=None if usb else args.device, pc_backend=args.backend)
    command = desktop_command(args.qemu, args.arch, args.kernel, args.rootfs, cpus=args.smp, **extra)
    at = command.index(f"file={args.rootfs},format=raw,if=none,id=fsdisk")
    command[at] += ",snapshot=on"
    if args.backend == "wav":
        at = next(i for i, item in enumerate(command) if item.startswith("wav,id=pcpcm,"))
        command[at] += ",path=" + str(args.out / "playback.wav").replace(",", ",,")
    marker = b"OK_AUDIO_PROBE device=pc-sound0 frames=24000 drain=pass release=pass"
    return command, marker


def verify(serial: bytes, start: int, arch: str, device: str, marker: bytes) -> None:
    boot = serial[:start]
    probe = client_view(serial[start:]).replace(b"\r", b"")
    if b"state=failed" in serial or b"OK_TEST_FAIL " in serial or b"OK_AUDIO_PROBE fail" in serial:
        raise RuntimeError("guest failure")
    if arch in MMIO:
        if b"OK_AUDIO_PROBE absent=pass" not in probe or b"name=xhci state=absent" not in boot:
            raise RuntimeError("missing absent-device result")
        return
    required = [b"disk=bot ready", b"disk=uas ready", b"OK_AUDIO device=pc-sound0 attached=pass",
                b"OK_SEAT_DEVICE name=usb-tablet0", b"hid=bound"]
    if device != "usb-audio":
        required.append(b"name=intel-hda state=loaded")
    count = re.search(rb"OK_USB host=xhci0 devices=(\d+)", boot)
    if not count or int(count[1]) < 4 + (device == "usb-audio"):
        raise RuntimeError("missing configured USB functions")
    for item in required:
        if item not in boot:
            raise RuntimeError(f"missing {item!r}")
    if marker not in probe.splitlines():
        raise RuntimeError("playback did not drain")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", type=normalize_arch, required=True)
    for name in ("qemu", "kernel", "rootfs", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--device", choices=("usb-audio", "hda-output", "hda-duplex"), default="usb-audio")
    parser.add_argument("--backend", choices=("none", "wav"), default="none")
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--timeout", type=float, default=240)
    args = parser.parse_args()
    if args.arch in MMIO:
        args.backend = "absent"
    args.out.mkdir(parents=True, exist_ok=False)
    if args.arch not in MMIO:
        for disk in ("bot.raw", "uas.raw"):
            with (args.out / disk).open("xb") as stream:
                stream.truncate(16 << 20)
    command, marker = machine(args)
    serial, start = run(command, args, marker)
    verify(serial, start, args.arch, args.device, marker)
    offset = ""
    if args.backend == "wav":
        # QEMU plays the 0 dB of its USB feature unit at 240/255 of full scale.
        gain = 240 / 255 if args.device == "usb-audio" else 1
        offset = f" offset={compare_wav(args.out / 'playback.wav', gain)}"
    print("PASS scope=guest", args.arch, args.device, args.backend + offset)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
