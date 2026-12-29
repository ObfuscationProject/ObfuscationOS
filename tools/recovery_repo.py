#!/usr/bin/env python3
"""Stage the WT3.4 recovery tree: the boot archive root of the recovery image
(docs/PACKAGES.md, decision 0005); never executes target code.

  recovery_repo.py --arch ARCH --mode MODE --packages-build DIR --packages-manifest-sha256 HEX
                   --rescue-root DIR [--e2fsprogs-build DIR --e2fsprogs-manifest-sha256 HEX]
                   --out NEW_DIR

The output is the okcrt rescue tree plus:

  bin/pkg, etc/pkg/keys/<id>.pub   the package manager and its trusted key
  target/                          where the recovery image mounts the disk
  disk/                            where it publishes blank disks by name
  bin/mke2fs, bin/e2fsck           the guest e2fsprogs port (ports/e2fsprogs),
                                   with --e2fsprogs-build: `pkg format /disk/NAME`
  srv/recovery/                    the signed recovery repository:
      base-<version>.okpkg         system package: the rescue tree with pkg
                                   and the key (what the installer lays down)
      greet-<version>.okpkg        the gate's store packages
      INDEX, INDEX.sig             serial 1, signed with the packages build key

The installed system is therefore the rescue tree's okcrt root plus the
package manager; tools/mkarchive.py packs the output into the recovery
image's boot archive.
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import okpkg  # noqa: E402
from build_packages import admit  # noqa: E402
from stage_rootfs import copy_admitted  # noqa: E402

BASE_NAME = "base"
BASE_VERSION = "0.1.0"
SERIAL = 1


def copy_tree(source: Path, destination: Path) -> None:
    """Copy a staged okcrt tree keeping its guest modes; regular files and
    directories only (the boot archive format holds nothing else)."""
    destination.mkdir()
    destination.chmod(source.stat().st_mode & 0o7777)
    for path in sorted(source.rglob("*")):
        target = destination / path.relative_to(source)
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise ValueError(f"rescue tree holds a non-regular entry: {path}")
        if path.is_dir():
            target.mkdir()
        else:
            shutil.copyfile(path, target)
        target.chmod(path.stat().st_mode & 0o7777)


def strip_programs(tree: Path, objcopy: Path) -> None:
    """The live tree is part of the kernel image, whose size is bounded; debug
    information stays in the build's own tree."""
    for path in sorted((tree / "bin").iterdir()):
        with path.open("rb") as program:
            if program.read(4) != b"\x7fELF":
                continue
        mode = path.stat().st_mode & 0o7777
        subprocess.run([objcopy, "--strip-debug", path], check=True)
        path.chmod(mode)


def add_package_manager(tree: Path, build: Path, manifest: dict) -> None:
    if (tree / "bin/pkg").exists():
        raise ValueError("the rescue tree already holds bin/pkg")
    copy_admitted(build, manifest, "stage/bin/pkg", tree / "bin/pkg", 0o755)
    for relative in ("etc/pkg", "etc/pkg/keys"):
        (tree / relative).mkdir()
        (tree / relative).chmod(0o755)
    key = f"etc/pkg/keys/{manifest['key']['id']}.pub"
    copy_admitted(build, manifest, f"stage/{key}", tree / key, 0o644)


def add_e2fsprogs(tree: Path, build: Path, pin: str, arch: str, mode: str) -> dict:
    from ports import admit_programs
    manifest = admit_programs(build, pin, arch, "e2fsprogs", mode)
    for program in manifest["programs"]:
        if (tree / "bin" / program).exists():
            raise ValueError(f"the recovery tree already holds bin/{program}")
        copy_admitted(build, manifest, f"stage/bin/{program}", tree / "bin" / program, 0o755)
    licenses = tree / "share/licenses/e2fsprogs"
    for relative in ("share", "share/licenses", "share/licenses/e2fsprogs"):
        (tree / relative).mkdir(exist_ok=True)
        (tree / relative).chmod(0o755)
    for name in manifest["files"]:
        if name.startswith("stage/share/licenses/e2fsprogs/"):
            copy_admitted(build, manifest, name, licenses / Path(name).name, 0o644)
    return manifest


