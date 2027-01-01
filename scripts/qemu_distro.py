#!/usr/bin/env python3
"""Run ObfuscationKernel with an ObfuscationOS rootfs image attached."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def qemu_exit(status: int) -> str:
    """Classify the emulator's wait status independently of guest diagnostics."""
    if status in (-7, -11):
        return f"QEMU host process died from signal {-status}"
    return f"QEMU exited with {status}"


def normalize_arch(arch: str) -> str:
    aliases = {
        "x64": "x86_64",
        "amd64": "x86_64",
        "arm64": "aarch64",
        "riscv64": "rv64",
        "loong64": "loongarch64",
    }
    return aliases.get(arch, arch)


def virtio_disk_args(disk: Path, mmio: bool = False) -> list[str]:
    return [
        "-drive",
        "file=" + str(disk).replace(",", ",,") + ",format=raw,if=none,id=fsdisk",
        "-device",
        "virtio-blk-device,drive=fsdisk" if mmio else "virtio-blk-pci,drive=fsdisk",
    ]


def storage_options(parser: argparse.ArgumentParser, *, extras: bool = True) -> None:
    parser.add_argument("--storage", choices=("virtio", "nvme", "ahci"), default="virtio",
                        help="Controller for the root image")
    if extras:
        parser.add_argument("--extra-disk", action="append", default=[], metavar="TYPE=IMAGE",
                            help="Attach an additional nvme or ahci image in snapshot mode (repeatable)")


def disk_args(disk: Path, storage: str, mmio: bool, extras: tuple[str, ...]) -> list[str]:
    def pci_device(kind: str, image: Path, index: int) -> list[str]:
        drive = f"extra{index}" if index else "fsdisk"
        filename = str(image).replace(",", ",,")
        args = ["-drive", f"file={filename},format=raw,if=none,id={drive}" + (",snapshot=on" if index else "")]
        if kind == "nvme":
            return args + ["-device", f"nvme,serial=OSNVME{index},drive={drive}"]
        if kind == "ahci":
            return args + ["-device", f"ahci,id=sata{index}", "-device", f"ide-hd,bus=sata{index}.0,drive={drive}"]
        raise ValueError("PCI disks require nvme or ahci")

    result = virtio_disk_args(disk, mmio) if storage == "virtio" else pci_device(storage, disk, 0)
    for index, spec in enumerate(extras, 1):
        kind, _, filename = spec.partition("=")
        if not filename or not Path(filename).is_file():
            raise ValueError(f"expected TYPE=IMAGE with an existing disk: {spec}")
        result += pci_device(kind, Path(filename).resolve(), index)
    return result


def sound_options(parser: argparse.ArgumentParser) -> None:
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--sound", metavar="BACKEND", help="Attach Virtio sound on QEMU 8.2+ (none, sdl, ...)")
    group.add_argument("--sound-wav", type=Path, metavar="FILE", help="Capture 48 kHz stereo S16 in a WAV file")


def require_sound_version(qemu: Path) -> None:
    version = subprocess.run([str(qemu), "--version"], capture_output=True, text=True, timeout=10)
    match = re.search(r"QEMU emulator version (\d+)\.(\d+)", version.stdout)
    if version.returncode or not match or tuple(map(int, match.groups())) < (8, 2):
        raise ValueError(f"Virtio sound requires QEMU 8.2 or newer: {qemu}")


def sound_args(arch: str, sound: str | None, wav: Path | None) -> list[str]:
    if sound is None and wav is None:
        return []
    if wav is not None:
        if sound is not None:
            raise ValueError("choose one sound backend")
        backend = "wav,id=a0,path=" + str(wav).replace(",", ",,")
    else:
        if not sound or not re.fullmatch(r"[a-z0-9_-]+", sound) or sound == "wav":
            raise ValueError("supply a backend name or use --sound-wav FILE")
        backend = f"{sound},id=a0"
    bus = "device" if arch in {"aarch64", "arm32", "rv64", "rv32"} else "pci"
    return ["-audiodev", backend + ",out.frequency=48000,out.channels=2,out.format=s16",
            "-device", f"virtio-sound-{bus},audiodev=a0"]


