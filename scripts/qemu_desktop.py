#!/usr/bin/env python3
"""Run the desktop image in a QEMU window (docs/RUNNING_THE_DESKTOP.md).

`xmake qemu-desktop` builds the kernel and the image and calls this. The
machine keeps its state in --disk, a copy of the image made on the first run:
accounts, documents and settings are there the next time. The machine has a
virtio-gpu of --size, a keyboard and a tablet (the pointer follows the host's
without being captured), a network card when this QEMU has user networking,
and its serial console, which has a login of its own, on this terminal.

`desktop_command` is also the machine of scripts/test_desktop_workflow.py.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from qemu_distro import SMP_PROFILES, smp_fields, smp_problem, command_for, normalize_arch, require_sound_version, sound_options, storage_options
from test_display_input import MMIO, seat_devices
from test_smp_stress import CPUS, MAX_LOCK_DEPTH, kernel_checks, probe_entries

# The sizes the virtio-gpu driver starts in (drivers/display/virtio_gpu.cpp).
SIZES = ("800x600", "1024x768", "1280x720", "1280x800", "1366x768", "1600x900", "1920x1080")


def network_card(arch: str, backend: str) -> list[str]:
    """A virtio-net on `backend` (a -netdev value without its id)."""
    device = "virtio-net-device" if arch in MMIO else "virtio-net-pci"
    kind, _, options = backend.partition(",")
    return ["-nic", "none", "-netdev", f"{kind},id=net0" + (f",{options}" if options else ""),
            "-device", f"{device},netdev=net0,mac=02:11:22:33:44:55" + ("" if arch in MMIO else ",disable-legacy=on")]


def nvme_namespace(cmd: list[str], drive: str) -> None:
    """Attach a 4 KiB namespace with the geometry used to write its GPT."""
    at = cmd.index(f"nvme,serial=OSNVME0,drive={drive}")
    cmd[at:at+1] = ["nvme,serial=OSNVME0,id=controller", "-device",
                    f"nvme-ns,bus=controller,drive={drive},logical_block_size=4096,physical_block_size=4096"]


def pc_devices(arch: str, hub: bool, storage: Path | None, uas: Path | None, audio: bool,
               tablet: bool, hda: str | None, backend: str = "none") -> list[str]:
    usb = hub or storage or uas or audio or tablet
    if not usb and not hda:
        return []
    if arch in MMIO:
        raise ValueError(f"{arch} has no mapped PCI window for USB or HDA")
    if hda and hda not in ("hda-duplex", "hda-output"):
        raise ValueError("unknown HDA codec")
    if not re.fullmatch(r"[a-z0-9_-]+", backend):
        raise ValueError("invalid PC audio backend")
    devices = []
    if hda or audio:
        devices += ["-audiodev", f"{backend},id=pcpcm,out.frequency=48000,out.channels=2,out.format=s16"]
    if hda:
        devices += ["-device", "intel-hda,id=hda", "-device", f"{hda},bus=hda.0,audiodev=pcpcm"]
    if usb:
        devices += ["-device", "qemu-xhci,id=xhci,p2=6,p3=6"]
    if hub:
        devices += ["-device", "usb-hub,id=hub,bus=xhci.0,port=1"]
    prefix = "1." if hub else ""
    if tablet:
        devices += ["-device", f"usb-tablet,id=usbtablet,bus=xhci.0,port={prefix}1,display=gpu0"]
    if audio:
        devices += ["-device", f"usb-audio,id=usbaudio,bus=xhci.0,port={prefix}2,audiodev=pcpcm"]
    for image, drive in ((storage, "stick"), (uas, "scsidisk")):
        if image is not None:
            path = str(image).replace(",", ",,")
            devices += ["-drive", f"if=none,id={drive},format=raw,snapshot=on,file={path}"]
    if storage:
        devices += ["-device", f"usb-storage,id=bot,bus=xhci.0,port={prefix}3,drive=stick"]
    if uas:
        # Keep UAS on a SuperSpeed root port even with a full-speed hub.
        devices += ["-device", "usb-uas,id=uas,bus=xhci.0,port=4",
                    "-device", "scsi-hd,bus=uas.0,scsi-id=0,lun=0,drive=scsidisk"]
    return devices


def desktop_command(qemu: Path, arch: str, kernel: Path, disk: Path, *, display: str = "none",
                    size: tuple[int, int] = (1024, 768), network: str | None = None, mouse: bool = False,
                    text_console: bool = False, restart: bool = False, memory: str | None = None,
                    sound: str | None = None, sound_wav: Path | None = None, cpus: int = 1,
                    usb_hub: bool = False, usb_storage: Path | None = None, usb_uas: Path | None = None,
                    usb_audio: bool = False, usb_tablet: bool = False, intel_hda: str | None = None,
                    pc_backend: str = "none", storage: str = "virtio",
                    extra_disks: tuple[str, ...] = ()) -> list[str]:
    """The desktop's machine. `text_console` adds the ramfb the kernel's text
    console is drawn on where the board has one, a second window; `mouse` a
    relative pointer beside the tablet, for which the RISC-V boards have no
    virtio-mmio slot left; `restart` lets the guest restart;
    `memory` a QEMU -m value in place of the profile's."""
    if storage == "virtio" and arch in ("rv32", "rv64") and network and (sound is not None or sound_wav is not None):
        raise ValueError(f"{arch} has eight virtio-mmio slots. Select --no-network for sound")
    command = command_for(qemu, arch, kernel, disk, display, native_profile=arch == "ppc", cpus=cpus,
                          sound=sound, sound_wav=sound_wav, storage=storage, extra_disks=extra_disks)
    for index, item in enumerate(command):
        if item.startswith("rng-random,"):
            command[index] = "rng-builtin," + item.split(",")[1]
    if "-vga" not in command:
        # A board's own card would be the first screen, the one a window shows.
        command += ["-vga", "none"]
    if memory:
        command[command.index("-m") + 1] = memory
    if "ramfb" in command:
        at = command.index("ramfb")
        command[at - 1:at + 1] = ["-device", "ramfb,id=ramfb0"] if text_console else []
    if restart:
        command.remove("-no-reboot")
    bus = "device" if arch in MMIO else "pci"
    # Only the seat's own display, keyboard and pointers, without the USB
    # devices the input gates add.
    devices = seat_devices(arch, size)[:4]
    if mouse:
        if arch in ("rv32", "rv64"):
            raise ValueError(f"{arch} has eight virtio-mmio slots, and all are taken")
        devices += ["-device", f"virtio-mouse-{bus},id=seatmouse,display=gpu0"]
    devices += ["-device", f"virtio-tablet-{bus},id=seattablet,display=gpu0"]
    devices += pc_devices(arch, usb_hub, usb_storage, usb_uas, usb_audio, usb_tablet, intel_hda, pc_backend)
    if network:
        devices += network_card(arch, network)
    else:
        devices += ["-nic", "none"]
    # The order seat_devices documents: before the board's on virtio-mmio.
    return [command[0], *devices, *command[1:]] if arch in MMIO else [*command, *devices]


