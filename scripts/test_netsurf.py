#!/usr/bin/env python3
"""Exercise a signed native NetSurf seed on a disposable desktop disk."""

import argparse
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import time
import zlib

import test_desktop_workflow as day
from static_elf import inspect_static_elf


def jpeg(progressive):
    """Two rows of contrasting grey tiles. One DC coefficient per 8x8 block."""
    def segment(marker, content):
        return struct.pack(">BBH", 255, marker, len(content) + 2) + content

    def pack(bits):
        bits += "1" * (-len(bits) % 8)
        return int(bits, 2).to_bytes(len(bits) // 8, "big").replace(b"\xff", b"\xff\0")

    # A step of eight makes the DC coefficient equal to the sample minus 128.
    quant = segment(219, b"\0" + bytes([8]) * 64)
    frame = segment(194 if progressive else 192, bytes([8, 0, 40, 0, 80, 1, 1, 17, 0]))
    # Two-bit DC codes for differences of magnitude 0, 7 and 8 bits. AC has only EOB.
    tables = segment(196, bytes([0, 0, 3] + [0] * 14 + [0, 7, 8, 16, 1] + [0] * 15 + [0]))
    values = [64 if (i % 10 < 5) ^ (10 <= i < 40) ^ progressive else -64 for i in range(50)]
    bits = ""
    for sample, prev in zip(values, [0] + values):
        delta = sample - prev
        n = abs(delta).bit_length()
        bits += {0: "00", 7: "01", 8: "10"}[n]
        if n:
            bits += format(delta if delta > 0 else (1 << n) - 1 + delta, f"0{n}b")
        if not progressive:
            bits += "0"
    scan = segment(218, bytes([1, 1, 0, 0, 0 if progressive else 63, 0])) + pack(bits)
    if progressive:
        scan += segment(218, bytes([1, 1, 0, 1, 63, 0])) + pack("0" * 50)
    return b"\xff\xd8" + quant + frame + tables + scan + b"\xff\xd9"


def fixture(disk, site, arch="x86_64"):
    """Only the test VM gets the short-lived CA and leaf key."""
    directory = disk.parent
    inspect_static_elf(site.read_bytes(), arch)
    for name in ("test", "site"):
        args = ["openssl", "req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                "-nodes", "-keyout", name + ".key"]
        if name == "test":
            args += ["-subj", "/CN=Browser test", "-x509", "-days", "2", "-addext",
                     "basicConstraints=critical,CA:true", "-out", "test.pem"]
        else:
            args += ["-subj", "/CN=localhost", "-out", "site.csr"]
        subprocess.run(args, cwd=directory, check=True)
    (directory / "extensions").write_text("subjectAltName=DNS:localhost\nextendedKeyUsage=serverAuth\n")
    subprocess.run(["openssl", "x509", "-req", "-days", "2", "-in", "site.csr", "-CA", "test.pem",
                    "-CAkey", "test.key", "-extfile", "extensions", "-out", "site.pem"], cwd=directory, check=True)

    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    blue, green = bytes((19, 80, 130)), bytes((32, 172, 133))
    pixels = b"".join(b"\0" + (blue if abs(y - 23) > 8 else green) * 120 + blue * 10 + green * 38
                      for y in range(46))
    header = struct.pack(">IIBBBBB", 168, 46, 8, 2, 0, 0, 0)
    (directory / "site.png").write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                                         + chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b""))
    shutil.copyfile(site, directory / "site")
    files = ["/bin/site", "/etc/test.pem", "/etc/site.pem", "/etc/site.key", "/etc/site.png"]
    for name, data in (("base", jpeg(False)), ("progressive", jpeg(True)), ("damaged", jpeg(False)[:30])):
        (directory / (name + ".jpg")).write_bytes(data)
        files.append("/etc/" + name + ".jpg")
    commands = "".join(f"write {Path(path).name} {path}\n" for path in files)
    commands += ("set_inode_field /bin/site mode 0100755\nset_inode_field /etc/site.key mode 0100600\n"
                 "set_inode_field /etc/site.key uid 1000\n")
    subprocess.run(["debugfs", "-w", "-f", "-", disk], cwd=directory, input=commands, text=True, check=True)
    for path in files:
        if day.on_disk(disk, path) != (directory / Path(path).name).read_bytes():
            raise RuntimeError(f"failed to stage {path}")


def install(g):
    day.output(g, "test ! -e /usr/pkg/bin/wayland-bridge && echo native-only", "^native-only", "no bridge")
    g.type("admin pkg install netsurf\n", "terminal")
    day.admin_password(g, 1, day.PASSWORD)
    day.output(g, None, "^Installed netsurf ", "netsurf installed")
    day.output(g, "pkg verify netsurf", "^netsurf .*: ok", "netsurf verified")
    g.picture("install")


def window(g):
    identifier = "org.netsurf.browser".encode().hex()
    number = re.search(rf" (\d+):\d+:{identifier}:", g.state())[1]
    frame = day.ds.NATIVE_FRAME.findall(g.text())[-1]
    return tuple(map(int, re.search(rf"(?:^|;){number}:(-?\d+),(-?\d+),(\d+)x(\d+)", frame).groups()))


def check_images(dump, x, y):
    """Sample the centre of every JPEG block relative to the adjacent PNG."""
    width, height, pixels = day.shell.read_ppm(dump)
    for row in range(y, min(height, y + 160)):
        offset = row * width * 3
        start = pixels.find(bytes((19, 80, 130)) * 130, offset + x * 3, offset + width * 3)
        if start >= 0:
            break
    else:
        raise RuntimeError("PNG colour strip missing")
    for image, label in enumerate(("baseline", "progressive")):
        for by in range(5):
            for bx in range(10):
                pos = start + 3 * ((by * 8 + 4) * width + 168 + image * 80 + bx * 8 + 4)
                value = 192 if (bx < 5) ^ (1 <= by <= 3) ^ bool(image) else 64
                if pixels[pos:pos + 3] != bytes([value] * 3):
                    raise RuntimeError(f"{label} JPEG block {bx},{by} mismatch")


