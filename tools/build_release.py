#!/usr/bin/env python3
"""The files of a release that people download (docs/RELEASES.md).

  package  one architecture: kernel, disk, start scripts, licences and a
           README in ObfuscationOS-VERSION-ARCH.zip
  sources  what they were built from: both repositories at their commits and
           the pinned archives of ports/, in ObfuscationOS-VERSION-sources.tar
  sums     SHA256SUMS over all of them

The disk is the image `rootfs-product`: the desktop without the test programs.
The start scripts run the very machine scripts/test_desktop_workflow.py tests.
Equal inputs give equal bytes.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tarfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools")]
from qemu_desktop import desktop_command  # noqa: E402
from stage_rootfs import VERSION  # noqa: E402

ARCHES = {"x86_64": "x86_64", "i386": "i386", "aarch64": "aarch64", "arm32": "arm", "rv64": "riscv64", "rv32": "riscv32",
          "loongarch64": "loongarch64", "mips": "mips", "mips64": "mips64", "ppc": "ppc"}
PORTS = ("musl", "busybox", "wayland", "wayland-protocols", "pixman", "libxkbcommon", "xkeyboard-config", "freetype",
         "harfbuzz", "noto-sans", "noto-sans-mono-cjk", "unihan", "jieba")
EPOCH = (2026, 1, 1, 0, 0, 0)
REPOSITORIES = {"kernel": "https://github.com/ObfuscationProject/ObfuscationKernel",
                "os": "https://github.com/ObfuscationProject/ObfuscationOS"}
NOTICE = re.compile(r"[^/]+/(COPYING|COPYRIGHT|LICENSE)[^/]*")


def port(name: str) -> dict:
    return json.loads((ROOT / "ports" / name / "port.json").read_text())


def pinned(archives: Path, name: str) -> bytes:
    """A port's archive, only when it is the one its descriptor pins."""
    record = port(name)
    data = (archives / record["archive"]).read_bytes()
    if hashlib.sha256(data).hexdigest() != record["sha256"]:
        raise SystemExit(f"{record['archive']} is not the archive ports/{name} pins")
    return data


def licences(archives: Path) -> dict[str, bytes]:
    found = {"ObfuscationOS/LICENSE": (ROOT / "LICENSE").read_bytes()}
    for name in PORTS:
        kept = ROOT / "ports" / name / "LICENSE"
        if kept.is_file():
            found[f"{name}/LICENSE"] = kept.read_bytes()
            continue
        with tarfile.open(fileobj=io.BytesIO(pinned(archives, name))) as archive:
            for member in archive:
                if member.isfile() and NOTICE.fullmatch(member.name):
                    found[f"{name}/{Path(member.name).name}"] = archive.extractfile(member).read()
        if not any(item.startswith(name + "/") for item in found):
            raise SystemExit(f"no licence found in the archive of ports/{name}")
    return found


def machine(arch: str, network: bool) -> list[str]:
    """The tested machine, with paths beside the script and only what QEMU has
    on every host: its own display and its own source of random numbers."""
    command = desktop_command(Path(f"qemu-system-{ARCHES[arch]}"), arch, Path("kernel.bin"), Path("disk.img"),
                              network="user" if network else None, restart=True)
    at = command.index("-display")
    del command[at:at + 2]
    return [re.sub(r"^rng-random,id=(\w+),filename=.*", r"rng-builtin,id=\1", item) for item in command]


def start_sh(arch: str) -> str:
    qemu, *with_network = machine(arch, True)
    without = machine(arch, False)[1:]
    return f"""#!/bin/sh
# Starts ObfuscationOS {VERSION} for {arch} in a QEMU window. Arguments go to QEMU.
# QEMU=/path/to/{qemu} chooses another QEMU.
cd "$(dirname "$0")" || exit 1
QEMU=${{QEMU:-{qemu}}}
if ! command -v "$QEMU" >/dev/null; then
    echo "$QEMU is not installed (see README.txt)." >&2
    exit 1
fi
if "$QEMU" -netdev help 2>&1 | grep -qx user; then
    exec "$QEMU" {shlex.join(with_network)} "$@"
fi
echo "This QEMU has no user networking: the machine starts without a network."
exec "$QEMU" {shlex.join(without)} "$@"
"""


def start_cmd(arch: str) -> str:
    qemu, *arguments = machine(arch, True)
    if any(re.search(r'[\s"%^&|<>!]', item) for item in arguments):
        raise SystemExit("a QEMU argument needs quoting in start.cmd")
    lines = [
        "@echo off",
        f"rem Starts ObfuscationOS {VERSION} for {arch} in a QEMU window. Arguments go to QEMU.",
        'cd /d "%~dp0"',
        f'if not defined QEMU if exist "%ProgramFiles%\\qemu\\{qemu}.exe" set "QEMU=%ProgramFiles%\\qemu\\{qemu}.exe"',
        f'if not defined QEMU set "QEMU={qemu}.exe"',
        f'"%QEMU%" {" ".join(arguments)} %*',
        "if errorlevel 1 pause",
    ]
    return "\r\n".join(lines) + "\r\n"