def check_smp(serial: bytes, arch: str, cpus: int) -> dict[str, str]:
    """Require an SMP boot for each multi-CPU test run."""
    reports = [fields for line in serial.decode(errors="replace").splitlines()
               if (fields := smp_fields(line)) is not None]
    if len(reports) != 1:
        raise RuntimeError(f"expected one OK_SMP hardware report, saw {len(reports)}")
    problem = smp_problem(reports[0], arch, cpus)
    if problem or arch not in SMP_PROFILES:
        raise RuntimeError(problem or f"{arch} only supports one online CPU")
    return reports[0]


def check_desktop_smp(serial: bytes, arch: str, cpus: int) -> dict:
    """Check a complete boot, including the reports emitted at clean shutdown."""
    boot = check_smp(serial, arch, cpus)
    sites = re.findall(rb"OK_SMP_(?:KERNEL_ASSERT|KERNEL_VIOLATION|CHECK_SITE|RCU_SITE) [^\r\n]*", serial)
    if sites:
        raise RuntimeError(sites[0].decode(errors="replace"))
    reports = re.findall(rb"OK_SMP_KERNEL_CHECKS [^\r\n]*", serial)
    if not reports:
        raise RuntimeError("missing OK_SMP_KERNEL_CHECKS")
    debug = int(b"OK_MODE debug" in serial)
    for line in reports:
        checks = kernel_checks(line + b"\n")
        if checks["debug"] != debug:
            raise RuntimeError(f"wrong lock debug mode in {line!r}")
        for name, value in checks.items():
            if name != "debug" and value > (MAX_LOCK_DEPTH if name == "max_lock_depth" else 0):
                raise RuntimeError(f"OK_SMP_KERNEL_CHECKS {name}={value}")
    # Process exits also report these counters. Require the final sample,
    # taken after the root has been sealed and before the shutdown verdict.
    _, sealed, tail = serial.rpartition(b"OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed")
    final, clean, _ = tail.partition(b"OK_SHUTDOWN clean=1 ")
    if not sealed or not clean or reports[-1] not in final:
        raise RuntimeError("missing shutdown OK_SMP_KERNEL_CHECKS")
    locks = re.findall(rb"OK_SMP_LOCKS scope=hardware debug=([01])((?: [a-z_]+=\d+:\d+)+)\r?\n", final)
    if not locks or int(locks[-1][0]) != debug:
        raise RuntimeError("missing or mismatched OK_SMP_LOCKS")
    counters = list(CPUS.finditer(final))
    if not counters:
        raise RuntimeError("missing OK_SMP_CPUS")
    _, entries = probe_entries(counters[-1].group(), None, cpus)
    return {**boot, "user_entries": entries, "checks": checks, "locks": locks[-1][1].decode().strip()}