def exercise(g):
    def wait(seconds):
        until = time.monotonic() + seconds
        while time.monotonic() < until:
            g.pump(0.1)

    def keys(text):
        for key, shifted in day.ds.key_strokes(text):
            g.tap(key, "shift" if shifted else None)
            wait(0.9)

    def shortcut(key):
        g.tap(key, "ctrl")
        wait(1.5)

    def focus(dx, dy):
        g.click(x + dx, y + dy)
        wait(2)

    def button(name, down):
        event = {"type": "btn", "data": {"button": name, "down": down}}
        g.qmp.command("input-send-event", device="gpu0", events=[event])

    day.output(g, "site &", "Test site ready", "loopback server")
    g.type("netsurf --ca_bundle=/etc/test.pem\n", "terminal")
    g.until_tasks(lambda tasks: ("org.netsurf.browser", 1) in tasks, "NetSurf focused")
    wait(3)
    g.picture("welcome")
    x, y, width, height = window(g)
    focus(240, 13)
    shortcut("u")
    keys("http://127.0.0.1:8080/")
    shortcut("c")
    shortcut("u")
    g.picture("cleared")
    shortcut("v")
    g.picture("address")
    g.tap("ret")
    for path in ("style.css", "image.png", "base.jpg", "progressive.jpg", "damaged.jpg"):
        day.output(g, None, "GET /" + re.escape(path) + " cookie", "HTTP " + path)
    wait(3)
    check_images(g.picture("http"), x, y)
    focus(80, 240)
    keys("Test 42")
    shortcut("spc")
    keys("nihao")
    wait(1)
    g.picture("preedit")
    g.tap("spc")
    wait(1)
    shortcut("spc")
    wait(1)
    g.picture("form")
    shortcut("a")
    shortcut("x")
    g.picture("cut")
    shortcut("v")
    g.picture("form-paste")
    g.click(x + 360, y + 240)
    day.output(g, None, r"GET /\?q=Test\+42%E4%BD%A0%E5%A5%BD cookie", "UTF-8 pinyin commit")
    wait(3)
    g.picture("submitted")
    g.move(x + 32, y + 194)
    wait(1)
    button("left", True)
    wait(0.6)
    g.move(x + 67, y + 194)
    wait(0.6)
    g.move(x + 167, y + 194)
    wait(0.6)
    button("left", False)
    wait(1)
    shortcut("c")
    focus(240, 13)
    shortcut("u")
    shortcut("v")
    g.picture("page-copy")
    shortcut("u")
    shortcut("spc")
    keys("nihao")
    g.picture("url-preedit")
    g.tap("spc")
    wait(2)
    g.picture("url-commit")
    # Keep Chinese mode active. A password field should get the raw letters.
    focus(80, 366)
    keys("nihao")
    g.picture("password")
    focus(240, 13)
    shortcut("spc")
    g.click(x + 120, y + 282)
    day.output(g, None, "GET /secure", "trusted TLS request")
    wait(5)
    g.picture("https")
    g.move(x + 400, y + 370)
    for way in ("down", "up"):
        for _ in range(4):
            button("wheel-" + way, True)
            button("wheel-" + way, False)
            wait(0.4)
        g.picture("wheel" if way == "down" else "top")
    g.click(x + 120, y + 322)
    day.output(g, None, "Handshake stopped", "TLS name mismatch")
    wait(3)
    g.picture("refused")
    if b"GET /wrong" in day.spoken(g):
        raise RuntimeError("wrong-name TLS request reached HTTP")
    g.move(x + width + 3, y + height + 3)
    wait(0.5)
    button("left", True)
    wait(0.5)
    g.move(x + width - 117, y + height - 77)
    wait(1)
    button("left", False)
    wait(3)
    g.picture("resize")
    left, top, w, h = window(g)
    if w >= width or h >= height:
        raise RuntimeError(f"resize did not shrink the window, got {w}x{h}")
    g.click(left + w - 16, top - 14)
    g.until_tasks(lambda tasks: tasks == [("org.obfuscationos.terminal", 1)], "closed")
    day.output(g, "echo status=$?", "^status=0", "normal exit")
    day.output(g, "test -s .netsurf/Cookies && du -s .netsurf/Cache", r"[0-9]+\s+\.netsurf/Cache", "profile")
    g.picture("profile")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("qemu", "kernel", "rootfs", "reference", "site", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    parser.set_defaults(clock_offset=0, size="1024x768", memory="1024M", timeout=1800, smp=1)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True)
    with tempfile.TemporaryDirectory(dir=out) as directory:
        disk = Path(directory) / "desktop.img"
        shutil.copyfile(args.rootfs, disk)
        day.ds.enable_reports(disk)
        fixture(disk, args.site.resolve(), args.arch)
        guest = day.Guest(args, disk, Path(directory) / "qmp.sock", out, "netsurf")
        try:
            day.gate.account(guest)
            day.gate.desktop(guest, 1)
            day.started(guest, "terminal", "OK_TERM")
            install(guest)
            exercise(guest)
            guest.powered_off()
        finally:
            guest.stop()
        day.clean(disk, out, "netsurf")
    print("Review the PNGs for page contents, the certificate refusal and reflow.")


if __name__ == "__main__":
    main()