def readme(arch: str, commits: dict[str, str], qemu_version: str) -> str:
    text = (ROOT / "config/release-readme.txt").read_text(encoding="utf-8")
    values = {"VERSION": VERSION, "ARCH": arch, "QEMU": f"qemu-system-{ARCHES[arch]}", "QEMU_VERSION": qemu_version,
              "KERNEL": f"{REPOSITORIES['kernel']}/tree/{commits['kernel']}",
              "OS": f"{REPOSITORIES['os']}/tree/{commits['os']}"}
    for name, value in values.items():
        text = text.replace(f"@{name}@", value)
    if left := re.search(r"@[A-Z_]+@", text):
        raise SystemExit(f"config/release-readme.txt: unknown field {left[0]}")
    return text


def sources_list() -> str:
    rows = ["Third-party software in this package, unmodified except for the patches in ports/ of the ObfuscationOS source:", ""]
    for name in PORTS:
        record = port(name)
        rows += [f"{record['name']} {record['version']} ({record['license']})", f"  {record['url']}",
                 f"  sha256 {record['sha256']}"]
    rows += ["", "The programs also contain parts of GCC's runtime libraries (GPL-3.0-or-later with the GCC Runtime",
             "Library Exception).", ""]
    return "\n".join(rows)


def commit(value: str) -> str:
    if not re.fullmatch(r"[0-9a-f]{40}", value):
        raise argparse.ArgumentTypeError("a full commit id is 40 hexadecimal digits")
    return value


def package(args: argparse.Namespace) -> Path:
    top = f"ObfuscationOS-{VERSION}-{args.arch}"
    commits = {"kernel": args.kernel_commit, "os": args.os_commit}
    text = {"README.txt": readme(args.arch, commits, args.qemu_version), "start.sh": start_sh(args.arch),
            "start.cmd": start_cmd(args.arch), "SOURCES.txt": sources_list()}
    files = {name: value.encode() for name, value in text.items()}
    files |= {f"LICENSES/{name}": value for name, value in licences(args.archives).items()}
    files |= {"kernel.bin": args.kernel.read_bytes(), "disk.img": args.rootfs.read_bytes()}
    out = args.out / f"{top}.zip"
    with zipfile.ZipFile(out, "x", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for name in sorted(files):
            entry = zipfile.ZipInfo(f"{top}/{name}", EPOCH)
            entry.create_system = 3
            entry.compress_type = zipfile.ZIP_DEFLATED
            entry.external_attr = (0o100755 if name == "start.sh" else 0o100644) << 16
            archive.writestr(entry, files[name])
    return out


def sources(args: argparse.Namespace) -> Path:
    out = args.out / f"ObfuscationOS-{VERSION}-sources.tar"
    top = f"ObfuscationOS-{VERSION}-sources"
    members = {}
    for label, repository, revision in (("ObfuscationKernel", args.kernel_repo, args.kernel_commit),
                                        ("ObfuscationOS", ROOT, args.os_commit)):
        members[f"{label}-{revision[:12]}.tar"] = subprocess.run(
            ["git", "-C", str(repository), "archive", "--format=tar", f"--prefix={label}/", revision],
            check=True, stdout=subprocess.PIPE).stdout
    for name in PORTS:
        members[f"ports/{port(name)['archive']}"] = pinned(args.archives, name)
    with tarfile.open(out, "x", format=tarfile.PAX_FORMAT) as archive:
        for name in sorted(members):
            entry = tarfile.TarInfo(f"{top}/{name}")
            entry.size, entry.mode, entry.mtime = len(members[name]), 0o644, 1767225600
            archive.addfile(entry, io.BytesIO(members[name]))
    return out


def sums(directory: Path) -> Path:
    files = sorted(path for path in directory.iterdir() if path.name.startswith(f"ObfuscationOS-{VERSION}-"))
    if not files:
        raise SystemExit(f"no package of {VERSION} in {directory}")
    out = directory / "SHA256SUMS"
    out.write_text("".join(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}\n" for path in files))
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser("package")
    one.add_argument("--arch", required=True, choices=sorted(ARCHES))
    one.add_argument("--kernel", required=True, type=Path, help="distro/kernel.bin")
    one.add_argument("--rootfs", required=True, type=Path, help="rootfs.product.img")
    one.add_argument("--qemu-version", required=True, help="The QEMU version the package was tested with")
    source = commands.add_parser("sources")
    source.add_argument("--kernel-repo", required=True, type=Path)
    for command in (one, source):
        command.add_argument("--archives", required=True, type=Path, help="tools/ports.py fetch --dir")
        command.add_argument("--kernel-commit", required=True, type=commit)
        command.add_argument("--os-commit", required=True, type=commit)
    total = commands.add_parser("sums")
    for command in (one, source, total):
        command.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    if args.command != "sums":
        args.out.mkdir(parents=True, exist_ok=True)
    made = sums(args.out) if args.command == "sums" else package(args) if args.command == "package" else sources(args)
    print(f"[release] {made} {made.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
