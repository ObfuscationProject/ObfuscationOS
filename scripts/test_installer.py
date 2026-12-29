#!/usr/bin/env python3
"""WT3.4 installer gate: lay down a fresh journalled root from the recovery
image, then boot it (scope=hardware, QEMU).

  test_installer.py --arch A --qemu QEMU --recovery-kernel recovery/kernel.bin
                    --kernel distro/kernel.bin --blank rootfs.blank.img --out DIR
                    [--timeout T]

`recovery_image` is the distribution kernel whose boot archive is the
recovery tree (tools/recovery_repo.py): the okcrt rescue root, `pkg`, its
trusted key and the signed recovery repository in /srv/recovery. It mounts
the selected disk's ext4 at /target instead of /; a disk without a filesystem
is published as /disk/NAME instead.

0. With --format-size the disk starts zeroed: the recovery image publishes it
   as /disk/NAME and `pkg format /disk/NAME` runs the guest mke2fs (product
   features) and `e2fsck -fn`; `service-ctl halt` flushes the disk
   (OK_RECOVERY_SHUTDOWN target=raw). The host then checks `e2fsck -fn` and
   the features, block and inode size and label. With --blank the disk is
   instead the empty journalled `rootfs-blank` volume made on the host.

1. Recovery boot on the blank disk: OK_RECOVERY reports the target mounted
   with the durable writer; `pkg -R /target -r /srv/recovery bootstrap` lays
   down the base system package; `pkg -R /target ... install greet` installs
   a store package into it; `pkg -R /target verify`; `service-ctl halt` must
   seal /target clean (OK_RECOVERY_SHUTDOWN), so the volume has no
   needs_recovery and an empty journal; `e2fsck -fn` must be clean and the
   volume must hold /init and the records.
2. The ordinary distribution kernel boots the installed disk as its durable
   root: the console shell starts from the installed /init, `pkg list` shows
   base and greet, greet runs, `pkg verify` passes; `service-ctl halt` seals
   the root clean; `e2fsck -fn`.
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

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_durable_ext4 import debugfs, fsck  # noqa: E402
from qemu_distro import storage_options  # noqa: E402
from test_packages import Guest  # noqa: E402

RECOVERY = "OK_RECOVERY target=/target filesystem=ext4 writer=durable"
SEAL = b"OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable"
RECOVERY_SEAL = b"OK_RECOVERY_SHUTDOWN target=/target state=clean_sealed"
RAW_SEAL = b"OK_RECOVERY_SHUTDOWN target=raw state=flushed"
# The product root's features (tools/mkext4.py --format journalled).
FEATURES = {"has_journal", "extent", "filetype", "sparse_super", "large_file", "metadata_csum", "dir_index"}


def raw_target(serial: bytes, storage: str) -> str:
    names = re.findall(rb"^OK_RECOVERY target=raw device=(/disk/[a-z0-9]+) sectors=[1-9][0-9]*\r?$",
                       serial, re.MULTILINE)
    pattern = {"virtio": rb"/disk/vda", "nvme": rb"/disk/nvme[0-9]+n[1-9][0-9]*", "ahci": rb"/disk/sata[0-9]+p[0-9]+"}
    if serial.count(b"OK_RECOVERY target=raw ") != 1 or len(names) != 1 or not re.fullmatch(pattern[storage], names[0]):
        raise RuntimeError("expected one raw recovery target on the requested controller")
    return names[0].decode()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--recovery-kernel", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    disks = parser.add_mutually_exclusive_group(required=True)
    disks.add_argument("--blank", type=Path, help="empty journalled volume made on the host (rootfs-blank)")
    disks.add_argument("--format-size", type=int, metavar="MIB",
                       help="start from a zeroed disk of MIB MiB that the guest formats (pkg format)")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=300)
    storage_options(parser, extras=False)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    summary = {"arch": args.arch, "storage": args.storage, "scope": "hardware", "platform": "qemu", "boots": [], "result": "fail"}
    with tempfile.TemporaryDirectory(prefix="ok-installer-") as directory:
        disk = Path(directory) / "disk.img"
        if args.blank:
            shutil.copy2(args.blank, disk)
            listing = debugfs(disk, "ls /")
            if "has_journal" not in subprocess.run(["dumpe2fs", "-h", str(disk)], capture_output=True,
                                                   text=True).stdout or "init" in listing.split():
                raise SystemExit("--blank must be the empty journalled rootfs-blank image")
        else:
            with disk.open("wb") as stream:
                stream.truncate(args.format_size * 1024 * 1024)
        summary["disk"] = "host-blank" if args.blank else f"zeroed-{args.format_size}MiB"

        def boot(name: str, kernel: Path, steps, seal: list[bytes]) -> None:
            """Run `steps`, then `service-ctl halt` (no sync): every line in
            `seal` must report the clean seal, and the volume must come back
            without needs_recovery and with an empty journal."""
            guest_args = argparse.Namespace(**{**vars(args), "kernel": kernel})
            guest = Guest(guest_args, disk, args.out / f"{name}.log")
            started = time.monotonic()
            try:
                guest.wait_for(lambda: b"oksh> " in guest.serial)
                steps(guest)
                guest.process.stdin.write(b"service-ctl halt\n")
                guest.process.stdin.flush()
                guest.wait_for(lambda: b"OK_SHUTDOWN clean=1 action=halt" in guest.serial or
                               b"OK_SHUTDOWN clean=0 failed=" in guest.serial)
            finally:
                guest.kill()
                summary["boots"].append({"name": name, "seconds": round(time.monotonic() - started, 1),
                                         "transcript": guest.transcript})
            missing = [line.decode() for line in seal if line not in guest.serial]
            if missing or b"OK_SHUTDOWN clean=0 failed=" in guest.serial:
                failed = re.search(rb"OK_SHUTDOWN clean=0 failed=([^\r\n]*)", guest.serial)
                raise RuntimeError(f"{name}: halt did not seal clean (missing {missing}): " +
                                   (failed[1].decode(errors="replace") if failed else "no shutdown verdict"))
            header = subprocess.run(["dumpe2fs", "-h", str(disk)], capture_output=True, text=True).stdout
            if "needs_recovery" in header or not re.search(r"Journal start:\s+0\b", header):
                raise RuntimeError(f"{name}: the sealed volume still needs recovery")
            summary["boots"][-1]["sealed"] = True
            fsck(disk, name)

        def format_disk(g: Guest) -> None:
            target = raw_target(bytes(g.serial), args.storage)
            g.run(f"pkg --records format {target}", [f"OK_PKG op=format device={target} fsck=clean"])

        def check_format() -> None:
            header = subprocess.run(["dumpe2fs", "-h", str(disk)], capture_output=True, text=True,
                                    check=True).stdout
            features = set(re.search(r"Filesystem features:\s+(.*)", header)[1].split())
            fields = {key: (re.search(rf"{key}:\s+(\S+)", header) or [None, None])[1]
                      for key in ("Block size", "Inode size", "Filesystem volume name")}
            summary["formatted"] = {"features": sorted(features), **fields}
            if features != FEATURES or fields != {"Block size": "4096", "Inode size": "256",
                                                  "Filesystem volume name": "ObfuscationOS"}:
                raise RuntimeError(f"the guest-formatted volume differs from the product root: {summary['formatted']}")

        def install(g: Guest) -> None:
            text = g.serial.decode(errors="replace")
            if f"source={args.storage} filesystem=ext4" not in text or RECOVERY not in text or "OK_ROOT_TIMESTAMPS policy=maintained" not in text:
                raise RuntimeError("the recovery image did not mount the target with the durable writer")
            g.run("pkg --records -R /target list", refused=["OK_PKG_LIST"])
            g.run("pkg --records -R /target -r /srv/recovery bootstrap", ["OK_PKG op=bootstrap name=base version=0.1.0"])
            g.run("pkg --records -R /target -r /srv/recovery install greet",
                  ["OK_PKG op=install name=greet version=2.0 from=- serial=1"])
            g.run("/target/usr/pkg/bin/greet", ["GREET_OK version=2.0 command=greet"])
            g.run("pkg --records -R /target verify", ["OK_PKG_VERIFY name=greet version=2.0", "result=ok"])
            g.run("pkg --records -R /target -r /srv/recovery bootstrap", ["bootstrap needs a fresh root"])

        def installed(g: Guest) -> None:
            text = g.serial.decode(errors="replace")
            if f"source={args.storage} filesystem=ext4" not in text or "writer=durable" not in text or "OK_ROOT_TIMESTAMPS policy=maintained" not in text or RECOVERY in text:
                raise RuntimeError("the installed disk was not mounted as the durable root")
            g.run("pkg --records list", ["OK_PKG_LIST name=base version=0.1.0 previous=- layout=system",
                               "OK_PKG_LIST name=greet version=2.0 previous=- layout=store"])
            g.run("/usr/pkg/bin/greet", ["GREET_OK version=2.0 command=greet"])
            g.run("greet-extra", ["GREET_OK version=2.0 command=greet-extra"])
            g.run("pkg --records verify", ["OK_PKG_VERIFY name=greet version=2.0", "result=ok"])
            g.run("cat /etc/os-release", ["ID=obfuscationos"])

        try:
            if args.format_size:
                boot("0-recovery-format", args.recovery_kernel, format_disk, [RAW_SEAL])
                check_format()
            boot("1-recovery-install", args.recovery_kernel, install, [SEAL, RECOVERY_SEAL])
            for path in ("/init", "/bin/oksh", "/bin/pkg", "/var/pkg/system/base", "/var/pkg/store/greet/cur"):
                if "Inode:" not in debugfs(disk, f"stat {path}"):
                    raise RuntimeError(f"the installed volume lacks {path}")
            modes = {}
            for path in ("/tmp", "/root", "/etc/accounts.db", "/bin/pkg"):
                match = re.search(r"Mode:\s+(\d+)", debugfs(disk, f"stat {path}"))
                modes[path] = match[1] if match else None
            summary["installed_modes"] = modes
            expected = {"/tmp": "01777", "/root": "0700", "/etc/accounts.db": "0600", "/bin/pkg": "0755"}
            if modes != expected:
                raise RuntimeError(f"installed modes {modes} differ from the base package's {expected}")
            boot("2-installed-boot", args.kernel, installed, [SEAL])
            summary["result"] = "pass"
        except (RuntimeError, subprocess.CalledProcessError) as error:
            summary["failure"] = str(error)
            shutil.copy2(disk, args.out / "failed-disk.img")
        finally:
            (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(f"[installer] {args.arch}: {summary['result']} ({len(summary['boots'])} boots)"
          + (f": {summary.get('failure', '').splitlines()[0]}" if summary["result"] != "pass" else ""))
    return 0 if summary["result"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
