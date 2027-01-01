#!/usr/bin/env python3
"""Build and publish the alpha artifacts (docs/RELEASES.md).

  snapshot    export tracked files at HEAD to a new build directory
  sdk-record  bind a freshly exported SDK to its kernel revision
  seed        admit a Ports set and prepare the unsigned offline repository
  product     make the disk and record both image hashes (xmake rootfs-product)
  baseline    record a checksum-verified alpha 2 ZIP for an upgrade
  package     one architecture's ZIP
  sources     recorded repositories and the pinned third-party sources
  sums        SHA256SUMS for the selected release set
"""
from __future__ import annotations

import argparse
import io
import json
import os
from pathlib import Path
import re
import shlex
import struct
import subprocess
import sys
import tarfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools")]
from qemu_desktop import desktop_command  # noqa: E402
from qemu_distro import SMP_PROFILES, sound_args  # noqa: E402
from mips64_softfp import PIN as SOFTFP_PIN  # noqa: E402
import wayland_stage  # noqa: E402
import upgrade  # noqa: E402
import image_inputs  # noqa: E402
import ports_set  # noqa: E402
import release_records as records  # noqa: E402
import build_store  # noqa: E402
from package_seed import NOTICES, PROTOCOLS, copyright_text  # noqa: E402
from release_paths import check_paths  # noqa: E402
from release_records import (ARCHES, EPOCH, PREFIX, SOFTFP, VERSION, checked, check_record, commit, digest,
                             encoded, pins, protocols, publishing, sha)

UPGRADE_BASES = ROOT / "config/upgrade"
REPOSITORIES = {"kernel": "https://github.com/ObfuscationProject/ObfuscationKernel",
                "os": "https://github.com/ObfuscationProject/ObfuscationOS"}
NOTICE = re.compile(r"(COPYING|COPYRIGHT|LICENSE)[^/]*")
SOFTFP_SOURCES = {path for path in json.loads(SOFTFP_PIN.read_bytes())["files"] if path.endswith((".c", ".h"))}


def pinned(archives: Path, pin: dict) -> bytes:
    data = (archives / pin["archive"]).read_bytes()
    if sha(data) != pin["sha256"]:
        raise SystemExit(f"{pin['archive']} differs from its source pin")
    return data


def licences(archives: Path, records: dict, stage=None) -> dict[str, bytes]:
    reviewed = wayland_stage.policy() if stage else None
    found = {"ObfuscationOS/LICENSE": (ROOT / "LICENSE").read_bytes()}
    upstream = {}
    for package, recipe in build_store.RECIPES.items():
        for key, source in recipe.notices.items():
            port = key.split("/")[0]
            if isinstance(source, Path):
                if package in records or port in records:
                    found[key] = build_store.notice_bytes(key, source.read_bytes())
            else:
                upstream.setdefault(port, {})[source] = key
    for name in protocols(records):
        found[f"wlroots/{name}.txt"] = copyright_text((ROOT / "protocols" / name).read_bytes(), name)
    for name, pin in records.items():
        data = pinned(archives, pin)
        if name == "cacert":
            continue  # The pinned PEM has a separate notice in the OS tree.
        if name in NOTICES:
            notice = (ROOT / "ports" / name / "NOTICES").read_bytes()
            if reviewed and name in reviewed["archives"]:
                if sha(notice) != reviewed["inputs"]["packages/wayland/notices/" + name]:
                    raise SystemExit(f"Wayland stage notice changed: {name}")
            if not notice.strip():
                raise SystemExit(f"empty notice: {name}")
            found[f"{name}/NOTICES"] = notice
        if name in ("noto-sans", "noto-sans-mono-cjk", "unihan", "jieba"):
            found[f"{name}/LICENSE"] = (ROOT / "ports" / name / "LICENSE").read_bytes()
            continue
        required = set(PROTOCOLS.get(name, ()))
        store = upstream.get(name, {})
        required.update(store)
        if name == SOFTFP:
            required.update(("COPYING.LIB", "COPYING3", "COPYING.RUNTIME"))
            required.update(SOFTFP_SOURCES)
            headers = {}
        if name == "libstdcxx":
            required.update(("COPYING3", "COPYING.RUNTIME"))
        if name == "vim":
            required.add("LICENSE")
        if name == "ncurses":
            required.add("COPYING")
        if name == "python":
            required.update(("LICENSE", "Doc/license.rst"))
        if name == "pace":
            required.update(("LICENSE", "src/crypto/vendor/bearssl/LICENSE.txt",
                             "src/crypto/vendor/blake3/LICENSE-CC0", "src/gateway/content_hash.hpp"))
        if name == "zlib":
            required.add("LICENSE")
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
                if relative in store:
                    key = store[relative]
                    found[key] = build_store.notice_bytes(key, content)
                elif name == SOFTFP and relative in SOFTFP_SOURCES:
                    header, end, _ = content.partition(b"*/")
                    if not header.startswith(b"/*") or not end or b"Copyright" not in header:
                        raise SystemExit(f"missing GCC notice: {relative}")
                    headers[relative] = header + end + b"\n"
                elif relative.endswith(".xml"):
                    found[key + ".txt"] = copyright_text(content, relative)
                else:
                    found[key] = content
                if name == SOFTFP and not required:
                    break
        if required or not any(item.startswith(name + "/") and not item.endswith((".xml.txt", "/NOTICES")) for item in found):
            raise SystemExit(f"no licence or missing notices for {name}: {sorted(required)}")
        if name == SOFTFP:
            found[f"{name}/NOTICES"] = b"\n".join(f"== {path} ==\n".encode() + headers[path] for path in sorted(headers))
    if reviewed:
        for path, pin in reviewed["xml"].items():
            if sha(found.get(path, b"")) != pin:
                raise SystemExit(f"Wayland protocol notice changed: {path}")
    return found


