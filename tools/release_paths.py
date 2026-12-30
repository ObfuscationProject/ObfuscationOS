"""Check release bytes, including the two uncompressed Git archives."""
import os
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]

# Account paths, the native notes command and removable disks in the guest.
IMAGE_STRINGS = {
    "kernel.bin": (b"/home/user\0",),
    "disk.img": (b"/home/\0", b"/home/live\0", b"/media/\0", b"/media/.", b"/media/%s\0", b"/media/usb0",
                 b"/home/notes.txt\0", b"/home/notes.txt (persistent when booted with ext4)\0",
                 b"/home/wiki/Configuration#%E5%8C%85%E5%90%AB\n"),
}


def check_paths(name: str, data: bytes, paths=(), *, source=False) -> None:
    def reject(offset):
        raise SystemExit(f"{name} contains a build directory path at byte {offset}")

    known = {os.fsencode(path) for path in (*paths, ROOT)}
    if source:
        known.add(os.fsencode(Path.home()) + b"/")
    for path in known:
        pos = data.find(path)
        if pos >= 0:
            reject(pos)
    # Sources and their tests name guest paths of every shape; only this
    # machine's own directories are wrong there.
    if source:
        return
    for prefix in (b"/home/", b"/media/", b"/Users/"):
        pos = data.find(prefix)
        while pos >= 0:
            if not data.startswith(IMAGE_STRINGS.get(name, ()), pos):
                reject(pos)
            pos = data.find(prefix, pos + 1)
    # Look for a drive at a string boundary, not the end of a URI scheme
    # or a chance three-byte sequence in compressed data. The pointer
    # 0x402f3a58 is "X:/@" in memory; no build directory is that short.
    for match in re.finditer(rb":[/\\]", data):
        pos = match.start() - 1
        if pos < 0 or not data[pos:pos + 1].isalpha():
            continue
        if pos and data[pos - 1] not in b"""\0 \t\r\n'"=([:""" and data[pos - 2:pos] not in (b"-I", b"-L"):
            continue
        # Literal examples in Vim help and patterns in syntax/vim.vim.
        if name == "disk.img" and data.startswith((
                b"c:\\TMP, c:\\TEMP\n", b"c:\\TEMP\nFor MS-Windows", br"c:\\\\temp  file" + b"\n",
                b"C:/bar\n<", b"C:/bar directory,", br"c:\\tmp" + b"\t(for Win32)", br"g:\)\=\h\w*",
                br"g:\)\=\%(\h\w*#"), pos):
            continue
        tail = data[pos + 3:pos + 259].decode("utf-8", "replace")
        if re.match(r"""[^:\ufffd\x00-\x1f]{3,}(?:[\0 \t\r\n"']|$)""", tail):
            reject(pos)
