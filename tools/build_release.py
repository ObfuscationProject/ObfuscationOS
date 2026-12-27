#!/usr/bin/env python3
"""Build and publish the alpha artifacts (docs/RELEASES.md).

  sdk-record  bind a freshly exported SDK to its kernel revision
  product     make the disk and record both image hashes (xmake rootfs-product)
  package     one architecture's ZIP
  sources     both repositories and the pinned third-party sources
  sums        SHA256SUMS for the selected release set
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tarfile
import tempfile
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools")]
from qemu_desktop import desktop_command  # noqa: E402
from stage_rootfs import ACCEPTANCE_APPS, VERSION  # noqa: E402
from kernel_sdk import validate_sdk  # noqa: E402
from build_compositor import digest  # noqa: E402
from mkarchive import pack  # noqa: E402

ARCHES = {"x86_64": "x86_64", "i386": "i386", "aarch64": "aarch64", "arm32": "arm", "rv64": "riscv64", "rv32": "riscv32",
          "loongarch64": "loongarch64", "mips": "mips", "mips64": "mips64", "ppc": "ppc"}
PORTS = ("musl", "busybox", "wayland", "wayland-protocols", "pixman", "libxkbcommon", "xkeyboard-config", "freetype",
         "harfbuzz", "noto-sans", "noto-sans-mono-cjk", "unihan", "jieba")
SOFTFP = "gcc-mips64-softfp"
INPUTS = {"busybox", "desktop-apps", "compositor", "net-services"}
PROTOCOLS = {"wayland": ("protocol/wayland.xml",),
             "wayland-protocols": ("stable/xdg-shell/xdg-shell.xml", "unstable/text-input/text-input-unstable-v3.xml",
                                   "unstable/xdg-decoration/xdg-decoration-unstable-v1.xml")}
EPOCH = 1767225600
PREFIX = f"ObfuscationOS-{VERSION}"
REPOSITORIES = {"kernel": "https://github.com/ObfuscationProject/ObfuscationKernel",
                "os": "https://github.com/ObfuscationProject/ObfuscationOS"}
NOTICE = re.compile(r"(COPYING|COPYRIGHT|LICENSE)[^/]*")


def encoded(value: dict) -> bytes:
    return (json.dumps(value, indent=2, sort_keys=True) + "\n").encode()


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


@contextmanager
def publishing(out: Path, *, replace=False):
    """Publish only a closed, verified file. Concurrent packagers cannot overwrite one another."""
    out.parent.mkdir(parents=True, exist_ok=True)
    if not replace and out.exists():
        raise FileExistsError(out)
    with tempfile.TemporaryDirectory(dir=out.parent, prefix=".release-") as directory:
        temporary = Path(directory) / out.name
        yield temporary
        temporary.chmod(0o644)
        if replace:
            temporary.replace(out)
        else:
            os.link(temporary, out)


def port(name: str) -> dict:
    if name == SOFTFP:
        pin = json.loads((ROOT / "docs/plans/contracts/mips64-softfp.json").read_text())
        return {"name": name, "version": pin["version"], "archive": Path(pin["source_url"]).name,
                "url": pin["source_url"], "sha256": pin["archive_sha256"],
                "license": "GPL-3.0-or-later WITH GCC-exception-3.1"}
    return json.loads((ROOT / "ports" / name / "port.json").read_text())


def pins() -> dict:
    return {name: port(name) for name in (*PORTS, SOFTFP)}


def protocols() -> dict:
    records = json.loads((ROOT / "protocols/pins.json").read_text())
    for name, pin in records.items():
        if digest(ROOT / "protocols" / name) != pin["sha256"]:
            raise SystemExit(f"protocol differs from its pin: {name}")
    return records


def pinned(archives: Path, pin: dict) -> bytes:
    data = (archives / pin["archive"]).read_bytes()
    if sha(data) != pin["sha256"]:
        raise SystemExit(f"{pin['archive']} differs from its source pin")
    return data


def copyright_text(xml: bytes, name: str) -> bytes:
    blocks = ET.fromstring(xml).findall("copyright")
    if not blocks or any(not block.text for block in blocks):
        raise SystemExit(f"missing protocol copyright: {name}")
    return ("\n".join(block.text.strip() for block in blocks) + "\n").encode()


def licences(archives: Path, records: dict) -> dict[str, bytes]:
    found = {"ObfuscationOS/LICENSE": (ROOT / "LICENSE").read_bytes()}
    for name in protocols():
        found[f"wlroots/{name}.txt"] = copyright_text((ROOT / "protocols" / name).read_bytes(), name)
    for name, pin in records.items():
        data = pinned(archives, pin)
        kept = ROOT / "ports" / name / "LICENSE"
        if kept.is_file():
            found[f"{name}/LICENSE"] = kept.read_bytes()
            continue
        required = set(PROTOCOLS.get(name, ()))
        if name == SOFTFP:
            required.update(("COPYING3", "COPYING.RUNTIME"))
        if name == "freetype":
            required.add("docs/FTL.TXT")
        with tarfile.open(fileobj=io.BytesIO(data), mode="r|*") as archive:
            for member in archive:
                relative = member.name.partition("/")[2]
                if not member.isfile() or not (relative in required or NOTICE.fullmatch(relative)):
                    continue
                content = archive.extractfile(member).read()
                if not content.strip():
                    raise SystemExit(f"empty notice: {member.name}")
                required.discard(relative)
                key = f"{name}/{Path(relative).name}"
                if relative.endswith(".xml"):
                    found[key + ".txt"] = copyright_text(content, relative)
                else:
                    found[key] = content
                if name == SOFTFP and not required:
                    break
        if required or not any(item.startswith(name + "/") and not item.endswith(".xml.txt") for item in found):
            raise SystemExit(f"no licence or missing notices for {name}: {sorted(required)}")
    return found


def sources_list(records: dict) -> str:
    rows = ["Third-party inputs (see ports/ for patches and build recipes).",
            "The MIPS64 binary128 supplement uses GCC soft-fp. See COPYING.RUNTIME for the GCC Runtime Library Exception.",
            "Portions of this software are copyright © 2026 The FreeType Project (https://freetype.org). All rights reserved.", ""]
    for record in records.values():
        rows += [f"{record['name']} {record['version']} ({record['license']})", f"  {record['url']}",
                 f"  sha256 {record['sha256']}"]
    for name, record in protocols().items():
        rows += [f"wlroots 0.18.2 {name} ({record['license']})", f"  {record['url']}", f"  sha256 {record['sha256']}"]
    for name, files in PROTOCOLS.items():
        rows.extend(f"{name} {file} (see LICENSES/{name}/{Path(file).name}.txt)" for file in files)
    return "\n".join(rows) + "\n"


def machine(arch: str, network: bool) -> list[str]:
    command = desktop_command(Path(f"qemu-system-{ARCHES[arch]}"), arch, Path("kernel.bin"), Path("disk.img"),
                              network="user" if network else None, restart=True)
    at = command.index("-display")
    del command[at:at + 2]  # The launcher supplies an explicitly probed local display.
    return [re.sub(r"^rng-random,id=(\w+),filename=.*", r"rng-builtin,id=\1", item)
            + (",snapshot=on" if item.startswith("file=kernel.bin,") else "") for item in command]


def render(name: str, arch: str, **values: str) -> str:
    command = machine(arch, True)
    ram = command[command.index("-m") + 1]
    major, minor = ("10", "2") if arch == "ppc" else ("8", "2")
    values.update(VERSION=VERSION, ARCH=arch, QEMU=command[0], RAM=ram[:-1] + " " + ram[-1] + "iB",
                  MIN=f"{major}.{minor}", MAJOR=major, MINOR=minor)
    text = (ROOT / "config" / name).read_text(encoding="utf-8")
    return re.sub(r"@([A-Z_]+)@", lambda match: values[match[1]], text)


def start_sh(arch: str) -> str:
    return render("start.sh.in", arch, ONLINE=shlex.join(machine(arch, True)[1:]),
                  OFFLINE=shlex.join(machine(arch, False)[1:]))


def start_cmd(arch: str) -> str:
    online, offline = machine(arch, True)[1:], machine(arch, False)[1:]
    if any(re.search(r'[\s"%^&|<>!]', item) for item in online + offline):
        raise SystemExit("a QEMU argument needs quoting in start.cmd")
    return render("start.cmd.in", arch, ONLINE=" ".join(online), OFFLINE=" ".join(offline)).replace("\n", "\r\n")


def readme(arch: str, commits: dict[str, str], qemu_version: str) -> str:
    return render("release-readme.txt", arch, QEMU_VERSION=qemu_version,
                  KERNEL=f"{REPOSITORIES['kernel']}/tree/{commits['kernel']}",
                  OS=f"{REPOSITORIES['os']}/tree/{commits['os']}")


def commit(value: str) -> str:
    if not re.fullmatch(r"[0-9a-f]{40}", value):
        raise ValueError("expected a full commit id")
    return value


def revision(repo: Path) -> str:
    if not (repo / ".git").exists():
        return commit((repo / ".head").read_text().strip())
    git = ["git", "--no-optional-locks", "-C", str(repo)]
    if subprocess.run([*git, "diff", "--quiet", "HEAD", "--"]).returncode:
        raise SystemExit(f"release requires committed sources: {repo}")
    return commit(subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip())


def sdk_record(args) -> Path:
    manifest = validate_sdk(args.sdk, args.arch, "release")
    path = args.sdk.with_name(args.sdk.name + ".release.json")
    record = {"kernel": revision(args.kernel_repo), "manifest_sha256": digest(args.sdk / "manifest.json")}
    if manifest.get("kernel_commit", record["kernel"]) != record["kernel"]:
        raise SystemExit("SDK kernel revision differs from export checkout")
    with publishing(path, replace=True) as temporary:
        temporary.write_bytes(encoded(record))
    return path


def sdk_identity(sdk: Path, arch: str) -> dict:
    manifest = validate_sdk(sdk, arch, "release")
    identity = digest(sdk / "manifest.json")
    sidecar = sdk.with_name(sdk.name + ".release.json")
    revisions = set()
    if sidecar.is_file():
        export = json.loads(sidecar.read_bytes())
        if export["manifest_sha256"] != identity:
            raise SystemExit("SDK differs from the recorded kernel export")
        revisions.add(commit(export["kernel"]))
    if "kernel_commit" in manifest:
        revisions.add(commit(manifest["kernel_commit"]))
    if sdk.parts[-4:] == ("build", "sdk", arch, "release") and (sdk.parents[3] / ".head").is_file():
        # Per-architecture source snapshots carry the revision copied at export.
        revisions.add(commit((sdk.parents[3] / ".head").read_text().strip()))
    if not revisions:
        raise SystemExit("missing SDK revision, run sdk-record at kernel export")
    if len(revisions) != 1:
        raise SystemExit("conflicting SDK kernel revisions")
    return {"manifest_sha256": identity, "abi": manifest["abi_version"], "kernel": revisions.pop(),
            "arch": manifest["arch"], "mode": manifest["mode"]}


def product(args) -> Path:
    """Only the release build graph supplies these fixed image paths."""
    if args.mode != "release":
        raise SystemExit("rootfs-product requires release mode")
    build, sdk = args.build.resolve(), args.sdk.resolve()
    identity = sdk_identity(sdk, args.arch)
    commits = {"os": revision(ROOT), "kernel": identity["kernel"]}
    epoch = int(os.environ.get("SOURCE_DATE_EPOCH", EPOCH))
    inputs = {}
    paths = {ROOT, build, sdk}
    for name, expected_hash in args.input:
        directory = Path(name).resolve()
        manifest = directory / "manifest.json"
        payload = manifest.read_bytes()
        if sha(payload) != expected_hash:
            raise SystemExit(f"product input manifest changed after staging: {directory}")
        data = json.loads(payload)
        if data["mode"] != "release" or data["architecture"] != args.arch:
            raise SystemExit(f"wrong product input profile: {directory}")
        if data["name"] == "compositor" and data["kernel_sdk_manifest_sha256"] != identity["manifest_sha256"]:
            raise SystemExit("compositor built against another SDK")
        for name, expected in data.get("sources", {}).items():
            if digest(ROOT / name) != expected:
                raise SystemExit(f"rebuild {directory}: stale source {name}")
        if data["driver_sha256"] != digest(ROOT / "tools/musl_cc.py"):
            raise SystemExit(f"rebuild {directory}: stale target compiler driver")
        inputs[data["name"]] = expected_hash
        paths.update((directory, Path(data["musl_build"]).resolve()))
        # BusyBox and musl compile in temporary siblings of their output.
        if len(directory.parent.parts) > 2:
            paths.add(directory.parent)
        profile = directory / ("driver/profile.json" if data["name"] == "busybox" else "driver.json")
        for flag in json.loads(profile.read_bytes())["prefix_maps"]:
            paths.add(Path(flag.removeprefix("-ffile-prefix-map=").rsplit("=", 1)[0]))
    root, disk, kernel = build / "rootfs-product", build / "rootfs.product.img", build / "distro/kernel.bin"
    required = INPUTS | ({"packages"} if (root / "bin/pkg").is_file() else set())
    if set(inputs) != required or len(args.input) != len(required):
        raise SystemExit("incomplete product inputs")
    if (any((root / "bin" / name).exists() for name in ACCEPTANCE_APPS) or
            not (root / "bin/wldesktop").is_file() or os.path.lexists(root / "etc/gui-reports") or
            (root / "etc/services.conf").read_bytes() != (ROOT / "config/services-desktop.conf").read_bytes() or
            (root / "etc/netd.conf").read_bytes() != (ROOT / "config/netd-product.conf").read_bytes()):
        raise SystemExit("not a product desktop root")
    archive = (build / "boot.product.okar").read_bytes()
    boot = build / "product-boot"
    modules = set((boot / "lib/modules").glob("*.okmod"))
    if (not modules or any(not module.is_file() for module in modules) or
            set(boot.rglob("*")) != {boot / "lib", boot / "lib/modules", *modules} or
            archive != pack(boot) or archive not in kernel.read_bytes()):
        raise SystemExit("kernel does not contain the product boot archive")
    command = [sys.executable, "-B", str(ROOT / "tools/mkext4.py"), "--format", "journalled", "--size", "256M",
               "--root", str(root), "--out", str(disk), "--source-date-epoch", str(epoch),
               "--identity", f"{PREFIX}/{args.arch}/{commits['os']}/{commits['kernel']}"]
    if args.e2fsprogs:
        command += ["--e2fsprogs", str(args.e2fsprogs), "--e2fsprogs-manifest-sha256", args.e2fsprogs_manifest_sha256]
    subprocess.run(command, check=True)
    record = {"profile": "rootfs-product", "version": VERSION, "arch": args.arch, "mode": args.mode,
              "commits": commits, "sdk": identity, "source_date_epoch": epoch, "inputs": inputs,
              "e2fsprogs_manifest_sha256": args.e2fsprogs_manifest_sha256, "pins": pins(), "protocols": protocols(),
              "images": {"kernel.bin": digest(kernel), "disk.img": digest(disk)},
              "local": {"sdk": str(sdk), "paths": sorted(map(str, paths))}}
    out = build / "product.json"
    with publishing(out, replace=True) as temporary:
        temporary.write_bytes(encoded(record))
    return out


def check_record(record: dict, expected: str | None) -> None:
    arch = record["arch"]
    if (arch not in ARCHES or (expected and expected != arch) or record["profile"] != "rootfs-product" or
            record["mode"] != "release" or record["version"] != VERSION):
        raise SystemExit("wrong product architecture, profile, version or mode")
    sdk = record["sdk"]
    if (sdk["arch"] != arch or sdk["mode"] != "release" or sdk["kernel"] != record["commits"]["kernel"] or
            not 0 < record["source_date_epoch"] <= 0x7fffffff or
            set(record["inputs"]) not in (INPUTS, INPUTS | {"packages"}) or
            set(record["images"]) != {"kernel.bin", "disk.img"} or
            any(not re.fullmatch("[a-f0-9]{64}", value) for value in
                [*record["inputs"].values(), *record["images"].values(), sdk["manifest_sha256"]])):
        raise SystemExit("inconsistent product record or SDK")
    if record["pins"] != pins() or record["protocols"] != protocols():
        raise SystemExit("product source pins changed")


def checked(args) -> tuple[dict, dict]:
    record = json.loads(args.record.read_bytes())
    local = record.pop("local")
    check_record(record, args.arch)
    arch, commits = record["arch"], record["commits"]
    if (record["sdk"] != sdk_identity(args.sdk or Path(local["sdk"]), arch) or
            commits["os"] != revision(ROOT) or
            (args.kernel_commit and commits["kernel"] != args.kernel_commit) or
            (args.os_commit and commits["os"] != args.os_commit)):
        raise SystemExit("product SDK or source revision mismatch")
    images = {}
    for name, path in (("kernel.bin", args.kernel or args.record.parent / "distro/kernel.bin"),
                       ("disk.img", args.rootfs or args.record.parent / "rootfs.product.img")):
        data = path.read_bytes()
        if sha(data) != record["images"][name]:
            raise SystemExit(f"{name} does not match the product build")
        if any(os.fsencode(prefix) in data for prefix in {*local["paths"], str(ROOT), str(args.record.resolve().parent)}):
            raise SystemExit(f"{name} contains a build directory path")
        images[name] = data
    return record, images


def package(args) -> Path:
    record, files = checked(args)
    arch = record["arch"]
    top = f"{PREFIX}-{arch}"
    files.update({"BUILD.json": encoded(record), "README.txt": readme(arch, record["commits"], args.qemu_version).encode(),
                  "start.sh": start_sh(arch).encode(), "start.cmd": start_cmd(arch).encode(),
                  "SOURCES.txt": sources_list(record["pins"]).encode()})
    files.update({f"LICENSES/{name}": value for name, value in licences(args.archives, record["pins"]).items()})
    out = args.out / f"{top}.zip"
    with publishing(out) as temporary:
        with zipfile.ZipFile(temporary, "x") as archive:
            for name in sorted(files):
                entry = zipfile.ZipInfo(f"{top}/{name}", (2026, 1, 1, 0, 0, 0))
                entry.create_system = 3
                entry.external_attr = (0o100755 if name == "start.sh" else 0o100644) << 16
                archive.writestr(entry, files[name], compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
        with zipfile.ZipFile(temporary) as archive:
            if archive.namelist() != [f"{top}/{name}" for name in sorted(files)] or archive.testzip():
                raise SystemExit("invalid release ZIP")
    return out


def sources(args) -> Path:
    record, images = checked(args)
    del images
    top = f"{PREFIX}-sources"
    out = args.out / f"{top}.tar"
    members = {}
    for name, repository in (("kernel", args.kernel_repo), ("os", ROOT)):
        label = REPOSITORIES[name].split("/")[-1]
        revision_id = commit(record["commits"][name])
        payload = subprocess.check_output(["git", "-C", str(repository), "archive", "--format=tar",
                                           f"--prefix={label}/", revision_id])
        with tarfile.open(fileobj=io.BytesIO(payload)) as tree:
            if tree.pax_headers.get("comment") != revision_id:
                raise SystemExit(f"wrong git archive for {label}")
        members[f"{label}-{revision_id[:12]}.tar"] = payload
    for pin in record["pins"].values():
        members[f"ports/{pin['archive']}"] = pinned(args.archives, pin)
    with publishing(out) as temporary:
        with tarfile.open(temporary, "x", format=tarfile.PAX_FORMAT) as archive:
            for name, data in sorted(members.items()):
                entry = tarfile.TarInfo(f"{top}/{name}")
                entry.size, entry.mode, entry.mtime = len(data), 0o644, EPOCH
                archive.addfile(entry, io.BytesIO(data))
        with tarfile.open(temporary) as archive:
            if archive.getnames() != [f"{top}/{name}" for name in sorted(members)]:
                raise SystemExit("incomplete source archive")
            for name, data in members.items():
                if archive.extractfile(f"{top}/{name}").read() != data:
                    raise SystemExit(f"source archive mismatch: {name}")
    return out


def sums(directory: Path, arches=ARCHES) -> Path:
    source = directory / f"{PREFIX}-sources.tar"
    files = [source, *(directory / f"{PREFIX}-{arch}.zip" for arch in arches)]
    if any(path.is_symlink() or not path.is_file() for path in files):
        raise SystemExit("incomplete release: require the source tar and every selected ZIP")
    with tarfile.open(source) as archive:
        expected = set()
        commits = {}
        for name, url in REPOSITORIES.items():
            label = url.split("/")[-1]
            matches = [item for item in archive if item.name.startswith(f"{source.stem}/{label}-")]
            if len(matches) != 1:
                raise SystemExit(f"missing or duplicate {label} source")
            with tarfile.open(fileobj=archive.extractfile(matches[0])) as tree:
                commits[name] = commit(tree.pax_headers["comment"])
            expected.add(f"{source.stem}/{label}-{commits[name][:12]}.tar")
        for pin in pins().values():
            name = f"{source.stem}/ports/{pin['archive']}"
            expected.add(name)
            if sha(archive.extractfile(name).read()) != pin["sha256"]:
                raise SystemExit(f"source checksum mismatch: {name}")
        if sorted(archive.getnames()) != sorted(expected):
            raise SystemExit("unexpected source inventory")
    for arch, path in zip(arches, files[1:]):
        with zipfile.ZipFile(path) as archive:
            record = json.loads(archive.read(f"{path.stem}/BUILD.json"))
            check_record(record, arch)
            required = {"BUILD.json", "README.txt", "SOURCES.txt", "start.sh", "start.cmd", "kernel.bin", "disk.img",
                        "LICENSES/ObfuscationOS/LICENSE", "LICENSES/freetype/FTL.TXT", f"LICENSES/{SOFTFP}/COPYING.RUNTIME"}
            if (record["commits"] != commits or "local" in record or archive.testzip() or
                    any(f"{path.stem}/{name}" not in archive.namelist() for name in required)):
                raise SystemExit(f"{path.name} differs from the release set")
            for name in ("kernel.bin", "disk.img"):
                if sha(archive.read(f"{path.stem}/{name}")) != record["images"][name]:
                    raise SystemExit(f"image mismatch in {path.name}")
    out = directory / "SHA256SUMS"
    with publishing(out, replace=True) as temporary:
        temporary.write_text("".join(f"{digest(path)}  {path.name}\n" for path in sorted(files)))
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    export = commands.add_parser("sdk-record")
    export.add_argument("--kernel-repo", required=True, type=Path)
    build = commands.add_parser("product")
    build.add_argument("--build", type=Path, required=True)
    build.add_argument("--mode", required=True, choices=("release",))
    build.add_argument("--input", action="append", nargs=2, metavar=("DIRECTORY", "MANIFEST_SHA256"), required=True)
    build.add_argument("--e2fsprogs", type=Path)
    build.add_argument("--e2fsprogs-manifest-sha256")
    for command in (build, export):
        command.add_argument("--arch", required=True, choices=ARCHES)
        command.add_argument("--sdk", type=Path, required=True)
    one = commands.add_parser("package")
    one.add_argument("--qemu-version", required=True, help="QEMU version used in qualification")
    source = commands.add_parser("sources")
    source.add_argument("--kernel-repo", required=True, type=Path)
    for command in (one, source):
        command.add_argument("--record", required=True, type=Path, help="rootfs-product's product.json")
        command.add_argument("--arch", required=command is one, choices=ARCHES)
        command.add_argument("--kernel", type=Path)
        command.add_argument("--rootfs", type=Path)
        command.add_argument("--sdk", type=Path)
        command.add_argument("--archives", required=True, type=Path)
        command.add_argument("--kernel-commit", type=commit, help="expected revision")
        command.add_argument("--os-commit", type=commit, help="expected revision")
    total = commands.add_parser("sums")
    total.add_argument("--arch", action="append", choices=ARCHES, help="repeat for a subset, default all ten")
    for command in (one, source, total):
        command.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    try:
        if args.command == "sums":
            made = sums(args.out, sorted(set(args.arch or ARCHES)))
        else:
            made = {"sdk-record": sdk_record, "product": product, "package": package, "sources": sources}[args.command](args)
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError, zipfile.BadZipFile, subprocess.CalledProcessError) as e:
        raise SystemExit(f"release failed: {e}") from e
    print(f"[release] {made} {made.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