def ramfb_args() -> list[str]:
    return ["-device", "ramfb"]


def entropy_args(arch: str, *, enabled: bool) -> list[str]:
    if arch not in {"i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc"}:
        raise ValueError("unknown entropy device architecture")
    mmio = arch in {"aarch64", "arm32", "rv64", "rv32"}
    result = ["-global", "virtio-mmio.force-legacy=false"] if mmio else []
    if enabled:
        result += ["-object", "rng-random,id=entropy0,filename=/dev/urandom",
                   "-device", ("virtio-rng-device" if mmio else "virtio-rng-pci-non-transitional") + ",rng=entropy0"]
    return result


# Profiles whose kernel starts secondary CPUs. Every other profile must report
# itself UP.
SMP_PROFILES = frozenset(("x86_64", "aarch64", "rv64"))
# The kernel's smp::max_cpus.
SMP_MAX_CPUS = 16


def smp_fields(line: str) -> dict[str, str] | None:
    """The key=value fields of the kernel's OK_SMP hardware line, else None."""
    if not line.startswith("OK_SMP scope=hardware "):
        return None
    return dict(token.split("=", 1) for token in line.split()[1:] if "=" in token)


def smp_problem(fields: dict[str, str], arch: str, cpus: int, *, allow_up: bool = False) -> str | None:
    """Why an OK_SMP hardware report does not fit a guest with `cpus` vCPUs, or None.

    With several vCPUs an SMP profile must discover and start all of them with
    a named start method and deliver its IPIs; every other profile, and every
    single-vCPU guest, must report one online CPU, no start method and the
    reason it runs UP. `allow_up` (development only) also accepts an SMP
    profile that brought up the boot CPU alone. The start method's name is the
    kernel's (ok/arch/smp.hpp), so it is reported, not matched.
    """
    try:
        discovered, online = int(fields["cpus"]), int(fields["online"])
        method, ipi = fields["ap_start"], fields["ipi"]
    except (KeyError, ValueError):
        return "malformed OK_SMP report"
    if arch in SMP_PROFILES and cpus > 1:
        if allow_up and online == 1:
            return None
        if discovered != cpus or online != cpus:
            return f"{arch} brought {online} of {discovered} discovered CPUs online, expected {cpus}"
        if method == "unsupported":
            return f"{arch} brought {online} CPUs online without a start method"
        if ipi != "pass" or "reason" in fields:
            return f"{arch} reported ipi={ipi} reason={fields.get('reason', '')}"
        return None
    if online != 1 or method != "unsupported" or "reason" not in fields:
        return f"{arch} with {cpus} vCPUs must report online=1 ap_start=unsupported and a reason"
    return None


def smp_irqs_problem(line: str) -> str | None:
    """Why an OK_SMP_IRQS report does not show device lines served off CPU 0, or None.

    The report is `cpuN=delivered:serviced:waits ...` per online CPU and then
    `routes=line@cpu,...`. Bound device lines must be spread over more than
    one CPU. Whether a secondary CPU ran a top half depends on which devices
    the workload drives (rv64's acceptance raises almost none), so it is
    reported, not required; the native probes prove top halves there.
    """
    fields = dict(token.split("=", 1) for token in line.split()[1:] if "=" in token)
    try:
        delivered = {int(key[3:]): int(value.split(":")[0]) for key, value in fields.items()
                     if key.startswith("cpu")}
        routes = [entry.split("@") for entry in fields.get("routes", "").split(",") if entry]
        targets = {int(cpu) for _, cpu in routes}
    except ValueError:
        return "malformed OK_SMP_IRQS report"
    if len(delivered) < 2 or 0 not in delivered:
        return "OK_SMP_IRQS names fewer than two CPUs"
    if len(targets) < 2:
        return f"device lines are routed to CPUs {sorted(targets)} only"
    if not targets <= delivered.keys():
        return "a device line is routed to a CPU that is not online"
    return None