def sources_list(records: dict, runtime: dict) -> str:
    included = records.get("libstdcxx", {}).get("version") == runtime["version"]
    rows = ["Compiler runtime (source included with GCC)" if included else
            "Separate compiler runtime (source not included in the release source archive)",
            f"libgcc from GCC {runtime['version']} ({runtime['license']})", f"  Source: {runtime['url']}", "",
            "Third-party inputs in the source archive (see ports/ for patches and build recipes).",
            *(["The MIPS64 binary128 supplement uses libgcc/soft-fp and include/longlong.h under",
               "LGPL-2.1-or-later with additional permission to link and distribute the combined executable.",
               "libgcc/config/mips/sfp-machine.h uses GPL-3.0-or-later WITH GCC-exception-3.1.",
               f"See LICENSES/{SOFTFP}/NOTICES, LICENSES/{SOFTFP}/COPYING.LIB, "
               f"LICENSES/{SOFTFP}/COPYING3 and LICENSES/{SOFTFP}/COPYING.RUNTIME"] if SOFTFP in records else []),
            *(["The keyboard subset omits the BSD-labelled Programmer Dvorak and hexadecimal/ATM keypad",
               "layouts. See the full upstream source and LICENSES/xkeyboard-config/NOTICES for their notices."]
              if "xkeyboard-config" in records else []),
            "Portions of this software are copyright © 2026 The FreeType Project (https://freetype.org). All rights reserved.", ""]
    for record in records.values():
        rows += [f"{record['name']} {record['version']} ({record['license']})", f"  {record['url']}",
                 f"  sha256 {record['sha256']}"]
    for name, record in protocols(records).items():
        rows += [f"wlroots 0.18.2 {name} ({record['license']})", f"  {record['url']}", f"  sha256 {record['sha256']}"]
    for name, files in PROTOCOLS.items():
        if name in records:
            rows.extend(f"{name} {file} (see LICENSES/{name}/{Path(file).name}.txt)" for file in files)
    return "\n".join(rows) + "\n"


def machine(arch: str, network: bool) -> list[str]:
    command = desktop_command(Path(f"qemu-system-{ARCHES[arch]}"), arch, Path("kernel.bin"), Path("disk.img"),
                              network="user" if network else None, restart=True)
    at = command.index("-display")
    del command[at:at + 2]  # The launcher supplies an explicitly probed local display.
    return command


# QEMU before 9.1 starts a LoongArch kernel without the EFI system table that holds the
# memory map; the ppc machine needs what 10.2 fixed.
QEMU_NEEDED = {"loongarch64": ("9", "1"), "ppc": ("10", "2")}


def check_qemu_version(arch: str, version: str) -> None:
    minimum = QEMU_NEEDED.get(arch, ("8", "2"))
    match = re.fullmatch(r"([0-9]+)\.([0-9]+)(?:\.[0-9]+)?", version) if isinstance(version, str) else None
    if not match or tuple(map(int, match.groups())) < tuple(map(int, minimum)):
        raise SystemExit(f"{arch} requires a qualified QEMU version of {'.'.join(minimum)} or newer")


