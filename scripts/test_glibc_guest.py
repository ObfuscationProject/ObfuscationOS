#!/usr/bin/env python3
"""Exercise a pinned glibc runtime and its probes on a private full root in QEMU TCG."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools")]

from build_glibc import PORT, PROFILES, inventory, package
from qemu_distro import SMP_PROFILES, smp_fields, smp_problem
from musl_source import digest
import oap
from test_packages import Guest
import test_shared_musl_guest as musl

BIN = "/usr/libexec/glibc-tests/"
CASES = {"static": "static probe", "dynamic": "dynamic probe", "dlopen": "features dlopen",
         "tls": "features tls", "threads": "features threads", "clocks": "features clocks",
         "locale": "features locale", "iconv": "features iconv",
         "files": "resolve files", "dns": "resolve dns", "signals": "features signals",
         "terminal": "features terminal"}
REQUIRED = {"static", "dynamic", "sysv", "low", "plugin.so", "features", "resolve", "abi"}
ABI_CONTROLS = {"set_robust_list": 0, "futex_WAIT_PRIVATE": -11, "futex_WAKE_PRIVATE": 0,
                "prlimit64_STACK": 0, "statx": 0, "getrandom": 8, "sigaltstack": 0}


def directory(root, relative):
    for part in Path(relative).parts:
        root = root / part
        if root.is_symlink():
            raise ValueError(f"unexpected symlink in fixture path: {root}")
        root.mkdir(exist_ok=True)
    return root


def extract_package(build, version, producer, files):
    filename = oap.package_filename("glibc", version)
    blob = (build / "packages" / filename).read_bytes()
    oap.check_producer(filename, blob, producer)
    package = oap.parse(blob)
    if (package["name"], package["version"], package["layout"], package["arch"], package["exports"]) != (
            "glibc", version, "store", "x86_64", []):
        raise ValueError("unexpected glibc package identity")
    files.mkdir(parents=True)
    for entry in package["entries"]:
        path = files / entry["path"]
        if entry["kind"] == "dir":
            path.mkdir()
        elif entry["kind"] == "file":
            path.write_bytes(entry["data"])
        else:
            raise ValueError("unexpected link in glibc package")
        path.chmod(entry["mode"])


def stage(root, build, pin, arch):
    manifest = build / "manifest.json"
    raw = manifest.read_bytes()
    if hashlib.sha256(raw).hexdigest() != pin:
        raise ValueError("glibc manifest hash mismatch")
    data = json.loads(raw)
    port = json.loads(PORT.read_bytes())
    loader = Path(PROFILES[arch].loader)
    if (data["architecture"], data["version"], data["archive_sha256"], data["loader"]) != (
            arch, port["version"], port["sha256"], str(loader)):
        raise ValueError("glibc build identity mismatch")
    store = directory(root, "var/pkg/store") / "glibc"
    store.mkdir()
    files = store / port["version"] / "files"
    if (data["schema"], data["status"]) == (2, "staged"):
        shutil.copytree(build / "package", files, symlinks=True)
        if inventory(files) != data["runtime"]:
            raise ValueError("glibc runtime inventory mismatch")
    elif (data["schema"], data["status"]) == (1, "built") and arch == "x86_64":
        extract_package(build, port["version"], data["package"]["producer"], files)
    else:
        raise ValueError("glibc build identity mismatch")
    (store / "cur").symlink_to(port["version"])
    # OAP 1 exports only commands. Model the reserved interpreter link here,
    # never in stage_rootfs or the package's own namespace.
    link = directory(root, loader.parent.as_posix()[1:]) / loader.name
    target = "cur/files/lib/" + loader.name
    # The journalled root supports inline ext4 symlinks only (under 60 bytes).
    if len("../var/pkg/store/glibc/" + target) >= 60:
        (store / "ld.so").symlink_to(target)
        target = "ld.so"
    link.symlink_to("../var/pkg/store/glibc/" + target)
    if not link.is_file() or not (files / "lib/libc.so.6").is_file():
        raise ValueError("missing package runtime")

    tests = data["tests"]
    names = REQUIRED | ({"exceptions"} if tests["libstdcxx"] else set())
    if set(tests["programs"]) != names:
        raise ValueError("glibc probe set mismatch")
    dest = directory(root, "usr/libexec") / "glibc-tests"
    dest.mkdir()
    for name in sorted(names):
        source = build / "tests" / name
        shutil.copyfile(source, dest / name, follow_symlinks=False)
        if (dest / name).is_symlink() or digest(dest / name) != tests["programs"][name]:
            raise ValueError("probe hash mismatch: " + name)
        (dest / name).chmod(0o755)

    etc = directory(root, "etc")
    for name, content in {"hosts": "127.0.0.1 localhost\n192.0.2.41 glibc-files.test\n",
                          "nsswitch.conf": "hosts: files dns\n",
                          "resolv.conf": "nameserver 127.0.0.1\noptions attempts:1 timeout:2\n"}.items():
        path = etc / name
        if path.is_symlink():
            path.unlink()
        path.write_text(content)
    return data


def survey(lines, record):
    # Record optional operations even when the stock libc has a fallback.
    values = {}
    keys = []
    for line in lines:
        match = re.fullmatch(r"([a-z/][A-Za-z0-9_/]*)=(-?[0-9]+)", line)
        if match:
            name, value = match.groups()
            if name == "auxv_key":
                keys.append(int(value))
            else:
                values[name] = int(value)
    record.update(auxv_keys=keys, syscalls=values)
    return (all(values.get(name) == expected for name, expected in ABI_CONTROLS.items())
            and values.get("clone3", 0) > 0 and values["clone3"] == values.get("wait4")
            and values.get("readlink_exe", 0) > 0)


def exercise(guest, cxx, record, shared_musl=False):
    guest.boot()
    if b"OK_DISTRIBUTION boot=complete" not in guest.serial or b"OK_ROOT_TIMESTAMPS policy=maintained" not in guest.serial:
        raise RuntimeError("need a completed maintenance boot with maintained root timestamps")

    arch = record["architecture"]
    if record["cpus"] > 1:
        for line in guest.serial.decode(errors="replace").splitlines():
            fields = smp_fields(line)
            if fields is not None:
                record["smp"] = fields
                problem = smp_problem(fields, arch, record["cpus"])
                if problem:
                    raise RuntimeError(problem)
                break
        else:
            raise RuntimeError("missing SMP hardware report")

    def check(key, command, marker=None):
        output = guest.run(command + " && echo EXIT_ZERO")
        lines = output.splitlines()
        if isinstance(marker, bytes):
            matched = re.search(marker, output.encode()) is not None and "OK_SHARED_MUSL_FAIL" not in output
        else:
            matched = marker is None or marker in lines
        if key == "abi_survey":
            matched = survey(lines, record) and matched
        passed = matched and "EXIT_ZERO" in lines and "GLIBC_FAIL" not in output
        record["checks"][key] = "pass" if passed else "FAIL"
        if not passed:
            diagnostic = [line for line in lines if line and
                          (not line.startswith(("OK_", "oksh>")) or "fault=contained" in line)]
            record.setdefault("failures", {})[key] = "\n".join(diagnostic)[-1200:]
        print(key, record["checks"][key], flush=True)

    check("abi_survey", BIN + "abi", "GLIBC_ABI_DONE=1")
    for key, args in CASES.items():
        check(key, BIN + args, "GLIBC_PASS " + key)
    if cxx:
        check("exceptions", BIN + "exceptions", "GLIBC_PASS exceptions")
    else:
        record["skipped"] = {"exceptions": "no producer libstdc++.a"}
    for name in ("sysv", "low"):
        check(name, BIN + "abi " + BIN + name + " probe", "GLIBC_PASS dynamic")
    check("loader_cli", BIN + "abi " + PROFILES[arch].loader + " --verify " + BIN + "sysv")
    if shared_musl:
        _, program, pattern = musl.CHECKS[0]
        check("musl_after", musl.TESTS + program, pattern)
    check("native_after", "hello | cat", "hello from ObfuscationOS userland")
    check("dynamic_again", BIN + "dynamic probe", "GLIBC_PASS dynamic")


def passed(record):
    required = set(CASES) | {"abi_survey", "exceptions", "sysv", "low", "loader_cli", "native_after", "dynamic_again"}
    checks = record["checks"]
    return required <= checks.keys() and all(result == "pass" for result in checks.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=PROFILES, required=True)
    for name in ("qemu", "kernel", "root", "build", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--manifest-sha256", required=True)
    parser.add_argument("--smp", type=int, choices=(1, 2), default=1)
    parser.add_argument("--timeout", type=float, default=300)
    args = parser.parse_args()
    if args.smp > 1 and args.arch not in SMP_PROFILES:
        parser.error(f"{args.arch} cannot bring two CPUs online")
    out = args.out.resolve()
    out.mkdir(parents=True)
    record = dict(scope="qemu-guest-execution", architecture=args.arch, cpus=args.smp, status="fail", checks={},
                  kernel=digest(args.kernel), qemu=digest(args.qemu), runner=digest(Path(__file__)),
                  glibc_manifest=args.manifest_sha256)
    log = out / "serial.log"
    try:
        with tempfile.TemporaryDirectory(dir=out) as tmp:
            root, disk = Path(tmp) / "root", Path(tmp) / "disk.img"
            shutil.copytree(args.root, root, symlinks=True)
            data = stage(root, args.build, args.manifest_sha256, args.arch)
            subprocess.run([sys.executable, ROOT / "tools/mkext4.py", "--root", root, "--out", disk,
                            "--size", "64M", "--format", "journalled"], check=True)
            record["rootfs"] = digest(disk)
            guest = Guest(args, disk, log, qemu_args=("-accel", "tcg", "-nic", "none", "-smp", str(args.smp)))
            try:
                record["command"] = guest.process.args
                exercise(guest, data["tests"]["libstdcxx"], record, (root / musl.TESTS[1:] / "dyn-hello").is_file())
            finally:
                guest.kill()
            if passed(record):
                if data["schema"] == 2:
                    # Package only the verified snapshot used to make this guest disk.
                    files = root / "var/pkg/store/glibc" / data["version"] / "files"
                    if inventory(files) != data["runtime"]:
                        raise ValueError("runtime changed during qualification")
                    record["package"] = package(files, args.build, out, args.arch, data["version"])
                record["status"] = "pass"
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        record["failure"] = str(error)
        print(error, file=sys.stderr)
    finally:
        if log.exists():
            record["serial_sha256"] = digest(log)
        (out / "result.json").write_text(json.dumps(record, indent=2) + "\n")
    return int(record["status"] != "pass")


if __name__ == "__main__":
    sys.exit(main())
