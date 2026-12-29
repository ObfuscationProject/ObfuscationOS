#!/usr/bin/env python3
"""Build real GNU nano twice in fresh Linux mount namespaces. See docs/STORE.md."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import ctypes
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def walk_error(error):
    raise error


def checkout_decoy(directory):
    """Expose the checkout's names, never source contents or symlink targets."""
    mirror = directory / "checkout"

    for parent, dirs, files in os.walk(ROOT, onerror=walk_error):
        if Path(parent) == directory:
            dirs.clear()
            continue
        if Path(parent) == ROOT:
            dirs[:] = [name for name in dirs if name not in (".codex-tmp", ".git")]
        target = mirror / Path(parent).relative_to(ROOT)
        target.mkdir()
        for name in files:
            (target / name).touch()
    return mirror


@contextmanager
def watch_checkout(mirror):
    """Watch the private mount, independent of other processes using the real checkout."""
    libc = ctypes.CDLL(None, use_errno=True)
    fd = libc.inotify_init1(os.O_NONBLOCK | os.O_CLOEXEC)
    if fd < 0:
        raise OSError(ctypes.get_errno(), "inotify_init1")
    watches = {}

    def opened():
        try:
            event = os.read(fd, 65536)
        except BlockingIOError:
            return None
        wd, _, _, size = struct.unpack_from("iIII", event)
        if wd not in watches:
            raise RuntimeError("lost checkout open events")
        return watches[wd] / os.fsdecode(event[16:16 + size].rstrip(b"\0"))

    try:
        # Walk bottom up so the walk itself cannot trigger an already installed watch.
        for directory, _, _ in os.walk(mirror, topdown=False, onerror=walk_error):
            wd = libc.inotify_add_watch(fd, os.fsencode(directory), 0x20)  # IN_OPEN
            if wd < 0:
                raise OSError(ctypes.get_errno(), directory)
            watches[wd] = ROOT / Path(directory).relative_to(mirror)
        (mirror / "tools/app_sdk.py").read_bytes()
        if opened() != ROOT / "tools/app_sdk.py":
            raise RuntimeError("checkout open detection failed its control")
        yield
        path = opened()
        if path is not None:
            raise RuntimeError(f"isolated build opened a checkout path: {path}")
    finally:
        os.close(fd)


BUILD = r"""
test -f "$1/AGENTS.md"
test ! -s "$1/AGENTS.md"
tar -xf /inputs/sdk.tar
export OK_APP_SDK="$PWD/app-sdk" ARCHIVES=/inputs
export PATH="$OK_APP_SDK/bin:$PATH" HOME="$PWD" TMPDIR=/tmp
cp -R "$OK_APP_SDK/sdk/templates/repository" project
cd project
cp "$OK_APP_SDK/examples/sdk-store/nano/"* .
./build.sh
out="build/$OK_APP_ARCH/$OK_APP_MODE"
set -- "$out"/repo/*
test "$#" = 1
oksdk check-package "$1" --record "$out/records/${1##*/}.json"
python3 -IB "$OK_APP_SDK/tools/okpkg.py" inspect "$1"
oksdk repo build --serial 1
oksdk keygen keys
oksdk sign --key keys/signing.key
oksdk repo check --pub keys/signing.pub
"""


def build(args, work, mount, manifest, inputs, mirror):
    mode = manifest["mode"]
    (work / "tmp").mkdir()
    command = ["bwrap", "--die-with-parent", "--new-session", "--unshare-pid", "--unshare-ipc", "--unshare-uts",
               "--dev", "/dev", "--proc", "/proc", "--ro-bind", str(args.toolchain.resolve()), "/tc",
               "--ro-bind", str(mirror), str(ROOT),
               "--bind", str(work / "tmp"), "/tmp", "--bind", str(work), mount, "--chdir", mount]
    for path in ("/usr", "/bin", "/lib", "/lib64", "/etc"):
        if Path(path).is_dir():
            command.extend(["--ro-bind", path, path])
    for name, path in inputs.items():
        command.extend(["--ro-bind", str(path.resolve()), "/inputs/" + name])
    command.extend(["/bin/sh", "-ec", BUILD, "nano", str(ROOT)])
    env = dict(PATH="/usr/bin:/bin", LC_ALL="C", OK_APP_TOOLCHAIN="/tc", OK_APP_ARCH="x86_64",
               OK_APP_MODE=mode, OK_APP_SHA256=args.manifest_pin, OK_APP_TARGET_RELEASE=manifest["target_release"])
    log = work / "build.log"
    with log.open("wb") as stream, watch_checkout(mirror):
        result = subprocess.run(command, cwd=work, env=env, stdin=subprocess.DEVNULL,
                                stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(log.read_text(errors="replace")[-4000:])
    out = work / "project/build/x86_64" / mode
    record, = (out / "records").glob("*.json")
    blob = (out / "repo" / record.stem).read_bytes()
    if hashlib.sha256(blob).hexdigest() != json.loads(record.read_bytes())["sha256"]:
        raise RuntimeError("producer digest differs from package")
    for entry in ("bin/nano", "share/licenses/musl/COPYRIGHT", "share/licenses/nano/COPYING",
                  "share/licenses/nano/AUTHORS", "share/licenses/ncurses/COPYING",
                  *("share/terminfo/" + term[0] + "/" + term for term in
                    ("vt100", "xterm", "xterm-256color", "wlterm-256color"))):
        if f"file {entry} ".encode() not in blob:
            raise RuntimeError(f"missing package entry: {entry}")
    print(mount, record.stem, len(blob), hashlib.sha256(blob).hexdigest(), flush=True)
    return blob


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sdk-archive", "archives", "toolchain"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--sha256", required=True, help="trusted SDK tar SHA-256")
    args = parser.parse_args()
    if hashlib.sha256(args.sdk_archive.read_bytes()).hexdigest() != args.sha256:
        raise ValueError("SDK archive SHA-256 mismatch")
    with tarfile.open(args.sdk_archive) as archive:
        raw = archive.extractfile("app-sdk/manifest.json").read()
        recipe = json.load(archive.extractfile("app-sdk/examples/sdk-store/nano/app.json"))
    manifest = json.loads(raw)
    args.manifest_pin = hashlib.sha256(raw).hexdigest()
    if manifest["arch"] != "x86_64" or [p["name"] for p in recipe["archives"]] != ["nano", "ncurses"]:
        raise ValueError("expected x86_64 SDK and the nano and ncurses sources")
    inputs = {"sdk.tar": args.sdk_archive}
    for port in recipe["archives"]:
        name = port["archive"]
        if Path(name).name != name or name in inputs:
            raise ValueError("invalid archive name")
        inputs[name] = args.archives / name
    with tempfile.TemporaryDirectory() as tmp:
        mirror = checkout_decoy(Path(tmp).resolve())
        packages = []
        for mount in ("/work", "/different/build"):
            with tempfile.TemporaryDirectory(dir=tmp) as directory:
                packages.append(build(args, Path(directory).resolve(), mount, manifest, inputs, mirror))
    if packages[0] != packages[1]:
        raise RuntimeError("nano packages differ")
    print("Both isolated builds produced identical package bytes.")


if __name__ == "__main__":
    main()