def render(name: str, arch: str, **values: str) -> str:
    command = machine(arch, True)
    ram = command[command.index("-m") + 1]
    major, minor = QEMU_NEEDED.get(arch, ("8", "2"))
    values.update(VERSION=VERSION, ARCH=arch, QEMU=command[0], SMP="yes" if arch in SMP_PROFILES else "no",
                  RAM=ram[:-1] + " " + ram[-1] + "iB",
                  MIN=f"{major}.{minor}", MAJOR=major, MINOR=minor)
    # The network card occupies the last virtio-mmio slot on RISC-V.
    if name in ("start.sh.in", "start.cmd.in"):
        _, backend, _, device = sound_args(arch, "none", None)
        driver, sound = ("$driver", "$sound ") if name == "start.sh.in" else ("%driver%", "%sound% ")
        audio = "-audiodev " + driver + backend.removeprefix("none") + " -device " + device
        values.update(SOUND_DEVICE=device.split(",")[0], SOUND=audio,
                      ONLINE_SOUND="" if arch in ("rv32", "rv64") else sound)
    text = (ROOT / "config" / name).read_text(encoding="utf-8")
    return re.sub(r"@([A-Z_]+)@", lambda match: values[match[1]], text)


def start_sh(arch: str, system_pin: str = "-") -> str:
    return render("start.sh.in", arch, SYSTEM_PIN=system_pin, ONLINE=shlex.join(machine(arch, True)[1:]),
                  OFFLINE=shlex.join(machine(arch, False)[1:]))


def start_cmd(arch: str) -> str:
    online, offline = machine(arch, True)[1:], machine(arch, False)[1:]
    if any(re.search(r'[\s"%^&|<>!]', item) for item in online + offline):
        raise SystemExit("a QEMU argument needs quoting in start.cmd")
    return render("start.cmd.in", arch, ONLINE=" ".join(online), OFFLINE=" ".join(offline)).replace("\n", "\r\n")


def readme(arch: str, commits: dict[str, str], qemu_version: str) -> str:
    processors = "This profile runs with one processor."
    if arch in SMP_PROFILES:
        processors = ("The default is one processor. To try two or four, add -smp 2 or -smp 4,\n"
                      "for example sh ./start.sh -smp 2 or start.cmd -smp 2. Put -snapshot\n"
                      "first if you use it. Multiple processors are experimental.")
    return render("release-readme.txt", arch, QEMU_VERSION=qemu_version, PROCESSORS=processors,
                  KERNEL=f"{REPOSITORIES['kernel']}/tree/{commits['kernel']}",
                  OS=f"{REPOSITORIES['os']}/tree/{commits['os']}")


def snapshot(args) -> Path:
    head = commit(subprocess.check_output(["git", "-C", str(args.repo), "rev-parse", "HEAD"], text=True).strip())
    payload = git_archive(args.repo, head)
    args.out.mkdir(parents=True)
    with tarfile.open(fileobj=io.BytesIO(payload)) as tree:
        tree.extractall(args.out, filter="data")
    marker = args.out / ".head"
    marker.write_text(head + "\n")
    return marker


def git_archive(repository: Path, revision: str, prefix: str = "") -> bytes:
    return subprocess.check_output(["git", "-C", str(repository), "archive", "--format=tar",
                                    f"--prefix={prefix}", commit(revision)])


def package_notices(catalogue: dict, notices: dict) -> dict:
    result = {}
    for filename, item in catalogue["packages"].items():
        parts = []
        for name, expected in sorted(item["notices"].items()):
            data = notices.get(name, b"")
            if not data.strip() or sha(data) != expected:
                raise SystemExit(f"missing or changed package notice for {filename}: {name}")
            parts.append(data)
        result[f"packages/{filename}.txt"] = b"\n".join(parts)
    return result


def baseline(args) -> Path:
    """Pin the immutable tree and shipped defaults before an alpha 2 disk is used."""
    data = args.zip.read_bytes()
    if sha(data) != args.sha256:
        raise ValueError("alpha 2 ZIP hash mismatch")
    top = f"ObfuscationOS-{upgrade.OLD}-{args.arch}"
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        record = json.loads(archive.read(f"{top}/BUILD.json"))
        disk = archive.read(f"{top}/disk.img")
    if (record["version"] != upgrade.OLD or record["arch"] != args.arch or record["mode"] != "release"
            or record["profile"] != "rootfs-product" or sha(disk) != record["images"]["disk.img"]):
        raise ValueError("wrong alpha 2 product")
    result = dict(upgrade.baseline(disk), arch=args.arch, zip_sha256=args.sha256)
    out = args.out / f"{args.arch}.json"
    with publishing(out) as temporary:
        temporary.write_bytes(encoded(result))
    return out