def command_for(qemu: Path, arch: str, kernel: Path, rootfs: Path, display: str,
                *, native_profile: bool = False, entropy: str = "virtio", cpus: int = 1,
                sound: str | None = None, sound_wav: Path | None = None,
                storage: str = "virtio", extra_disks: tuple[str, ...] = ()) -> list[str]:
    if arch not in {"i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc"}:
        raise SystemExit(f"qemu-distro is not configured for {arch}")
    if entropy not in {"virtio", "none"}:
        raise ValueError("entropy must be virtio or none")
    if not isinstance(cpus, int) or isinstance(cpus, bool) or not 1 <= cpus <= SMP_MAX_CPUS:
        raise ValueError(f"cpus must be an integer from 1 to {SMP_MAX_CPUS}")
    if cpus > 1 and arch == "ppc" and native_profile:
        raise ValueError("the native PPC profile is single-CPU")

    disks = disk_args(rootfs, storage, arch in {"aarch64", "arm32", "rv64", "rv32"}, extra_disks)
    common = ["-serial", "stdio", "-monitor", "none", "-no-reboot", "-display", display]
    common += sound_args(arch, sound, sound_wav)
    if arch == "i386":
        common += ["-cpu", "max"]
    if cpus > 1:
        common += ["-smp", str(cpus)]
    if arch in {"x86_64", "i386"} and kernel.suffix == ".bin":
        # Explicit like every other profile: QEMU's default 128 MiB leaves the
        # debug kernel's large BSS only a few MiB of user frames.
        return [
            str(qemu),
            "-m",
            "512M",
            # Only the root disk keeps writes, and two guests may boot one kernel image.
            "-drive",
            f"file={kernel},format=raw,if=ide,snapshot=on",
            "-boot",
            "c",
            "-vga",
            "none",
            *common,
            *ramfb_args(),
            *disks,
            *entropy_args(arch, enabled=entropy == "virtio"),
        ]
    if arch in {"x86_64", "i386"}:
        return [
            str(qemu),
            "-m",
            "512M",
            "-kernel",
            str(kernel),
            "-vga",
            "none",
            *common,
            *ramfb_args(),
            *disks,
            *entropy_args(arch, enabled=entropy == "virtio"),
        ]
    if arch in {"aarch64", "arm32"}:
        return [
            str(qemu),
            "-M",
            "virt",
            "-cpu",
            "cortex-a57" if arch == "aarch64" else "cortex-a15",
            "-m",
            "512M",
            "-kernel",
            str(kernel),
            *common,
            "-device",
            "ramfb",
            "-device",
            "virtio-keyboard-device",
            "-device",
            "virtio-mouse-device",
            *disks,
            *entropy_args(arch, enabled=entropy == "virtio"),
        ]
    if arch in {"rv64", "rv32"}:
        return [
            str(qemu),
            "-M",
            "virt",
            "-m",
            "512M",
            "-bios",
            "none",
            "-kernel",
            str(kernel),
            *common,
            "-device",
            "ramfb",
            "-device",
            "virtio-keyboard-device",
            "-device",
            "virtio-mouse-device",
            *disks,
            *entropy_args(arch, enabled=entropy == "virtio"),
        ]
    if arch in {"mips", "mips64", "ppc"}:
        cpu = ["-cpu", "MIPS64R2-generic"] if arch == "mips64" else []
        if arch == "ppc" and native_profile:
            # The native BookE/SPE contract uses a measured single-CPU QEMU
            # profile. Existing external qualifiers add these options after
            # command_for(), so only an explicit caller may request them here.
            cpu = ["-cpu", "e500v2_v22", "-smp", "1", "-accel", "tcg,thread=single"]
        return [str(qemu), "-M", "ppce500" if arch == "ppc" else "malta",
                *cpu, "-m", "256M", "-kernel", str(kernel), *common,
                *disks, *entropy_args(arch, enabled=entropy == "virtio")]
    return [
        str(qemu),
        "-M",
        "virt",
        "-m",
        "2G",
        "-kernel",
        str(kernel),
        *common,
        "-device",
        "ramfb",
        "-device",
        "virtio-keyboard-pci",
        "-device",
        "virtio-mouse-pci",
        *disks,
        *entropy_args(arch, enabled=entropy == "virtio"),
    ]


