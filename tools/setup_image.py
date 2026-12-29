#!/usr/bin/env python3
"""Compose a live desktop with the checked journalled desktop as its payload."""
import argparse
import hashlib
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BLOCK = 4096
BLOCKS = 16384


def prepare(tree: Path) -> None:
    for name in ("init", "bin/setupd", "bin/wlgreeter", "bin/wldesktop", "bin/wlinstall"):
        if not (tree / name).is_file():
            raise ValueError(f"missing desktop component {name}")
    directory = tree / "etc/okgui"
    directory.mkdir(exist_ok=True)
    (directory / "first").touch(exist_ok=False)
    if (tree / "bin/netd").exists():
        (directory / "offline").touch(exist_ok=False)
    services = tree / "etc/services.conf"
    text = services.read_text()
    if "service sessiond notify " not in text:
        raise ValueError("setup requires a graphical session")
    services.write_text(text + "\nservice setupd simple /bin/setupd - 0 0\n")


def pack(source: Path, target: Path) -> None:
    # Omit zero blocks so the nested image stays within mkext4's extent policy.
    bitmap = bytearray(BLOCKS // 8)
    digest = hashlib.sha256()
    with source.open("rb") as image, target.open("xb") as out:
        out.write(bytes(BLOCK))
        for i in range(BLOCKS):
            data = image.read(BLOCK)
            if len(data) != BLOCK:
                raise ValueError("short desktop image")
            if i == 0:
                if any(data[:512]) or data[1080:1082] != b"\x53\xef":
                    raise ValueError("expected an ext4 image with a free boot sector")
                data = b"OK-SYSTEM-1\0".ljust(512, b"\0") + data[512:]
            digest.update(data)
            if data != bytes(BLOCK):
                bitmap[i // 8] |= 1 << (i % 8)
                out.write(data)
        if image.read(1):
            raise ValueError("oversized desktop image")
        out.seek(0)
        out.write(digest.digest() + bitmap)


def installed_offset(disk: Path, sector: int, partition: str | None, size: int) -> int:
    last = disk.stat().st_size // sector - 1
    with disk.open("rb") as stream:
        boot = stream.read(sector)
        if boot[510:512] != b"\x55\xaa":
            raise ValueError("missing MBR signature")
        if partition == "mbr":
            start, count = struct.unpack_from("<II", boot, 454)
            if boot[450] != 0x83 or start * sector != 1024**2 or count * sector != size:
                raise ValueError("changed MBR")
            return start * sector
        if boot[450] != 0xee:
            raise ValueError("missing protective MBR")
        primary = None
        for location, other in ((1, last), (last, 1)):
            stream.seek(location * sector)
            header = bytearray(stream.read(92))
            crc, = struct.unpack_from("<I", header, 16)
            struct.pack_into("<I", header, 16, 0)
            if (header[:8] != b"EFI PART" or zlib.crc32(header) != crc
                    or struct.unpack_from("<QQ", header, 24) != (location, other)):
                raise ValueError("bad GPT header")
            table, count, width, checksum = struct.unpack_from("<QIII", header, 72)
            if (count, width) != (128, 128) or table != (2 if location == 1 else last - 16384 // sector):
                raise ValueError("unexpected GPT layout")
            stream.seek(table * sector)
            entries = stream.read(count * width)
            if zlib.crc32(entries) != checksum or (primary is not None and primary != entries):
                raise ValueError("GPT copies differ")
            primary = entries
        index = int(partition == "gap")
        start, end = struct.unpack_from("<QQ", primary, index * 128 + 32)
        if (start * sector != (index + 1) * 1024**2 or (end + 1 - start) * sector != size
                or any(primary[(index + 1) * 128:])):
            raise ValueError("unexpected installed extent")
        if index:
            stream.seek(1024**2)
            if stream.read(4096) != b"Z" * 4096:
                raise ValueError("existing partition changed")
        return start * sector


def verify(source: Path, volume: Path) -> None:
    """The installed group metadata differs, but the complete desktop must match."""
    from rootfs_policy import Ext4
    seed = Ext4(source.read_bytes(), journalled=True)
    installed = Ext4(volume.read_bytes(), journalled=True)
    paths = seed.paths()
    if installed.paths() != paths:
        raise ValueError("installed file inventory differs from the desktop")
    for name, number in paths.items():
        if (seed.metadata(number) != installed.metadata(number)
                or seed.contents(number) != installed.contents(number)):
            raise ValueError(f"installed file differs from the desktop: {name}")


def live(tree: Path, image: Path) -> None:
    pack(image, tree / "boot/desktop")
    (tree / "etc/okgui/first").unlink()
    (tree / "etc/okgui/offline").unlink(missing_ok=True)
    (tree / "disk").mkdir()
    (tree / "usr/share/applications/installer.desktop").write_bytes(
        (ROOT / "apps/gui/installer/installer.desktop").read_bytes())


def mark(image: Path) -> None:
    with image.open("r+b") as stream:
        boot = stream.read(BLOCK)
        if boot[:512] != bytes(512) or boot[1080:1082] != b"\x53\xef":
            raise ValueError("invalid live volume")
        stream.seek(0)
        stream.write(b"OK-LIVE-1\0")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("prepare", "live", "mark"))
    parser.add_argument("--tree", type=Path)
    parser.add_argument("--image", type=Path)
    args = parser.parse_args()
    if args.action == "prepare":
        prepare(args.tree)
    elif args.action == "live":
        live(args.tree, args.image)
    else:
        mark(args.image)
