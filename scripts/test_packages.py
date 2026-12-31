#!/usr/bin/env python3
"""WT3.4 package gate on the journalled ext4 root (scope=hardware, QEMU).

  test_packages.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img
                   --out DIR [--timeout T]

The rootfs is `rootfs-ext4` built with --packages_build (tools/build_packages.py):
`pkg` in /bin, the trusted key in /etc/pkg/keys and the gate repositories in
/srv. Every boot types commands at the maintenance shell; a boot ends with
`sync` and a QEMU kill (a power cut after the sync), then `e2fsck -fn` must
be clean and debugfs must show the expected `cur`/`prev` links.

1. install: a repository whose index was modified (bad signature) and one
   whose package was modified (hash mismatch) are refused; greet 1.0 installs
   from /srv/repo1 (serial 1) and runs through /usr/pkg/bin/greet and by
   its bare name (oksh looks in /usr/pkg/bin after /bin).
2. reboot + update: greet 1.0 survived; `pkg upgrade` from /srv/repo2
   (serial 2) moves to 2.0, which adds the export greet-extra; replaying the
   older index (serial 1) is refused.
3. rollback: greet 2.0 survived; `pkg rollback greet` returns to 1.0 and
   removes greet-extra.
4. rollback persisted; a rollback (forward to 2.0) is interrupted before
   its commit point (`--fault prev`), and the boot is cut.
5. `pkg recover` undoes it (1.0); a rollback interrupted after the commit
   point (`--fault flip`) is cut.
6. `pkg recover` completes it (2.0); `pkg verify` re-hashes every file.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qemu_distro import command_for, storage_options  # noqa: E402
from test_durable_ext4 import storage_pattern, debugfs, fsck  # noqa: E402

PROMPT = b"oksh> "
GREET = "/usr/pkg/bin/greet"
EXTRA = "/usr/pkg/bin/greet-extra"


class Guest:
    def __init__(self, args, disk: Path, log: Path, *, qemu_args=()):
        self.args = args
        self.log = log
        self.serial = bytearray()
        self.transcript: list[dict] = []
        command = command_for(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, "none",
                              native_profile=args.arch == "ppc", storage=getattr(args, "storage", "virtio"))
        self.process = subprocess.Popen([*command, *qemu_args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT)

    def pump(self, timeout: float) -> None:
        readable, _, _ = select.select([self.process.stdout], [], [], timeout)
        if readable:
            chunk = os.read(self.process.stdout.fileno(), 65536)
            if not chunk:
                raise RuntimeError("guest exited")
            self.serial.extend(chunk)
            with self.log.open("ab") as log:  # readable while the guest runs
                log.write(chunk)
            if b"OK_TEST_FAIL " in self.serial or b"POSIX_CHECK failed:" in self.serial:
                raise RuntimeError("guest regression failed")

    def wait_for(self, predicate) -> None:
        deadline = time.monotonic() + self.args.timeout
        while not predicate():
            if time.monotonic() >= deadline:
                raise RuntimeError("guest timed out")
            self.pump(0.1)

    def boot(self) -> re.Match:
        self.wait_for(lambda: PROMPT in self.serial)
        match = storage_pattern(getattr(self.args, 'storage', 'virtio')).search(self.serial)
        if not match:
            raise RuntimeError("guest did not mount the journalled root with the durable writer")
        return match

    def run(self, command: str, expected: list[str] = (), refused: list[str] = ()) -> str:
        start = len(self.serial)
        self.process.stdin.write((command + "\n").encode())
        self.process.stdin.flush()
        self.wait_for(lambda: PROMPT in self.serial[start:])
        output = bytes(self.serial[start:]).decode(errors="replace")
        self.transcript.append({"command": command, "output": [line for line in output.splitlines()
                                                               if "OK_PKG" in line or "GREET_OK" in line or
                                                               "pkg: error" in line]})
        for text in expected:
            if text not in output:
                raise RuntimeError(f"{command!r}: expected {text!r} in:\n{output}")
        # Not in the kernel's reports: "controller_errors=0" is no error.
        printed = "\n".join(line for line in output.splitlines() if not re.match(r"OK_(?!PKG)", line))
        for text in refused:
            if text in printed:
                raise RuntimeError(f"{command!r}: unexpected {text!r} in:\n{output}")
        return output

    def kill(self) -> None:
        self.process.send_signal(signal.SIGKILL)
        self.process.wait()
        try:
            while True:
                chunk = os.read(self.process.stdout.fileno(), 65536)
                if not chunk:
                    break
                self.serial.extend(chunk)
        except OSError:
            pass
        self.log.write_bytes(bytes(self.serial))
        self.process.stdin.close()
        self.process.stdout.close()


def link(disk: Path, path: str) -> str | None:
    text = debugfs(disk, f"stat {path}")
    match = re.search(r'Fast link dest: "([^"]*)"', text)
    return match[1] if match else None


def greet(version: str) -> list[str]:
    return [f"GREET_OK version={version} command=greet"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=240)
    storage_options(parser, extras=False)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    summary = {"arch": args.arch, "scope": "hardware", "platform": "qemu", "boots": [], "result": "fail"}
    with tempfile.TemporaryDirectory(prefix="ok-packages-") as directory:
        disk = Path(directory) / "disk.img"
        shutil.copy2(args.rootfs, disk)
        if "has_journal" not in subprocess.run(["dumpe2fs", "-h", str(disk)], capture_output=True,
                                               text=True).stdout:
            raise SystemExit("the rootfs is not the journalled rootfs-ext4 image")
        if debugfs(disk, "stat /bin/pkg").find("Inode:") < 0:
            raise SystemExit("the rootfs has no /bin/pkg: build it with --packages_build")

        def boot(name: str, steps, links: tuple[str | None, str | None]) -> None:
            guest = Guest(args, disk, args.out / f"{name}.log")
            started = time.monotonic()
            try:
                storage = guest.boot()
                steps(guest)
                guest.run("sync", ["Filesystem synchronized"])
            finally:
                guest.kill()
                summary["boots"].append({"name": name, "replayed": int(storage[3]) if "storage" in locals() else None,
                                         "seconds": round(time.monotonic() - started, 1),
                                         "transcript": guest.transcript})
            fsck(disk, name)
            cur = link(disk, "/var/pkg/store/greet/cur")
            prev = link(disk, "/var/pkg/store/greet/prev")
            if (cur, prev) != links:
                raise RuntimeError(f"{name}: cur/prev are {cur}/{prev}, expected {links[0]}/{links[1]}")
            summary["boots"][-1]["links"] = {"cur": cur, "prev": prev}

        def install(g: Guest) -> None:
            g.run("pkg --records list", refused=["OK_PKG_LIST name=greet"])
            g.run("pkg --records -r /srv/badsig install greet", ["pkg: error: index signature does not verify"])
            g.run("pkg --records -r /srv/badhash install greet=2.0", ["differs from the signed index"])
            g.run("pkg --records -r /srv/repo1 install greet", ["OK_PKG op=install name=greet version=1.0 from=- serial=1"])
            g.run(GREET, greet("1.0"))
            g.run("greet", greet("1.0"))  # oksh finds installed commands in /usr/pkg/bin
            g.run("pkg --records verify", ["OK_PKG_VERIFY name=greet version=1.0", "result=ok"])

        def update(g: Guest) -> None:
            g.run(GREET, greet("1.0"))
            g.run("pkg --records list", ["OK_PKG_LIST name=greet version=1.0 previous=- layout=store"])
            g.run("pkg --records -r /srv/repo2 upgrade", ["OK_PKG op=upgrade name=greet version=2.0 from=1.0 serial=2"])
            g.run(GREET, greet("2.0"))
            g.run(EXTRA, ["GREET_OK version=2.0 command=greet-extra"])
            g.run("pkg --records -r /srv/repo1 upgrade", ["older than the accepted serial 2"])
            g.run("pkg --records verify", ["OK_PKG_VERIFY name=greet version=2.0", "result=ok"])

        def rollback(g: Guest) -> None:
            g.run(GREET, greet("2.0"))
            g.run("pkg --records rollback greet", ["OK_PKG op=rollback name=greet version=1.0 from=2.0"])
            g.run(GREET, greet("1.0"))
            g.run(EXTRA, refused=["GREET_OK"])
            g.run("pkg --records list", ["OK_PKG_LIST name=greet version=1.0 previous=2.0 layout=store"])

        def interrupt_before_commit(g: Guest) -> None:
            g.run(GREET, greet("1.0"))
            g.run("pkg --records --fault prev rollback greet", ["OK_PKG_FAULT step=prev"])

        def recover_back(g: Guest) -> None:
            g.run("pkg --records recover", ["OK_PKG op=recover action=back txn=switch name=greet version=1.0"])
            g.run(GREET, greet("1.0"))
            g.run("pkg --records list", ["OK_PKG_LIST name=greet version=1.0 previous=2.0 layout=store"])
            g.run("pkg --records --fault flip rollback greet", ["OK_PKG_FAULT step=flip"])

        def recover_forward(g: Guest) -> None:
            g.run("pkg --records recover", ["OK_PKG op=recover action=forward txn=switch name=greet version=2.0"])
            g.run(GREET, greet("2.0"))
            g.run(EXTRA, ["GREET_OK version=2.0 command=greet-extra"])
            g.run("pkg --records list", ["OK_PKG_LIST name=greet version=2.0 previous=1.0 layout=store"])
            g.run("pkg --records verify", ["OK_PKG_VERIFY name=greet version=2.0", "result=ok"])

        try:
            boot("1-install", install, ("1.0", None))
            boot("2-reboot-update", update, ("2.0", "1.0"))
            boot("3-rollback", rollback, ("1.0", "2.0"))
            # The fault exits after a sync with the transaction pending; the
            # links show the state at the cut.
            boot("4-interrupt-before-commit", interrupt_before_commit, ("1.0", "2.0"))
            boot("5-recover-back", recover_back, ("2.0", "2.0"))
            boot("6-recover-forward", recover_forward, ("2.0", "1.0"))
            summary["result"] = "pass"
        except (RuntimeError, subprocess.CalledProcessError) as error:
            summary["failure"] = str(error)
        finally:
            (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(f"[packages] {args.arch}: {summary['result']} ({len(summary['boots'])} boots)"
          + (f": {summary.get('failure', '').splitlines()[0]}" if summary["result"] != "pass" else ""))
    return 0 if summary["result"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