def stage(arch: str, build: Path, pin: str, rescue: Path, out: Path, e2fsprogs: Path | None = None,
          e2fsprogs_pin: str | None = None, *, mode: str, objcopy: Path | None = None) -> dict:
    if bool(e2fsprogs) != bool(e2fsprogs_pin):
        raise ValueError("the e2fsprogs build and its manifest hash must be supplied together")
    manifest = admit(build, pin, arch, mode)
    if manifest["key"]["source"] != "generated":
        raise ValueError("recovery requires disposable gate fixtures")
    secret = okpkg.read_secret(build / "key/signing.key")
    if okpkg.public_key(secret).hex() != manifest["key"]["public"]:
        raise ValueError("the packages build signing key differs from its trusted key")
    if out.exists() or out.is_symlink():
        shutil.rmtree(out)
    with tempfile.TemporaryDirectory(prefix="ok-recovery-") as temporary:
        base_tree = Path(temporary) / "base"
        copy_tree(rescue, base_tree)
        add_package_manager(base_tree, build, manifest)
        base = okpkg.pack(BASE_NAME, BASE_VERSION, arch, "system", base_tree, [],
                          "ObfuscationOS base system (okcrt root and the package manager)")
    copy_tree(rescue, out)
    add_package_manager(out, build, manifest)
    if e2fsprogs:
        add_e2fsprogs(out, e2fsprogs, e2fsprogs_pin, arch, mode)
    if objcopy:
        strip_programs(out, objcopy)
    for relative in ("target", "disk", "srv", "srv/recovery"):
        (out / relative).mkdir()
        (out / relative).chmod(0o755)
    repo = out / "srv/recovery"
    (repo / okpkg.package_filename(BASE_NAME, BASE_VERSION)).write_bytes(base)
    for name, info in sorted(manifest["packages"].items()):
        package = build / "packages" / (name + okpkg.EXTENSION)
        if okpkg.parse(package.read_bytes())["layout"] != "store":
            raise ValueError(f"{name}: the gate packages are store packages")
        from musl_source import digest
        if digest(package) != info["sha256"]:
            raise ValueError(f"{name}: package differs from the packages build manifest")
        copy_admitted(build, {"files": {f"packages/{package.name}": info["sha256"]}},
                      f"packages/{package.name}", repo / package.name, 0o644)
    result = okpkg.write_index(repo, arch, SERIAL, secret)
    okpkg.verify_repo(repo, okpkg.public_key(secret))
    for path in repo.iterdir():
        path.chmod(0o644)
    return {"base_bytes": len(base), "index_sha256": result["index_sha256"], "key_id": result["key_id"]}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", choices=okpkg.ARCHES, required=True)
    parser.add_argument("--mode", choices=("debug", "release"), required=True)
    parser.add_argument("--packages-build", type=Path, required=True)
    parser.add_argument("--packages-manifest-sha256", required=True)
    parser.add_argument("--rescue-root", type=Path, required=True)
    parser.add_argument("--e2fsprogs-build", type=Path, help="Guest e2fsprogs port build (ports.py build)")
    parser.add_argument("--e2fsprogs-manifest-sha256")
    parser.add_argument("--objcopy", type=Path, help="Remove debug information from the live programs")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        result = stage(args.arch, args.packages_build.resolve(), args.packages_manifest_sha256,
                       args.rescue_root.resolve(), args.out.resolve(),
                       args.e2fsprogs_build.resolve() if args.e2fsprogs_build else None,
                       args.e2fsprogs_manifest_sha256, mode=args.mode, objcopy=args.objcopy)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        print(f"recovery_repo: {error}", file=sys.stderr)
        return 1
    print(f"[recovery] {args.arch}: base {BASE_VERSION} ({result['base_bytes']} bytes), index "
          f"{result['index_sha256'][:16]} signed by {result['key_id']}: {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