def upgrade_base(record: dict) -> Path | None:
    path = UPGRADE_BASES / (record["arch"] + ".json")
    return path if record["version"] == upgrade.NEW and path.is_file() else None


def upgrade_files(record: dict, disk: bytes) -> dict:
    arch = record["arch"]
    path = upgrade_base(record)
    if not path:
        return {}
    base = json.loads(path.read_bytes())
    if base["arch"] != arch or base["version"] != upgrade.OLD:
        raise ValueError("wrong upgrade baseline")
    system = upgrade.manifest(arch, base, record["images"], disk)
    program = io.BytesIO()
    with zipfile.ZipFile(program, "w") as bundle:
        for name, source in (("__main__.py", "upgrade.py"), ("rootfs_policy.py", "rootfs_policy.py")):
            content = (ROOT / "tools" / source).read_bytes()
            check_paths(name, content, source=True)
            bundle.writestr(zipfile.ZipInfo(name), content, compress_type=zipfile.ZIP_DEFLATED)
    return {"SYSTEM.json": system, "upgrade.pyz": program.getvalue()}


def package_files(record: dict, notices: dict, disk: bytes = b"") -> dict:
    arch = record["arch"]
    check_qemu_version(arch, record.get("qemu_version"))
    catalogue = record["seed"]["sources"]["catalogue"]
    listing = sources_list(record["pins"], record["compiler_runtime"])
    if "ports_set" in record:
        listing += (f"\nObfuscationPorts {record['commits']['ports']} (GPL-3.0, recipes and build instructions)\n"
                    f"Set {record['ports_set']['name']} sha256 {record['ports_set_sha256']}\n")
    listing += f"\nStore packages for {catalogue['track']}, minimum ABI {catalogue['minimum_abi']}\n"
    notices = notices | package_notices(catalogue, notices)
    for filename, item in sorted(catalogue["packages"].items()):
        listing += f"{filename} ({item['license']}) sha256 {item['sha256']} recipe {item['recipe']}\n"
        listing += f"  See LICENSES/packages/{filename}.txt\n"
    for reference in re.findall(r"LICENSES/([A-Za-z0-9._+/-]+)", listing):
        if not notices.get(reference, b"").strip():
            raise SystemExit(f"missing licence reference: LICENSES/{reference}")
    extra = upgrade_files(record, disk)
    pin = sha(extra["SYSTEM.json"]) if extra else "-"
    return {**extra, "BUILD.json": encoded(record),
            "README.txt": readme(arch, record["commits"], record["qemu_version"]).encode(),
            "start.sh": start_sh(arch, pin).encode(), "start.cmd": start_cmd(arch).encode(),
            "SOURCES.txt": listing.encode(),
            **{f"LICENSES/{name}": value for name, value in notices.items()}}


def zip_entry(top: str, name: str) -> zipfile.ZipInfo:
    entry = zipfile.ZipInfo(f"{top}/{name}", (2026, 1, 1, 0, 0, 0))
    entry.create_system = 3
    entry.external_attr = (0o100755 if name == "start.sh" else 0o100644) << 16
    return entry


def zip_metadata(path: Path) -> bytes:
    """The container with its compressed data blanked: those bytes are no text
    and can look like a path by chance. Members are checked after unpacking."""
    data = bytearray(path.read_bytes())
    with zipfile.ZipFile(path) as archive:
        for entry in archive.infolist():
            start = entry.header_offset
            if data[start:start + 4] != b"PK\3\4":
                raise SystemExit(f"no local header in {path.name}: {entry.filename}")
            start += 30 + sum(struct.unpack_from("<HH", data, start + 26))
            data[start:start + entry.compress_size] = bytes(entry.compress_size)
    return bytes(data)


def verify_package(path: Path, record: dict, files: dict, paths=()) -> None:
    check_paths(path.name, zip_metadata(path), paths)
    with zipfile.ZipFile(path) as archive:
        names = sorted([*files, *record["images"]])
        expected = [zip_entry(path.stem, name) for name in names]
        if archive.namelist() != [entry.filename for entry in expected]:
            raise SystemExit(f"wrong ZIP inventory: {path.name}")
        for name, entry, actual in zip(names, expected, archive.infolist()):
            data = archive.read(actual)
            matches = data == files[name] if name in files else sha(data) == record["images"][name]
            if not matches or entry.external_attr != actual.external_attr:
                raise SystemExit(f"ZIP mismatch in {path.name}: {name}")
            check_paths(name, data, paths)


