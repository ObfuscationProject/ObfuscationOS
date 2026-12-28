#!/usr/bin/env python3
"""Install the Python package in a guest and run programs with it (scope=hardware, QEMU).

  test_python_package.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img
                         --packages-build DIR --package python-V.okpkg --out DIR [--timeout T]

The rootfs is `rootfs-ext4` built with --packages_build. That build's throw-away
key signs a repository of the one package, which goes into the image together
with tests/python/checks.py. The guest installs Python, runs every check, and
after a power cut finds the interpreter again, verifies it and removes it.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools")]

import okpkg  # noqa: E402
from test_durable_ext4 import fsck  # noqa: E402
from test_packages import Guest  # noqa: E402

DISK_BYTES = 128 * 1024 * 1024
CHECKS = ROOT / "tests/python/checks.py"
RESULT = re.compile(r"^CHECK (\w+) ([\d.]+) (ok|FAIL)(?: (.*?))?\r?$", re.M)


def add_files(disk: Path, files: dict[str, Path]) -> None:
    """Write host files into the image; the parents of every path are new or exist already."""
    commands, made = [], set()
    for target, source in files.items():
        parts = target.strip("/").split("/")[:-1]
        for depth in range(1, len(parts) + 1):
            made.add("/" + "/".join(parts[:depth]))
        commands.append(f"write {source} {target}")
    script = "\n".join([*(f"mkdir {path}" for path in sorted(made)), *commands, ""])
    subprocess.run(["debugfs", "-w", "-f", "-", str(disk)], input=script, text=True, check=True, capture_output=True)
    for target, source in files.items():
        listed = subprocess.run(["debugfs", "-R", f"stat {target}", str(disk)], text=True, capture_output=True).stdout
        if f"Size: {source.stat().st_size}" not in listed:
            raise RuntimeError(f"{target} was not written into the image")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    for name in ("qemu", "kernel", "rootfs", "packages-build", "package", "out"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=600)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    version = okpkg.parse(args.package.read_bytes())["version"]
    summary = {"arch": args.arch, "scope": "hardware", "platform": "qemu", "python": version, "result": "fail"}
    with tempfile.TemporaryDirectory(prefix="ok-python-") as directory:
        disk, repo = Path(directory) / "disk.img", Path(directory) / "repo"
        shutil.copy2(args.rootfs, disk)
        # The image is as small as its files; the package needs room twice.
        with disk.open("r+b") as image:
            image.truncate(max(args.rootfs.stat().st_size, DISK_BYTES))
        subprocess.run(["resize2fs", str(disk)], check=True, capture_output=True)
        repo.mkdir()
        shutil.copyfile(args.package, repo / args.package.name)
        okpkg.write_index(repo, args.arch, 1, okpkg.read_secret(args.packages_build / "key/signing.key"))
        add_files(disk, {**{f"/srv/python/{path.name}": path for path in sorted(repo.iterdir())},
                         "/srv/checks.py": CHECKS})

        def boot(name: str, steps) -> None:
            guest = Guest(args, disk, args.out / f"{name}.log")
            started = time.monotonic()
            try:
                guest.boot()
                steps(guest)
                guest.run("sync", ["Filesystem synchronized"])
            finally:
                guest.kill()
                summary[f"{name}_seconds"] = round(time.monotonic() - started, 1)
            fsck(disk, name)

        def install(g: Guest) -> None:
            started = time.monotonic()
            g.run("pkg --records -r /srv/python install python", [f"OK_PKG op=install name=python version={version}"])
            summary["install_seconds"] = round(time.monotonic() - started, 1)
            g.run("python -c 'print(6 * 7)'", ["42"], ["Could not find", "Traceback"])
            started = time.monotonic()
            output = g.run("python3 /srv/checks.py", ["CHECKS passed="])
            summary["checks_seconds"] = round(time.monotonic() - started, 1)
            summary["checks"] = {name: state + (f" {detail}" if detail else "")
                                 for name, _, state, detail in RESULT.findall(output)}
            failed = {name: text for name, text in summary["checks"].items() if not text.startswith("ok")}
            if failed or f"CHECKS passed={len(summary['checks'])} failed=0" not in output:
                raise RuntimeError(f"checks failed: {failed}")

        def remove(g: Guest) -> None:
            g.run("python3 -c 'import json; print(json.dumps([1, 2]))'", ["[1, 2]"])
            g.run("pkg --records verify", [f"OK_PKG_VERIFY name=python version={version}", "result=ok"])
            g.run("pkg --records remove python", ["OK_PKG op=remove name=python"])
            g.run("python3 -c 'print(6 * 7)'", refused=["42\r\n"])

        try:
            boot("1-install", install)
            boot("2-reboot", remove)
            summary["result"] = "pass"
        except RuntimeError as error:
            summary["error"] = str(error)
        finally:
            (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    if summary["result"] != "pass":
        print(f"FAIL arch={args.arch}: {summary['error'][-1500:]}")
        return 1
    print(f"PASS scope=hardware arch={args.arch} python={version} checks={len(summary['checks'])} "
          f"install={summary['install_seconds']}s checks={summary['checks_seconds']}s reboot,verify,remove")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