def check_poweroff(text: str) -> None:
    # sessiond replies and immediately ends the graphical session. Its leader
    # can be gone before it gets CPU time to log the reply.
    for result in re.findall(r"^OK_DESKTOP request=shutdown result=(\S+)", text, re.M):
        if result != "ok":
            raise RuntimeError(f"desktop shutdown refused: {result}")
    for result in re.findall(r"^OK_SESSIOND event=power operation=poweroff result=(\S+)", text, re.M):
        if result != "accepted":
            raise RuntimeError(f"sessiond poweroff refused: {result}")
    for pattern in (r"^OK_SESSIOND event=ending id=\d+ reason=shutdown$",
                    r"^NATIVE_PID1 scope=hardware profile=dependency-graph-v1 event=quiesced service=none pid=1 ",
                    r"^OK_SHUTDOWN clean=1 action=poweroff$"):
        match = re.search(pattern, text, re.M)
        if not match:
            raise RuntimeError(f"missing shutdown evidence: {pattern}")
        text = text[match.end():]


def has_user_network(qemu: Path) -> bool:
    found = subprocess.run([str(qemu), "-netdev", "help"], capture_output=True, text=True)
    return "user" in (found.stdout + found.stderr).split()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--smp", type=int, default=1, help="Number of guest CPUs (default 1)")
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.desktop.img")
    parser.add_argument("--disk", required=True, type=Path, help="The machine's disk; copied from --rootfs if missing")
    parser.add_argument("--fresh", action="store_true", help="Start over: replace --disk, losing what is on it")
    parser.add_argument("--size", default="1024x768", choices=SIZES)
    parser.add_argument("--memory", help="RAM as QEMU takes it, such as 1024M (default: what the tests use)")
    parser.add_argument("--display", default="sdl", help="QEMU -display value (sdl, gtk, vnc=:1, none, ...)")
    storage_options(parser)
    parser.add_argument("--sector-size", type=int, choices=(512, 4096), default=512,
                        help="Logical sector size of the system disk (4096 requires NVMe)")
    sound_options(parser)
    parser.add_argument("--usb-hub", action="store_true")
    parser.add_argument("--usb-storage", type=Path, metavar="RAW", help="Snapshot a USB bulk-only disk")
    parser.add_argument("--usb-uas", type=Path, metavar="RAW", help="Snapshot a UAS disk at LUN zero")
    parser.add_argument("--usb-audio", action="store_true")
    parser.add_argument("--usb-tablet", action="store_true")
    parser.add_argument("--intel-hda", choices=("hda-duplex", "hda-output"), nargs="?", const="hda-duplex")
    parser.add_argument("--pc-backend", default="none", help="QEMU backend for USB audio and HDA")

    parser.add_argument("--no-network", action="store_true")
    parser.add_argument("--text-console", action="store_true",
                        help="A second window with the kernel's text console, on boards that have one")
    parser.add_argument("--print", action="store_true", dest="print_only", help="Print the QEMU command and stop")
    args = parser.parse_args()
    arch = normalize_arch(args.arch)
    if args.sector_size == 4096 and args.storage != "nvme":
        parser.error("4096-byte sectors require --storage nvme")
    for name in ("qemu", "kernel", "rootfs"):
        path = getattr(args, name).resolve()
        if not path.is_file():
            raise SystemExit(f"missing {name}: {path}")
        setattr(args, name, path)
    if args.sound is not None or args.sound_wav is not None:
        if args.storage == "virtio" and arch in ("rv32", "rv64") and not args.no_network:
            parser.error(f"{arch} sound needs --no-network (eight virtio-mmio slots)")
        if not args.print_only:
            try:
                require_sound_version(args.qemu)
            except ValueError as error:
                parser.error(str(error))
    network = None
    if not args.no_network:
        if has_user_network(args.qemu):
            network = "user"
        else:
            print(f"[qemu-desktop] {args.qemu} has no user networking: the machine starts without a network. "
                  "Another QEMU can be chosen with --qemu.")
    size = tuple(int(value) for value in re.findall(r"\d+", args.size))
    try:
        command = desktop_command(args.qemu, arch, args.kernel, args.disk.resolve(), display=args.display, size=size,
                                  network=network, text_console=args.text_console, restart=True, memory=args.memory,
                                  sound=args.sound, sound_wav=args.sound_wav, cpus=args.smp,
                                  usb_hub=args.usb_hub, usb_storage=args.usb_storage, usb_uas=args.usb_uas,
                                  usb_audio=args.usb_audio, usb_tablet=args.usb_tablet, intel_hda=args.intel_hda,
                                  pc_backend=args.pc_backend, storage=args.storage,
                                  extra_disks=tuple(args.extra_disk))
    except ValueError as error:
        parser.error(str(error))
    if args.sector_size == 4096:
        nvme_namespace(command, "fsdisk")
    if args.print_only:
        print(" ".join(command))
        return 0
    if args.fresh or not args.disk.exists():
        partial = args.disk.with_name(args.disk.name + ".partial")
        shutil.copyfile(args.rootfs, partial)
        os.replace(partial, args.disk)
        print(f"[qemu-desktop] new disk {args.disk}")
    else:
        print(f"[qemu-desktop] using {args.disk} (--fresh starts over)")
        if args.rootfs.stat().st_mtime > args.disk.stat().st_mtime:
            print("[qemu-desktop] the image was built after this disk was last used: the disk keeps its older programs")
    print("[qemu-desktop] the login appears in the window; this terminal is the serial console", flush=True)
    process = subprocess.Popen(command)
    try:
        return process.wait()
    except KeyboardInterrupt:
        process.terminate()
        return process.wait()


if __name__ == "__main__":
    sys.exit(main())