def package(args) -> Path:
    record, images, paths = checked(args)
    record["qemu_version"] = args.qemu_version
    files = package_files(record, licences(args.archives, record["pins"], record.get("wayland_stage")), images["disk.img"])
    out = args.out / f"{PREFIX}-{record['arch']}.zip"
    with publishing(out) as temporary:
        with zipfile.ZipFile(temporary, "x") as archive:
            for name, data in sorted((files | images).items()):
                archive.writestr(zip_entry(out.stem, name), data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
        verify_package(temporary, record, files, paths)
    return out


def source_files(commits: dict, kernel_repo: Path, archives: Path, records: dict, ports_repo=None, external=None) -> dict:
    members = {}
    for name, repository in (("kernel", kernel_repo), ("os", ROOT)):
        label = REPOSITORIES[name].split("/")[-1]
        revision = commit(commits[name])
        members[f"{label}-{revision[:12]}.tar"] = git_archive(repository, revision, f"{label}/")
    if "ports" in commits:
        if not ports_repo or not external or commits["ports"] != external["commit"]:
            raise ValueError("a Ports release requires --ports-repo and the recorded commit")
        revision = commit(commits["ports"])
        payload = git_archive(ports_repo, revision, "ObfuscationPorts/")
        ports_set.check_export(payload, external)
        members[f"ObfuscationPorts-{revision[:12]}.tar"] = payload
    for pin in records.values():
        members[f"ports/{pin['archive']}"] = pinned(archives, pin)
    return members


def verify_sources(path: Path, members: dict, paths=()) -> None:
    with tarfile.open(path) as archive:
        if archive.getnames() != [f"{path.stem}/{name}" for name in sorted(members)]:
            raise SystemExit("unexpected source inventory")
        for name, data in members.items():
            entry = archive.getmember(f"{path.stem}/{name}")
            if not entry.isfile() or archive.extractfile(entry).read() != data:
                raise SystemExit(f"source archive mismatch: {name}")
    # Both the outer tar and the Git exports are uncompressed.
    check_paths(path.name, path.read_bytes(), paths, source=True)


def sources(args) -> Path:
    record, images, paths = checked(args)
    del images
    top = f"{PREFIX}-sources"
    out = args.out / f"{top}.tar"
    package_notices(record["seed"]["sources"]["catalogue"], licences(args.archives, record["pins"], record.get("wayland_stage")))
    if args.ports_repo:
        paths.add(args.ports_repo.resolve())
    members = source_files(record["commits"], args.kernel_repo, args.archives, record["pins"],
                           args.ports_repo, record.get("ports_set"))
    with publishing(out) as temporary:
        with tarfile.open(temporary, "x", format=tarfile.PAX_FORMAT) as archive:
            for name, data in sorted(members.items()):
                entry = tarfile.TarInfo(f"{top}/{name}")
                entry.size, entry.mode, entry.mtime = len(data), 0o644, EPOCH
                archive.addfile(entry, io.BytesIO(data))
        verify_sources(temporary, members, paths | {args.kernel_repo.resolve()})
    return out


def closure(sets) -> dict:
    """The sources of a release: a package that some profiles lack is missing from their records only."""
    merged = {}
    for pins in sets:
        for name, pin in pins.items():
            if merged.setdefault(name, pin) != pin:
                raise SystemExit(f"release set has inconsistent package track or source closure: {name}")
    return merged


def sums(directory: Path, kernel_repo: Path, archives: Path, arches=ARCHES, os_commit: str | None = None,
         ports_repo: Path | None = None) -> Path:
    source = directory / f"{PREFIX}-sources.tar"
    files = [source, *(directory / f"{PREFIX}-{arch}.zip" for arch in arches)]
    if any(path.is_symlink() or not path.is_file() for path in files):
        raise SystemExit("incomplete release: require the source tar and every selected ZIP")
    os_revision = records.revision(ROOT)
    paths = {directory.resolve(), kernel_repo.resolve(), archives.resolve()}
    found = []
    for arch, path in zip(arches, files[1:]):
        with zipfile.ZipFile(path) as archive:
            record = json.loads(archive.read(f"{path.stem}/BUILD.json"))
        check_record(record, arch)
        found.append(record)
    commits, track = found[0]["commits"], found[0]["seed"]["sources"]["catalogue"]["track"]
    for path, record in zip(files[1:], found):
        if record["seed"]["sources"]["catalogue"]["track"] != track:
            raise SystemExit("release set has inconsistent package track or source closure")
        if record["commits"] != commits or commits["os"] != (os_commit or os_revision) or "local" in record:
            raise SystemExit(f"{path.name} differs from the release set")
    if ports_repo:
        paths.add(ports_repo.resolve())
    external = max((r.get("ports_set", {}) for r in found), key=lambda s: len(s.get("packages", {})))
    if external and any((r.get("ports_set", {}).get("name"), r.get("ports_set", {}).get("source_sha256")) !=
                        (external["name"], external["source_sha256"]) for r in found):
        raise SystemExit("inconsistent Ports release sets")
    verify_sources(source, source_files(commits, kernel_repo, archives, closure(r["pins"] for r in found),
                                        ports_repo, external), paths)
    for path, record in zip(files[1:], found):
        disk = b""
        if upgrade_base(record):
            with zipfile.ZipFile(path) as archive:
                disk = archive.read(f"{path.stem}/disk.img")
            if sha(disk) != record["images"]["disk.img"]:
                raise SystemExit(f"ZIP mismatch in {path.name}: disk.img")
        members = package_files(record, licences(archives, record["pins"], record.get("wayland_stage")), disk)
        del disk
        verify_package(path, record, members, paths)
    out = directory / "SHA256SUMS"
    with publishing(out, replace=True) as temporary:
        temporary.write_text("".join(f"{digest(path)}  {path.name}\n" for path in sorted(files)))
        check_paths(out.name, temporary.read_bytes(), paths)
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    snap = commands.add_parser("snapshot")
    snap.add_argument("--repo", type=Path, default=ROOT)
    snap.add_argument("--out", type=Path, required=True)
    export = commands.add_parser("sdk-record")
    export.add_argument("--kernel-repo", required=True, type=Path)
    seed = commands.add_parser("seed")
    ports_set.add_options(seed, required=True)
    image_inputs.add_options(seed)
    wayland_stage.add_options(seed)
    seed.add_argument("--mode", required=True, choices=("debug", "release"))
    seed.add_argument("--track", required=True)
    seed.add_argument("--minimum-abi", required=True)
    seed.add_argument("--serial", required=True, type=int)
    seed.add_argument("--out", required=True, type=Path)
    build = commands.add_parser("product")
    ports_set.add_options(build)
    image_inputs.add_options(build)
    wayland_stage.add_options(build)
    build.add_argument("--build", type=Path, required=True)
    build.add_argument("--mode", required=True, choices=("release",))
    build.add_argument("--input", action="append", nargs=2, metavar=("DIRECTORY", "MANIFEST_SHA256"), required=True)
    build.add_argument("--e2fsprogs", type=Path)
    build.add_argument("--e2fsprogs-manifest-sha256")
    for command in (build, export, seed):
        command.add_argument("--arch", required=True, choices=ARCHES)
        command.add_argument("--sdk", type=Path, required=True)
    base = commands.add_parser("baseline")
    base.add_argument("--arch", required=True, choices=ARCHES)
    base.add_argument("--zip", type=Path, required=True)
    base.add_argument("--sha256", required=True)
    base.add_argument("--out", type=Path, required=True)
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
    total.add_argument("--kernel-repo", required=True, type=Path)
    total.add_argument("--archives", required=True, type=Path)
    total.add_argument("--os-commit", type=commit, help="expected revision (default: this checkout's)")
    total.add_argument("--arch", action="append", choices=ARCHES, help="repeat for a subset, default all ten")
    for command in (source, total):
        command.add_argument("--ports-repo", type=Path)
    for command in (one, source, total):
        command.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    try:
        if args.command == "sums":
            made = sums(args.out, args.kernel_repo, args.archives, sorted(set(args.arch or ARCHES)), args.os_commit, args.ports_repo)
        else:
            made = {"snapshot": snapshot, "sdk-record": records.sdk_record, "seed": ports_set.seed, "product": records.product,
                    "baseline": baseline, "package": package, "sources": sources}[args.command](args)
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError, zipfile.BadZipFile, subprocess.CalledProcessError) as e:
        raise SystemExit(f"release failed: {e}") from e
    print(f"[release] {made} {made.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
