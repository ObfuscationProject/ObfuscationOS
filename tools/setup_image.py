#!/usr/bin/env python3
"""Compose a live desktop with the checked journalled desktop as its payload."""
import argparse
import hashlib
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
