"""Run an installed package in a disposable maintenance guest."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import secrets
import select
import shlex
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request

import app_sdk
import oap
from qemu_distro import command_for
from static_elf import inspect_static_elf


def qemu_name(arch):
    return "qemu-system-" + {"arm32": "arm", "rv32": "riscv32", "rv64": "riscv64"}.get(arch, str(arch))


def missing_tools(args):
    issues = [f"missing executable: {tool}. Install e2fsprogs and check PATH."
              for tool in ("debugfs", "resize2fs") if not shutil.which(tool)]
    qemu = args.qemu or qemu_name(args.arch)
    if not shutil.which(qemu):
        issues.append(f"missing executable: {qemu}. Install QEMU for {args.arch} or set OK_APP_QEMU.")
    return issues


def options(parser):
    parser.add_argument("--pub", type=Path, help="install the existing signed output with this public key instead of rebuilding")
    parser.add_argument("--image", help="development tar file or HTTPS URL")
    parser.add_argument("--image-sha256")
    parser.add_argument("--kernel", type=Path)
    parser.add_argument("--rootfs", type=Path)
    parser.add_argument("--probe", type=Path, help="native window-probe from the development image build")
    parser.add_argument("--display", default="sdl")
    parser.add_argument("--timeout", type=float, default=300)
    parser.add_argument("--gdb", type=int, metavar="PORT")


def image(args, work, window):
    disk, probe = work / "disk.img", work / "window-probe"
    if not args.image:
        if not args.kernel or not args.rootfs or (window and not args.probe):
            raise ValueError("supply --image or --kernel and --rootfs (also --probe for windows)")
        kernel = work / ("kernel.bin" if args.kernel.suffix == ".bin" else "kernel.elf")
        shutil.copyfile(args.kernel, kernel)
        shutil.copyfile(args.rootfs, disk)
        if window:
            shutil.copyfile(args.probe, probe)
    else:
        if args.kernel or args.rootfs or args.probe:
            raise ValueError("choose an image archive or individual files")
        if args.image.startswith("https://"):
            if not args.image_sha256:
                raise ValueError("a download requires --image-sha256")
            archive = work / "download"
            with urllib.request.urlopen(args.image, timeout=args.timeout) as response, archive.open("xb") as output:
                shutil.copyfileobj(response, output)
        else:
            archive = Path(args.image)
        if args.image_sha256 and app_sdk.digest(archive) != args.image_sha256:
            raise ValueError("image SHA-256 mismatch")
        with tarfile.open(archive) as tar:
            kernel = work / "kernel.bin"
            if args.arch not in ("x86_64", "i386") and "kernel.bin" not in tar.getnames():
                kernel = work / "kernel.elf"
            for target in [kernel, disk, *([probe] if window else [])]:
                try:
                    member = tar.getmember(target.name)
                except KeyError:
                    raise ValueError(f"development image needs {target.name} at the root of the tar") from None
                if not member.isfile():
                    raise ValueError(f"expected regular image member {target.name}")
                with tar.extractfile(member) as source, target.open("xb") as output:
                    shutil.copyfileobj(source, output)
    if window:
        inspect_static_elf(probe.read_bytes(), args.arch)
        probe.chmod(0o755)
    return kernel, disk


def signed_snapshot(out, work, project, sdk, pub):
    public = oap.read_public(pub)
    source = out / "repo"
    filename = oap.package_filename(project["name"], project["version"])
    path = out / "records" / (filename + ".json")
    if not path.is_file():
        raise ValueError(f"missing producer record {path}. Use the --out directory from oksdk package.")
    record = json.loads(path.read_bytes())
    app_sdk.check_target(filename, record, sdk)
    repo = work / "repo"
    repo.mkdir()
    # Copy only the index, signature and packages. Never stage a private key or catalogue.
    for path in [source / "INDEX", source / "INDEX.sig", *source.glob("*" + oap.EXTENSION)]:
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"expected a signed repository file at {path}. Run oksdk repo build and oksdk sign.")
        shutil.copyfile(path, repo / path.name)
    rows = oap.verify_repo(repo, public)
    if not any(r["file"] == filename and r["layout"] == "store" for r in rows):
        raise ValueError(f"signed repository does not contain {filename}")
    oap.check_producer(filename, (repo / filename).read_bytes(), record)
    lines = (repo / "INDEX").read_text().splitlines()
    if lines[1] != "arch " + sdk["arch"]:
        raise ValueError("signed repository architecture mismatch")
    return public, int(lines[2].split()[1])


def stage(work, disk, arch, window, public=None):
    repo = work / "repo"
    if public is None:
        secret = secrets.token_bytes(32)
        public = oap.public_key(secret)
        oap.write_index(repo, arch, 1, secret)
        oap.verify_repo(repo, public)
    key = work / (oap.key_id(public) + ".pub")
    # Guest pkg reads raw hex, while host key files carry a format tag.
    key.write_bytes(public.hex().encode("ascii") + b"\n")
    files = [*sorted(repo.iterdir()), key]
    if window:
        files.append(work / "window-probe")
    subprocess.run(["debugfs", "-f", "-", disk], cwd=work, check=True, capture_output=True,
                   input=b"dump /etc/services.conf services.conf\ndump /bin/pkg guest-pkg\n")
    config = work / "services.conf"
    if config.is_file() and b"service console simple /bin/getty" in config.read_bytes():
        raise ValueError("login image detected. Use a maintenance disk with /bin/oksh on serial and /bin/pkg.")
    if not (work / "guest-pkg").is_file():
        raise ValueError("missing /bin/pkg. Use the matching SDK maintenance disk with package support.")
    # Leave space for both the repository and the installed tree.
    with disk.open("r+b") as stream:
        stream.truncate(disk.stat().st_size + 96 * 1024 * 1024)
    subprocess.run(["resize2fs", disk], check=True)
    commands = ["mkdir /srv/oksdk"]
    for path in files:
        target = "/srv/oksdk/" + path.name
        commands.append(f"write {path.relative_to(work)} {target}")
        mode = "100755" if path.name == "window-probe" else "100644"
        commands.append(f"set_inode_field {target} mode 0{mode}")
        commands.append(f"dump {target} check-{path.name}")
    subprocess.run(["debugfs", "-w", "-f", "-", disk], cwd=work, input="\n".join(commands) + "\n",
                   text=True, capture_output=True, check=True)
    for path in files:
        copy = work / ("check-" + path.name)
        if not copy.is_file() or app_sdk.digest(copy) != app_sdk.digest(path):
            raise ValueError(f"disk staging failed for {path.name}. Use a fresh ext4 maintenance disk with /srv.")


def machine(args, kernel, disk, window):
    arch = args.arch
    qemu = args.qemu or qemu_name(arch)
    if "/" in qemu:
        qemu = str(Path(qemu).resolve())
    command = command_for(Path(qemu), arch, kernel, disk, args.display if window else "none",
                          native_profile=arch == "ppc")
    command += ["-nic", "none"]
    if window:
        if "ramfb" in command:
            index = command.index("ramfb")
            del command[index - 1:index + 1]
        if "-vga" not in command:
            command += ["-vga", "none"]
        mmio = arch in ("aarch64", "arm32", "rv32", "rv64")
        bus = "device" if mmio else "pci"
        seat = ["-device", f"virtio-gpu-{bus},id=gpu0,xres=1024,yres=768",
                "-device", f"virtio-keyboard-{bus},id=seatkbd,display=gpu0",
                "-device", f"virtio-tablet-{bus},id=seattablet,display=gpu0"]
        index = 1 if mmio else len(command)
        command[index:index] = seat
    if args.gdb is not None:
        if not 1 <= args.gdb <= 65535:
            raise ValueError("invalid GDB port")
        command += ["-S", "-gdb", f"tcp:127.0.0.1:{args.gdb}"]
    return command


class Console:
    def __init__(self, process, timeout):
        self.process, self.timeout = process, timeout

    def read(self, interactive=False, *, pending=b"", token=None):
        deadline = time.monotonic() + self.timeout
        output = bytearray()
        endings = (b"oksh> ",)
        if token:
            endings = tuple(token.encode() + status + newline + b"oksh> "
                            for status in (b"", b"-failed") for newline in (b"\n", b"\r\n"))
        if pending or interactive:
            os.set_blocking(self.process.stdin.fileno(), False)
        while not output.endswith(endings):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise RuntimeError("timed out waiting for oksh>. Use a maintenance disk with /bin/pkg. Close interactive windows or increase --timeout.")
            inputs = [self.process.stdout]
            if interactive and not pending:
                inputs.append(sys.stdin.buffer)
            ready, writable, _ = select.select(inputs, [self.process.stdin] if pending else [], [], remaining)
            if writable:
                try:
                    pending = pending[os.write(self.process.stdin.fileno(), pending):]
                except BlockingIOError:
                    pass
            for stream in ready:
                data = os.read(stream.fileno(), 8192)
                if stream != self.process.stdout:
                    pending = data
                    interactive = bool(data)
                    continue
                if not data:
                    raise RuntimeError("guest exited before the shell prompt")
                sys.stdout.buffer.write(data)
                sys.stdout.buffer.flush()
                output.extend(data)
                if b"OK_TEST_FAIL " in output or b"POSIX_CHECK failed:" in output:
                    raise RuntimeError("guest reported failure")
        return output.decode(errors="replace")

    def command(self, words, interactive=False):
        if len(words) > 30 or any(not re.fullmatch("[ -~]*", word) for word in words):
            raise ValueError("guest arguments must be short printable ASCII words")
        token = secrets.token_hex(12)
        # Quoting distinguishes an echoed input line from either completion record.
        line = f"{shlex.join(words)} && echo '{token}' || echo '{token}-failed'"
        if len(line) >= 1024:
            raise ValueError("guest command is too long")
        result = self.read(interactive, pending=(line + "\n").encode(), token=token)
        result = result.removesuffix("oksh> ").rstrip("\r\n")
        if not result.endswith(token):
            raise RuntimeError(f"guest command failed: {words[0]}")
        return result.removesuffix(token).splitlines()


def exercise(console, project, tests, interactive, serial=1):
    if "OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered writer=durable" not in console.read():
        raise RuntimeError("expected a journalled maintenance root")
    name, version = project["name"], project["version"]
    repo = "/srv/oksdk"
    result = console.command(["pkg", "--records", "-K", repo, "-r", repo, "install", name + "=" + version])
    prefix = f"OK_PKG op=install name={name} version={version} from="
    if not any(line.startswith(prefix) and line.endswith(f" serial={serial}") for line in result):
        raise RuntimeError("no matching package installation record")
    command = "/usr/pkg/bin/" + project["exports"][0]
    for test in tests:
        prefix = [repo + "/window-probe", "--app"] if test.get("window") else []
        output = console.command([*prefix, command, *test["args"]], interactive)
        if test.get("expect") and test["expect"] not in output:
            raise RuntimeError(f'missing guest output: {test["expect"]}')


def boot(args, project, work, *, public=None, serial=1, symbols=None):
    run = args.command == "run"
    tests = [{"args": args.arg, "window": "launcher" in project}] if run else project.get("tests")
    if not tests:
        raise ValueError("no project tests. Add tests to app.json or use oksdk run for an interactive window.")
    window = any(t.get("window") for t in tests)
    if window and "launcher" not in project:
        raise ValueError("a window test requires a launcher")
    kernel, disk = image(args, work, window)
    stage(work, disk, args.arch, window, public)
    command = machine(args, kernel, disk, window)
    if args.gdb:
        print(f'GDB symbols: {symbols or work / "symbols"}; target remote 127.0.0.1:{args.gdb}', flush=True)
    with subprocess.Popen(command, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT) as process:
        try:
            exercise(Console(process, args.timeout), project, tests, run, serial)
        finally:
            process.kill()