def run_until_marker(command: list[str], timeout: float, require_native: bool = False,
                     require_storage: bool = False, require_journalled: bool = False,
                     release: bool = False, arch: str | None = None, cpus: int = 1,
                     storage: str = "virtio") -> int:
    if cpus > 1 and arch is None:
        raise ValueError("a multi-CPU run needs the architecture to judge the kernel's OK_SMP report")
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert process.stdout is not None
    deadline = time.monotonic() + timeout
    pending = b""
    result = 124
    observed = set()
    driver_states: dict[str, str] = {}
    debug_kernel = False

    def inspect_line(raw: bytes) -> int | None:
        line = raw.decode(errors="replace")
        print(line, end="" if line.endswith("\n") else "\n")
        if line.startswith("OK_TEST_FAIL ") or "boot=degraded" in line or "boot=failed" in line:
            return 1
        # Kernel boot and test markers precede extension startup. Only the
        # OS-owned final marker proves the distribution extension started.
        if "acceptance=FAIL" in line or "shell_pipeline=FAIL" in line or line.startswith("POSIX_CHECK failed:"):
            return 1
        if require_storage and (line.startswith("OK_STORAGE source=archive") or line.startswith("OK_NATIVE startup=")):
            return 1
        if line.startswith(f"OK_STORAGE scope=hardware source={storage} filesystem=ext4 mode=rw"):
            observed.add("storage")
            if line.rstrip().endswith("journal=ordered-data"):
                observed.add("journalled-storage")
        if line.startswith("OK_DISTRIBUTION boot=complete"):
            observed.add("gui")
        nonlocal debug_kernel
        debug_kernel = debug_kernel or line.startswith("OK_MODE debug")
        # Driver modules (modules/boot/driver_modules.cpp): loaded from the
        # boot archive through the kernel module loader. A debug image also
        # unloads and reloads virtio-rng and requires the in-use unload refused.
        # code_sync=fail (a CPU never saw the new module code) fails the run.
        if line.startswith("OK_DRIVER_MODULE "):
            fields = dict(item.split("=", 1) for item in line.split()[1:] if "=" in item)
            if "fail" in fields.values() or fields.get("state") == "failed":
                return 1
            if "state" in fields:
                driver_states[fields.get("name", "")] = fields["state"]
            if fields.get("unload_refusal") == "pass" and fields.get("reload") == "pass":
                observed.add("driver-cycle")
        if (driver_states.get("virtio-blk" if storage == "virtio" else storage) == "loaded" and
                any(driver_states.get(nic) == "loaded" for nic in ("virtio-net", "e1000", "e1000e", "igb", "rtl8168")) and
                driver_states.get("virtio-rng") in ("loaded", "absent")):
            observed.add("driver-modules")
        if cpus > 1 and (fields := smp_fields(line)) is not None:
            problem = smp_problem(fields, arch, cpus)
            if problem:
                print(f"[qemu-distro] smp={cpus}: {problem}", file=sys.stderr)
                return 1
            print(f"[qemu-distro] smp={cpus}: {line.strip()}")
            observed.add("smp")
        # Reported again at each probe exit; one that fits is enough.
        if cpus > 1 and arch in SMP_PROFILES and line.startswith("OK_SMP_IRQS scope=hardware "):
            irqs_problem = smp_irqs_problem(line)
            if irqs_problem is None:
                observed.add("smp-irqs")
                print(f"[qemu-distro] smp={cpus}: device lines spread: {line.strip()}")
            elif irqs_problem.startswith("malformed"):
                print(f"[qemu-distro] smp={cpus}: {irqs_problem}", file=sys.stderr)
                return 1
        if line.startswith("OK_USERLAND scope=hardware acceptance=pass shell_pipeline=pass"):
            observed.add("userland")
        if line.startswith("OK_NATIVE scope=hardware timer=preempted"):
            observed.add("preemption")
        if line.startswith("OK_PATH scope=hardware relative_exec=pass symlink=pass"):
            observed.add("paths")
        if line.startswith("OK_TIME_NATIVE scope=hardware monotonic=pass sleep=pass absolute=pass sibling=pass validation=pass"):
            observed.add("time")
        if line.startswith("OK_SLEEP_NATIVE scope=hardware sole_sleeper=pass"):
            observed.add("sole-sleeper")
        if line.startswith("OK_POLL_NATIVE scope=hardware nonblock=pass readiness=pass timeout=pass wake=pass peer_close=pass"):
            observed.add("poll")
        if line.startswith("OK_VM_NATIVE scope=hardware map=pass zero=pass protect=pass unmap=pass fork=pass pressure=pass"):
            observed.add("vm")
        if line.startswith("OK_VM_PAGED scope=hardware pages=192 fork=pass none=pass remap=pass rollback=pass cleanup=pass"):
            observed.add("paged-vm")
        if line.startswith("OK_VM_SHARED scope=hardware fork=pass private_isolation=pass protect=pass none=pass partial_unmap=pass fixed=pass exec_exit=pass pressure=pass cleanup=pass"):
            observed.add("shared-vm")
        if line.startswith("OK_VM_QUOTA scope=hardware resource=address-space refused=enomem restored=pass"):
            observed.add("vm-quota")
        if line.startswith("OK_VM_FORK_COPY scope=hardware parent_store=pass parent_kernel_copy=pass child_kernel_copy=pass child_store=pass"):
            observed.add("fork-copy")
        if line.startswith("OK_VM_FILE_PRIVATE scope=hardware ext4=pass offset=pass short_length=pass tail_zero=pass errno=pass unlink=pass private_write=pass fork=pass"):
            observed.add("file-private-vm")
        if line.startswith("OK_VM_FILE_PRIVATE scope=hardware ram=pass offset=pass short_length=pass tail_zero=pass errno=pass unlink=pass private_write=pass fork=pass"):
            observed.add("file-private-ram")
        required = {"gui", "userland", "preemption", "paths", "vm", "paged-vm", "shared-vm", "vm-quota", "fork-copy", "time", "sole-sleeper", "poll"} if require_native else {"gui"}
        if require_native:
            required.add("driver-modules")
            if debug_kernel and driver_states.get("virtio-rng") == "loaded":
                required.add("driver-cycle")
            if not require_storage:
                required.add("file-private-ram")
        if require_storage:
            # The release image omits posix-check, which proves file mappings.
            required.update(("storage",) if release else ("storage", "file-private-vm"))
        if require_journalled:
            required.add("journalled-storage")
        if cpus > 1:
            required.add("smp")
        if cpus > 1 and require_native and arch in SMP_PROFILES:
            required.add("smp-irqs")
        if required <= observed:
            return 0
        return None

    try:
        while time.monotonic() < deadline:
            readable, _, _ = select.select([process.stdout], [], [], 0.1)
            if not readable:
                continue
            chunk = os.read(process.stdout.fileno(), 4096)
            if not chunk:
                if pending:
                    inspected = inspect_line(pending)
                    if inspected is not None:
                        result = inspected
                break
            pending += chunk
            while b"\n" in pending:
                line, pending = pending.split(b"\n", 1)
                inspected = inspect_line(line + b"\n")
                if inspected is not None:
                    return inspected
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        else:
            process.wait()
        process.stdout.close()
    return result


