#!/usr/bin/env python3
"""WT3.4 installer gate: lay down a fresh journalled root from the recovery
image, then boot it (scope=hardware, QEMU).

  test_installer.py --arch A --qemu QEMU --recovery-kernel recovery/kernel.bin
                    --kernel distro/kernel.bin --blank rootfs.blank.img --out DIR
                    [--timeout T]

`recovery_image` is the distribution kernel whose boot archive is the
recovery tree (tools/recovery_repo.py): the okcrt rescue root, `pkg`, its
trusted key and the signed recovery repository in /srv/recovery. It mounts
the Virtio disk's ext4 at /target instead of /. `rootfs-blank` is an empty
journalled ext4 volume made on the host (the guest has no mke2fs yet).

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
from test_packages import Guest  # noqa: E402

RECOVERY = "OK_RECOVERY target=/target filesystem=ext4 writer=durable"
SEAL = b"OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable"
RECOVERY_SEAL = b"OK_RECOVERY_SHUTDOWN target=/target state=clean_sealed"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--recovery-kernel", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--blank", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=300)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    summary = {"arch": args.arch, "scope": "hardware", "platform": "qemu", "boots": [], "result": "fail"}
    with tempfile.TemporaryDirectory(prefix="ok-installer-") as directory:
        disk = Path(directory) / "disk.img"
        shutil.copy2(args.blank, disk)
        listing = debugfs(disk, "ls /")
        if "has_journal" not in subprocess.run(["dumpe2fs", "-h", str(disk)], capture_output=True,
                                               text=True).stdout or "init" in listing.split():
            raise SystemExit("--blank must be the empty journalled rootfs-blank image")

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
                               b"OK_SHUTDOWN failed=" in guest.serial)
            finally:
                guest.kill()
                summary["boots"].append({"name": name, "seconds": round(time.monotonic() - started, 1),
                                         "transcript": guest.transcript})
            missing = [line.decode() for line in seal if line not in guest.serial]
            if missing:
                failed = re.search(rb"OK_SHUTDOWN failed=([^\r\n]*)", guest.serial)
                raise RuntimeError(f"{name}: halt did not seal clean (missing {missing}): " +
                                   (failed[1].decode(errors="replace") if failed else "no shutdown verdict"))
            header = subprocess.run(["dumpe2fs", "-h", str(disk)], capture_output=True, text=True).stdout
            if "needs_recovery" in header or not re.search(r"Journal start:\s+0\b", header):
                raise RuntimeError(f"{name}: the sealed volume still needs recovery")
            summary["boots"][-1]["sealed"] = True
            fsck(disk, name)

        def install(g: Guest) -> None:
            if RECOVERY not in g.serial.decode(errors="replace"):
                raise RuntimeError("the recovery image did not mount the target with the durable writer")
            g.run("pkg -R /target list", refused=["OK_PKG_LIST"])
            g.run("pkg -R /target -r /srv/recovery bootstrap", ["OK_PKG op=bootstrap name=base version=0.1.0"])
            g.run("pkg -R /target -r /srv/recovery install greet",
                  ["OK_PKG op=install name=greet version=2.0 from=- serial=1"])
            g.run("/target/usr/pkg/bin/greet", ["GREET_OK version=2.0 command=greet"])
            g.run("pkg -R /target verify", ["OK_PKG_VERIFY name=greet version=2.0", "result=ok"])
            g.run("pkg -R /target -r /srv/recovery bootstrap", ["bootstrap needs a fresh root"])

        def installed(g: Guest) -> None:
            text = g.serial.decode(errors="replace")
            if "writer=durable" not in text or RECOVERY in text:
                raise RuntimeError("the installed disk was not mounted as the durable root")
            g.run("pkg list", ["OK_PKG_LIST name=base version=0.1.0 previous=- layout=system",
                               "OK_PKG_LIST name=greet version=2.0 previous=- layout=store"])
            g.run("/usr/pkg/bin/greet", ["GREET_OK version=2.0 command=greet"])
            g.run("pkg verify", ["OK_PKG_VERIFY name=greet version=2.0", "result=ok"])
            g.run("cat /etc/os-release", ["ID=obfuscationos"])

        try:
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
        finally:
            (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(f"[installer] {args.arch}: {summary['result']} ({len(summary['boots'])} boots)"
          + (f": {summary.get('failure', '').splitlines()[0]}" if summary["result"] != "pass" else ""))
    return 0 if summary["result"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
