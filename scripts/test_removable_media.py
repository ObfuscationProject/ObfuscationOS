#!/usr/bin/env python3
"""USB sticks in the desktop of a product image (scope=hardware: QEMU emulated
devices; docs/STORAGE.md, "Removable media").

The launcher's machine with a USB controller, which PCI profiles have. An
ordinary user works in the terminal; QMP plugs and pulls the sticks, two FAT32
volumes in an MBR partition that this program writes and reads itself.

  first      plugged in: a notice, the volume listed, mounted, a file read and
             one written, unmounted, ejected, pulled
  second     another stick shows its own file, not the first one's, and is
             pulled while mounted: a notice, and the system goes on
  again      the first stick once more, with both of its files
  shut down  with that stick mounted; QEMU exits by itself

The root disk must then be clean, and the first stick must hold both files.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import time
import traceback

import desktop_session as ds
import test_desktop_shell as gate
import test_desktop_workflow as day

SECTORS, START = 1 << 18, 2048  # 128 MiB, MiB-aligned partition
RESERVED, FATS = 32, 2


def layout() -> tuple[int, int, int]:
    """Sectors of the volume, of one FAT, and before the data; a cluster is one sector."""
    total = SECTORS - START
    fat = (total - RESERVED) // 128 + 1
    return total, fat, RESERVED + FATS * fat


def make_stick(path: Path, label: str, files: dict[str, bytes]) -> None:
    """A FAT32 stick with small files of 8.3 names in its root."""
    total, fat_sectors, data = layout()
    fat = bytearray(struct.pack("<3I", 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF))
    root, clusters = bytearray(label.encode().ljust(11) + b"\x08" + bytes(20)), bytearray()
    for name, content in files.items():
        stem, extension = name.upper().split(".")
        first, count = len(fat) // 4, (len(content) + 511) // 512
        for index in range(count):
            fat += struct.pack("<I", 0x0FFFFFFF if index == count - 1 else first + index + 1)
        root += (stem.ljust(8) + extension.ljust(3)).encode() + struct.pack(
            "<B8xH4xHI", 0x20, first >> 16, first & 0xFFFF, len(content))
        clusters += content.ljust(count * 512, b"\0")
    boot = bytearray(struct.pack("<3s8sHBHBHHBHHHII", b"\xEB\x58\x90", b"OKSTICK ", 512, 1, RESERVED, FATS, 0, 0, 0xF8, 0,
                                 63, 255, START, total))
    boot += struct.pack("<IHHIHH12xBBBI11s8s", fat_sectors, 0, 0, 2, 1, 6, 0x80, 0, 0x29,
                        int.from_bytes(label.encode()[:4], "little"), label.encode().ljust(11), b"FAT32   ")
    boot = boot.ljust(510, b"\0") + b"\x55\xAA"
    used = len(fat) // 4 - 2
    info = (b"RRaA".ljust(484, b"\0") + b"rrAa" + struct.pack("<II", total - data - used, used + 2)).ljust(508, b"\0")
    info += b"\0\0\x55\xAA"
    with open(path, "wb") as disk:
        disk.truncate(SECTORS * 512)
        disk.seek(446)
        disk.write(struct.pack("<B3sB3sII", 0, b"\xFE\xFF\xFF", 0x0C, b"\xFE\xFF\xFF", START, total))
        disk.seek(510)
        disk.write(b"\x55\xAA")
        for sector, content in ((0, boot + info), (6, boot + info), (RESERVED, fat), (RESERVED + fat_sectors, fat),
                                (data, root.ljust(512, b"\0") + clusters)):
            disk.seek((START + sector) * 512)
            disk.write(content)


def read_stick(path: Path) -> dict[str, bytes]:
    """The files in the root by their long names, or else their 8.3 names."""
    _, _, data = layout()
    with open(path, "rb") as disk:
        def chain(cluster: int) -> bytes:
            content = bytearray()
            while 2 <= cluster < 0x0FFFFFF8:
                disk.seek((START + data + cluster - 2) * 512)
                content += disk.read(512)
                disk.seek((START + RESERVED) * 512 + cluster * 4)
                cluster = struct.unpack("<I", disk.read(4))[0] & 0x0FFFFFFF
            return bytes(content)
        root, files, long = chain(2), {}, b""
        for at in range(0, len(root), 32):
            entry = root[at:at + 32]
            if entry[0] == 0:
                break
            if entry[0] != 0xE5 and entry[11] == 0x0F:  # the last part comes first
                long = entry[1:11] + entry[14:26] + entry[28:32] + long
                continue
            if entry[0] == 0xE5 or entry[11] & 0x08:
                long = b""
                continue
            high, low, size = struct.unpack("<20xH4xHI", entry)
            name = long.decode("utf-16-le").split("\0")[0] or f"{entry[:8].decode().rstrip()}.{entry[8:11].decode().rstrip()}"
            long = b""
            files[name] = chain(high << 16 | low)[:size]
        return files


class Guest(day.Guest):
    def machine(self, args, disk: Path, qmp_path: Path) -> tuple[list[str], tuple[int, ...]]:
        command, descriptors = super().machine(args, disk, qmp_path)
        return [*command, "-device", "qemu-xhci,id=sticks"], descriptors

    def plug(self, name: str, image: Path) -> None:
        notices = self.count(r"^OK_DESKTOP open=notice")
        self.qmp.command("blockdev-add", **{"driver": "raw", "node-name": name, "file": {
            "driver": "file", "filename": str(image)}})
        self.qmp.command("device_add", driver="usb-storage", bus="sticks.0", id=f"usb-{name}", drive=name,
                         removable=True, serial=name)
        self.expect(r"^OK_DESKTOP open=notice", f"{name}: the notice of a new drive", notices + 1)

    def pull(self, name: str) -> None:
        self.qmp.command("device_del", id=f"usb-{name}")
        self.until(lambda: f"usb-{name}" not in {item["name"] for item in self.qmp.command(
            "qom-list", path="/machine/peripheral")}, f"QEMU to drop {name}")

        def released() -> bool:  # QEMU lets go of the image a moment later
            try:
                self.qmp.command("blockdev-del", **{"node-name": name})
                return True
            except RuntimeError as error:
                if "is in use" not in str(error):
                    raise
                return False
        self.until(released, f"QEMU to close {name}")


def disk_name(g: Guest, name: str) -> str:
    """What the system calls the stick; its serial number is in the model."""
    return re.match(r"(\w+) ", day.output(g, "fresh; diskctl list", rf"^\w+ 1 .*{name}.*FAT32", f"{name} listed"))[1]


def mounted(g: Guest, name: str, contents: str) -> str:
    disk = disk_name(g, name)
    day.output(g, f"fresh; diskctl mount {disk} 1 && cat /media/{disk}/hello.txt", rf"^{contents}$", f"{name} mounted and read")
    return disk


def first(g: Guest) -> dict:
    day.started(g, "terminal", "OK_TERM")
    # No row of an earlier command may answer for a later one.
    g.type("fresh() { printf '\\033[H\\033[2J'; }\n", "terminal")
    g.plug("first", g.sticks["first"])
    g.picture("notice")
    disk = mounted(g, "first", "from the first stick")
    day.output(g, f"fresh; cat /media/{disk}/hello.txt /etc/os-release > /media/{disk}/copy.txt; echo written=$?",
               r"^written=0$", "a file written")
    day.output(g, f"fresh; diskctl unmount {disk} 1 && diskctl eject {disk}; echo ejected=$?", r"^ejected=0$", "unmounted and ejected")
    g.pull("first")
    return {"disk": disk}


def second(g: Guest) -> dict:
    g.plug("second", g.sticks["second"])
    disk = mounted(g, "second", "from the second stick")
    day.output(g, f"fresh; ls /media/{disk} | wc -l", r"^1$", "none of the first stick's files")
    notices = g.count(r"^OK_DESKTOP open=notice")
    g.type(f"fresh; echo late > /media/{disk}/late.txt\n", "terminal")
    g.quiet()
    g.pull("second")
    g.expect(r"^OK_DESKTOP open=notice", "the notice of a pulled drive", notices + 1)
    g.picture("pulled")
    day.output(g, f"fresh; cat /media/{disk}/hello.txt; echo gone=$?", r"^gone=[1-9]", "no reading from a pulled stick")
    day.output(g, "fresh; echo still > still.txt; sync; echo alive=$?-$(cat still.txt)", r"^alive=0-still$", "the system goes on")
    return {"disk": disk}


def again(g: Guest) -> dict:
    g.plug("first", g.sticks["first"])
    disk = mounted(g, "first", "from the first stick")
    day.output(g, f"fresh; ls /media/{disk} | wc -l", r"^2$", "both files of the first stick")
    return {"disk": disk}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path, help="pristine disk.img or rootfs.desktop.img")
    parser.add_argument("--reference", required=True, type=Path, help="tools/build_desktop.py host build")
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs, pictures and the result")
    parser.add_argument("--size", default=day.DEFAULT_SIZE, choices=day.SIZES)
    parser.add_argument("--memory")
    parser.add_argument("--clock-offset", type=int, default=0)
    parser.add_argument("--native-profile", action="store_true", help="Accepted; the machine is always ppc's native one")
    parser.add_argument("--timeout", type=float, default=1800)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running", "steps": {}}
    guest = None
    with tempfile.TemporaryDirectory(prefix="ok-sticks-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        sticks = {name: Path(directory) / f"{name}.img" for name in ("first", "second")}
        for name, path in sticks.items():
            make_stick(path, name.upper(), {"hello.txt": f"from the {name} stick\n".encode()})
        try:
            guest = Guest(args, disk, Path(directory) / "qmp.sock", out, "boot")
            guest.sticks = sticks
            for name, action in (("account", gate.account), ("desktop", lambda g: gate.desktop(g, 1)), ("first", first),
                                 ("second", second), ("again", again), ("shut-down", day.Guest.powered_off)):
                began = time.monotonic()
                print(f"{name}:", flush=True)
                details = action(guest)
                result["steps"][name] = {"seconds": round(time.monotonic() - began, 1)} | (
                    details if isinstance(details, dict) else {})
            guest.stop()
            day.clean(disk, out, "boot")
            files = read_stick(sticks["first"])
            if sorted(files) != ["HELLO.TXT", "copy.txt"] or not files["copy.txt"].startswith(
                    files["HELLO.TXT"]) or b"ID=obfuscationos" not in files["copy.txt"]:
                raise RuntimeError(f"the first stick holds {files!r}")
            result["status"] = "passed"
            print(f"PASS scope=hardware arch={args.arch} {','.join(result['steps'])}", flush=True)
            return 0
        except BaseException as error:
            result["status"], result["error"], result["traceback"] = "failed", repr(error), traceback.format_exc()
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            if guest is not None and guest.process.poll() is None:
                try:
                    gate.shell.write_png(guest.screendump("failure"), out / "failure.png")
                except Exception:  # the first error is the one to report
                    pass
            return 1
        finally:
            if guest is not None:
                guest.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    sys.exit(main())
