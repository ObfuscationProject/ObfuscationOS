#!/usr/bin/env python3
"""Account for staged regular files, OKPKG contents and writable ELF loads."""
import argparse
from collections import Counter, defaultdict
import hashlib
import os
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import okpkg  # noqa: E402

BOOT = set("init pkg getty login devd logd seatd sessiond timed resolved netd admind audiod setupd".split())
DISPLAY = set("window-compositor compositor greeter desktop shell wlgreeter wldesktop wlime pinyin".split())


def elf(data):
    wide = data[4] == 2
    endian = "<" if data[5] == 1 else ">"

    def unpack(fmt, pos):
        return struct.unpack_from(endian + fmt, data, pos)

    ph, sh, _, _, ps, pn, ss, sn, strings = unpack("QQI6H" if wide else "III6H", 32 if wide else 28)
    initialized, loads = [], []
    for i in range(pn):
        if wide:
            kind, flags, _, addr, _, file, memory = unpack("II5Q", ph + i * ps)
        else:
            kind, _, addr, _, file, memory, flags = unpack("7I", ph + i * ps)
        if kind == 1 and flags & 2 and memory:
            if file:
                initialized.append((addr // 4096, (addr + file + 4095) // 4096))
            loads.append((addr // 4096, (addr + memory + 4095) // 4096))

    def pages(intervals):
        total = end = 0
        for a, b in sorted(intervals):
            total += max(0, b - max(end, a))
            end = max(b, end)
        return total

    def section(index):
        return unpack("II4Q" if wide else "6I", sh + index * ss)

    debug = symbols = code = constants = writable = 0
    if sn:
        names = section(strings)[4]
        for i in range(sn):
            start, kind, flags, _, _, size = section(i)
            name = data[names+start:data.index(b"\0", names+start)]
            if kind == 8:  # SHT_NOBITS
                continue
            if name.startswith((b".debug", b".zdebug", b".gnu_debug", b".stab")):
                debug += size
            elif name in (b".symtab", b".strtab"):
                symbols += size
            elif flags & 2:
                if flags & 4:
                    code += size
                elif flags & 1:
                    writable += size
                else:
                    constants += size
    return pages(initialized), pages(loads) - pages(initialized), code, constants, writable, debug, symbols


def part(path):
    name = path.name
    if name in BOOT:
        return "startup"
    if name in DISPLAY:
        return "desktop"
    if name.startswith("wl") or name == "wayland-bridge":
        return "applications"
    if name in ("busybox", "vim") or "vim" in path.parts:
        return name if name == "busybox" else "vim"
    if name.endswith(okpkg.EXTENSION):
        return "archives"
    if "bin" in path.parts or "sbin" in path.parts:
        return "other-programs"
    if "desktop-apps" in path.parts:
        return "help" if name.startswith("guide-") else "samples"
    for kind in ("licenses", "fonts", "applications", "icons", "xkb", "samples", "help", "doc", "etc", "var"):
        if kind in path.parts:
            return kind if kind != "applications" else "launchers"
    return "dictionary" if name == "pinyin.dat" else "other"


def files(root):
    if root.is_file():
        yield Path(root.name), root
        return
    for directory, _, names in os.walk(root, onerror=lambda e: sys.exit(str(e))):
        for name in sorted(names):
            path = Path(directory) / name
            if not path.is_symlink() and path.is_file():
                yield path.relative_to(root), path


def inventory(root):
    totals, groups, copies = Counter(), defaultdict(Counter), defaultdict(list)
    print(f"\n{root}\nfile_bytes data_pg bss_pg code_B ro_B rw_B debug_B symbols_B file")
    def record(path, data, label, owner):
        groups[owner][part(path)] += len(data)
        if data:
            copies[(len(data), hashlib.sha256(data).digest())].append(label)
        if data.startswith(b"\x7fELF"):
            fields = elf(data)
            print(len(data), *fields, label)
            totals.update(dict(zip(("code", "readonly", "writable", "debug", "symbols"), fields[2:])))
        else:
            print(len(data), "-", "-", "-", "-", "-", "-", "-", label)

    for path, source in sorted(files(root)):
        data = source.read_bytes()
        record(path, data, str(path), "root")
        if path.suffix == okpkg.EXTENSION:
            payload = 0
            for entry in okpkg.parse(data)["entries"]:
                if entry["kind"] == "file":
                    member = Path(entry["path"])
                    record(member, entry["data"], f"{path}!{member}", str(path))
                    payload += entry["size"]
            groups[str(path)]["metadata"] += len(data) - payload
    for name, group in groups.items():
        print(f"Part bytes {name} total={sum(group.values())}", *(f"{k}={v}" for k, v in group.most_common()))
    print("ELF section bytes including archive members", *(f"{k}={v}" for k, v in totals.items()))
    for (size, _), labels in sorted(copies.items(), reverse=True):
        if len(labels) > 1:
            print("Identical bytes", size, *labels)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("roots", nargs="+", type=Path, help="staged tree, package repository or individual file")
    parser.add_argument("--image", type=Path, action="append", default=[], help="also show container length")
    args = parser.parse_args()
    for root in args.roots:
        inventory(root)
    for image in args.image:
        print("Image bytes", image.stat().st_size, image)


if __name__ == "__main__":
    main()
