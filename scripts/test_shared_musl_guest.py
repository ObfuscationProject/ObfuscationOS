#!/usr/bin/env python3
"""Run the dynamic musl guest programs in QEMU (scope=qemu-guest-execution).

The image is the full-profile ext4 root staged with an admitted shared musl
guest-program build (`xmake f --shared_musl_build=... && xmake -b rootfs-ext4`).
From the native console shell the harness runs, each as its own process:

  dyn-hello    PT_INTERP startup through musl's ld.so, relocation, TLS, stdio
  dyn-dlopen   dlopen of a shared object: PROT_EXEC file mappings, constructor,
               symbols, dynamic TLS in two threads, dladdr, a missing object
  dyn-pthread  threads, per-thread TLS, deferred cancellation and cleanup
  cxx-probe    (when staged) C++ on hosted libstdc++: exceptions, iostream,
               std::thread, futures
  dyn-missing  negative control: its PT_INTERP names no file, so execve fails
               with ENOENT before commit and the shell continues

then a native pipeline (`hello | cat`) and dyn-hello once more. Each check is
recorded; a kernel OK_TEST_FAIL line stops the run. The receipt is evidence
only for the exact kernel, image and QEMU bytes it records.
"""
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
import time
from pathlib import Path

from qemu_distro import command_for