def run_interactive(command: list[str]) -> int:
    process = subprocess.Popen(command, text=True)
    try:
        return process.wait()
    except KeyboardInterrupt:
        process.terminate()
        try:
            return process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            return process.wait()


def main() -> int:
    parser = argparse.ArgumentParser()
    storage_options(parser)
    sound_options(parser)
    parser.add_argument(
        "--qemu",
        required=True,
        type=Path,
        help="Absolute QEMU executable from the systoolchain package",
    )
    parser.add_argument("--arch", required=True)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--fs", choices=("simplefs", "ext4", "ext4-journalled", "release"), required=True,
                        help="release: the ext4 release-profile image, which carries no acceptance programs")
    parser.add_argument("--require-native", action="store_true", help="Require actual userland acceptance and timer preemption")
    parser.add_argument("--native-profile", action="store_true", help="Select the qualified native PPC CPU profile")
    parser.add_argument("--entropy", choices=("virtio", "none"), default="virtio",
                        help="Attach a modern Virtio RNG or run an explicit no-device control")
    parser.add_argument("--smp", type=int, default=1, metavar="N",
                        help="QEMU vCPUs; above 1 requires the kernel's OK_SMP hardware report to fit them")
    parser.add_argument("--timeout", type=float, default=20.0)
    parser.add_argument("--display", default="none", choices=("none", "sdl"), help="QEMU display backend")
    parser.add_argument("--interactive", action="store_true", help="Keep QEMU running until the window/process exits")
    parser.add_argument("--persist", action="store_true", help="Use the supplied ext4 image directly; preserve guest writes")
    parser.add_argument("--failure-dir", type=Path, help="Preserve a failed run's actual scratch disk in a new directory")
    args = parser.parse_args()
    if args.persist and args.fs not in ("ext4", "ext4-journalled", "release"):
        raise SystemExit("--persist requires an ext4 filesystem")
    if args.require_native and args.fs == "release":
        raise SystemExit("the release image omits the acceptance programs that --require-native runs")
    if not 1 <= args.smp <= SMP_MAX_CPUS:
        raise SystemExit(f"--smp must be from 1 to {SMP_MAX_CPUS}")

    arch = normalize_arch(args.arch)
    qemu = args.qemu.resolve()
    kernel = args.kernel.resolve()
    rootfs = args.rootfs.resolve()
    if not qemu.is_file():
        raise SystemExit(f"QEMU executable does not exist: {qemu}")
    if not kernel.is_file():
        raise SystemExit(f"kernel image does not exist: {kernel}")
    if not rootfs.is_file():
        raise SystemExit(f"rootfs image does not exist: {rootfs}")

    if args.sound is not None or args.sound_wav is not None:
        try:
            require_sound_version(qemu)
        except ValueError as error:
            parser.error(str(error))
    with tempfile.TemporaryDirectory(prefix="obfuscationos-qemu-") as temp_dir:
        runtime_rootfs = rootfs if args.persist else Path(temp_dir) / rootfs.name
        if not args.persist:
            shutil.copy2(rootfs, runtime_rootfs)
        try:
            command = command_for(qemu, arch, kernel, runtime_rootfs, args.display,
                                  native_profile=args.native_profile, entropy=args.entropy, cpus=args.smp,
                                  sound=args.sound, sound_wav=args.sound_wav, storage=args.storage,
                                  extra_disks=tuple(args.extra_disk))
        except ValueError as error:
            raise SystemExit(str(error)) from error
        print(f"[qemu-distro] arch={arch} fs={args.fs} qemu={qemu} kernel={kernel} rootfs={rootfs}"
              + (f" smp={args.smp}" if args.smp > 1 else ""))
        if args.interactive:
            print(f"[qemu-distro] display={args.display} interactive=1")
            return run_interactive(command)
        code = run_until_marker(command, args.timeout, args.require_native,
                                args.fs in ("ext4", "ext4-journalled", "release"), args.fs == "ext4-journalled",
                                args.fs == "release", arch, args.smp, args.storage)
        if code and args.failure_dir:
            failed = args.failure_dir.resolve()
            failed.mkdir(parents=True, exist_ok=False)
            saved = failed / runtime_rootfs.name
            shutil.copy2(runtime_rootfs, saved)
            record = {"architecture": arch, "exit_code": code, "command": command, "cpus": args.smp,
                      "scope": "failed-qemu-guest-disk", "disk": saved.name,
                      "disk_sha256": hashlib.sha256(saved.read_bytes()).hexdigest(),
                      "kernel_sha256": hashlib.sha256(kernel.read_bytes()).hexdigest()}
            (failed / "result.json").write_text(json.dumps(record, indent=2) + "\n")
        if code == 124:
            print("[qemu-distro] timeout before required OS completion markers", file=sys.stderr)
        return code


if __name__ == "__main__":
    raise SystemExit(main())
