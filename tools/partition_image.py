#!/usr/bin/env python3
"""Place whole filesystem images in Linux data partitions of a new raw disk."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import struct
import uuid
import zlib


def pack(out: Path, volumes: list[Path], scheme: str, sector: int, *, free_mib: int = 0) -> list[tuple[int, int]]:
    if scheme not in ("gpt", "mbr") or sector not in (512, 4096):
        raise ValueError("unsupported partition format or sector size")
    if not 1 <= len(volumes) <= (4 if scheme == "mbr" else 128):
        raise ValueError("invalid number of partitions")
    alignment = 1024 * 1024 // sector
    extents = []
    cursor = alignment
    for volume in volumes:
        size = volume.stat().st_size
        if not volume.is_file() or not size or size % sector:
            raise ValueError(f"{volume} must be a nonempty sector-aligned image")
        length = size // sector
        extents.append((cursor, length))
        cursor += (length + alignment - 1) // alignment * alignment
    if free_mib < 0:
        raise ValueError("negative free space")
    total = cursor + (1 + free_mib) * alignment
    boot = bytearray(sector)
    boot[510:512] = b"\x55\xaa"
    if scheme == "mbr" and total > 2**32:
        raise ValueError("disk exceeds MBR addressing")
    records = extents if scheme == "mbr" else [(1, min(total - 1, 0xffffffff))]
    for i, (start, length) in enumerate(records):
        struct.pack_into("<B3sB3sII", boot, 446 + 16 * i, 0, b"\xfe\xff\xff",
                         0x83 if scheme == "mbr" else 0xee, b"\xfe\xff\xff", start, length)
    with out.open("xb") as disk:
        disk.truncate(total * sector)
        disk.write(boot)
        if scheme == "gpt":
            disk_id = uuid.uuid4().bytes_le
            kind = uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4").bytes_le
            entries = bytearray(128 * 128)
            for index, (start, length) in enumerate(extents):
                struct.pack_into("<16s16sQQ", entries, index * 128, kind, uuid.uuid4().bytes_le,
                                 start, start + length - 1)
            pages = len(entries) // sector
            for location, alternate, table in ((1, total - 1, 2), (total - 1, 1, total - 1 - pages)):
                header = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0,
                                               location, alternate, 2 + pages, total - 2 - pages, disk_id,
                                               table, 128, 128, zlib.crc32(entries)))
                struct.pack_into("<I", header, 16, zlib.crc32(header))
                disk.seek(location * sector)
                disk.write(header)
                disk.seek(table * sector)
                disk.write(entries)
        for volume, (start, length) in zip(volumes, extents):
            disk.seek(start * sector)
            with volume.open("rb") as source:
                if source.seek(0, 2) != length * sector:
                    raise ValueError("input image size changed")
                source.seek(0)
                shutil.copyfileobj(source, disk)
            if disk.tell() != (start + length) * sector:
                raise ValueError("input image size changed")
    return extents


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--scheme", choices=("mbr", "gpt"), default="gpt")
    parser.add_argument("--sector-size", type=int, choices=(512, 4096), default=512)
    parser.add_argument("volumes", type=Path, nargs="+")
    args = parser.parse_args()
    try:
        layout = pack(args.out, args.volumes, args.scheme, args.sector_size)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    for number, (first, sectors) in enumerate(layout, 1):
        print(f"partition={number} first={first} sectors={sectors} bytes_per_sector={args.sector_size}")