PROMPT = b"oksh> "
TESTS = "/usr/libexec/shared-musl-tests/"
CHECKS = (
    ("dynamic", "dyn-hello", rb"OK_SHARED_MUSL_DYNAMIC interpreter=pass auxv=pass relocation=pass tls=pass "
                             rb"errno=pass objects=\d+ stdio=pass"),
    ("dlopen", "dyn-dlopen", rb"OK_SHARED_MUSL_DLOPEN open=pass symbol=pass constructor=pass tls=pass "
                             rb"thread_tls=pass dladdr=pass missing=pass"),
    ("pthread", "dyn-pthread", rb"OK_SHARED_MUSL_PTHREAD threads=pass join=pass tls=pass cancel=pass cleanup=pass"),
)
# With a hosted libstdc++ build staged: a C++ program over musl's libc.so.
CXX_CHECK = ("cxx", "cxx-probe", rb"OK_SHARED_MUSL_CXX exceptions=pass iostream=pass threads=pass futures=pass "
                                 rb"library=pass")


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def kernel_failure(serial: bytes) -> str | None:
    match = re.search(rb"^OK_TEST_FAIL [^\r\n]*", serial, re.M)
    return match.group(0).decode(errors="replace") if match else None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--qemu", type=Path, required=True)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--rootfs", type=Path, required=True)
    parser.add_argument("--shared-build", type=Path, required=True, help="The staged shared musl guest-program build")
    parser.add_argument("--out", type=Path, required=True, help="New receipt directory")
    parser.add_argument("--timeout", type=float, default=300)
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=False)
    kernel, disk = output / "kernel-input.bin", output / "rootfs.ext4.img"
    shutil.copyfile(args.kernel, kernel)
    shutil.copyfile(args.rootfs, disk)
    manifest = json.loads((args.shared_build / "manifest.json").read_text())
    loader = manifest["loader_path"]
    inode = subprocess.run(["debugfs", "-R", "stat " + loader, str(disk)], capture_output=True, text=True)
    if "Type: symlink" not in inode.stdout:
        raise SystemExit("rootfs has no musl loader link: stage it with --shared_musl_build")
    record = {"scope": "qemu-guest-execution", "architecture": args.arch, "status": "running",
              "loader": loader, "checks": {},
              "inputs": {"kernel": digest(kernel), "rootfs": digest(disk), "qemu": digest(args.qemu.resolve()),
                         "shared_musl_manifest": digest(args.shared_build / "manifest.json"),
                         "runner": digest(Path(__file__).resolve())}}
    command = command_for(args.qemu.resolve(), args.arch, kernel, disk, "none", native_profile=args.arch == "ppc")
    record["command"] = command
    serial = bytearray()
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert process.stdin is not None and process.stdout is not None

    def receive(predicate, budget):
        deadline = time.monotonic() + budget
        while not predicate():
            if time.monotonic() >= deadline:
                raise RuntimeError("timeout waiting for the guest")
            readable, _, _ = select.select([process.stdout], [], [], .1)
            if readable:
                chunk = os.read(process.stdout.fileno(), 8192)
                if not chunk:
                    raise RuntimeError("QEMU exited")
                serial.extend(chunk)
                if failure := kernel_failure(serial):
                    raise RuntimeError("kernel stopped the guest: " + failure)

    def run(line: bytes, budget: float) -> bytes:
        start = len(serial)
        process.stdin.write(line + b"\n")
        process.stdin.flush()
        receive(lambda: PROMPT in serial[start + len(line):], budget)
        return bytes(serial[start:])

    def program(name: str, marker: bytes, key: str) -> None:
        text = run((TESTS + name).encode(), args.timeout)
        passed = re.search(marker, text) is not None and b"OK_SHARED_MUSL_FAIL" not in text
        failure = re.search(rb"OK_SHARED_MUSL_FAIL[^\r\n]*", text)
        record["checks"][key] = "pass" if passed else "FAIL"
        if not passed:
            record.setdefault("failures", {})[key] = (failure.group(0) if failure else text[-600:]).decode(
                errors="replace")

    try:
        receive(lambda: b"OK_DISTRIBUTION boot=complete" in serial and PROMPT in serial, args.timeout)
        if b"OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw" not in serial:
            raise RuntimeError("root was not mounted read-write from ext4")
        policy = re.search(rb"OK_ROOT_TIMESTAMPS policy=(\S+)", serial)
        record["root_timestamps"] = policy.group(1).decode() if policy else None
        if record["root_timestamps"] != "maintained":
            raise RuntimeError("root timestamps are not maintained: build distro_image with --shared_musl_build")
        for key, name, marker in (*CHECKS, *([CXX_CHECK] if manifest.get("cxx") else [])):
            program(name, marker, key)
        # Negative control: the exec fails before commit and the shell survives.
        text = run((TESTS + "dyn-missing").encode(), args.timeout)
        missing = (b"No such file or directory" in text and b"OK_SHARED_MUSL" not in text)
        record["checks"]["missing_interpreter"] = "pass" if missing else "FAIL"
        if not missing:
            record.setdefault("failures", {})["missing_interpreter"] = text[-600:].decode(errors="replace")
        native = b"hello from ObfuscationOS userland" in run(b"hello | cat", 60)
        record["checks"]["native_after"] = "pass" if native else "FAIL"
        program("dyn-hello", CHECKS[0][2], "dynamic_again")
        failed = sorted(key for key, value in record["checks"].items() if value != "pass")
        record["passed"] = len(record["checks"]) - len(failed)
        record["status"] = "pass" if not failed else "fail"
        if failed:
            record["failure"] = "checks failed: " + ", ".join(failed)
    except (RuntimeError, OSError) as error:
        record["status"] = "fail"
        record["failure"] = str(error)
    finally:
        process.terminate()
        try:
            process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        (output / "serial.log").write_bytes(serial)
        record["serial_sha256"] = digest(output / "serial.log")
        (output / "result.json").write_text(json.dumps(record, indent=2) + "\n")
        disk.unlink(missing_ok=True)
    checks = " ".join(f"{key}={value}" for key, value in record["checks"].items())
    print(f"[shared-musl] {args.arch}: {record['status']} {checks} ({output})")
    if record["status"] != "pass" and record.get("failure"):
        print(f"[shared-musl] {args.arch}: {record['failure']}")
    return 0 if record["status"] == "pass" else 1


if __name__ == "__main__":
    sys.exit(main())
