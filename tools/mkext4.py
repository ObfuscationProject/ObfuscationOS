#!/usr/bin/env python3
"""Create an ext4 root image without clobbering on failure.

--format journalled (the default rootfs-ext4) makes the durable profile the
kernel mounts with its JBD2 ordered-mode writer: 4 KiB blocks, 256-byte
inodes, has_journal (4 MiB), metadata_csum and dir_index. --format legacy
(rootfs-ext4-legacy and the qualification lanes) keeps the non-journalled
extent/filetype/sparse_super/large_file format.

Tools come from the pinned e2fsprogs host build (--e2fsprogs DIR with its
manifest SHA-256, see tools/e2fsprogs.py) or, without it, from PATH.
"""
import argparse
import importlib.util
import json
import os
import shutil
import subprocess
import tempfile
import uuid
from pathlib import Path

FORMATS = {
    "legacy": "none,extent,filetype,sparse_super,large_file",
    "journalled": "none,has_journal,extent,filetype,sparse_super,large_file,metadata_csum,dir_index",
}


def load(name: str, module: str):
    source = Path(__file__).with_name(name)
    spec = importlib.util.spec_from_file_location(module, source)
    loaded = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(loaded)
    return loaded


def normalize_bootstrap_root(payload: bytes, staging: Path, *, profile='bootstrap') -> bytes:
    policy = load("rootfs_policy.py", "obfuscation_native_rootfs_policy")
    return policy.normalize_bootstrap_root(payload, staging, profile=profile)


def require(program: str) -> str:
    found = shutil.which(program)
    if not found:
        raise SystemExit(f"required program not found: {program}")
    return found


def tools(build: str | None, digest: str | None) -> dict:
    """Admitted pinned programs, or the host's from PATH."""
    if build:
        if not digest:
            raise SystemExit("--e2fsprogs requires --e2fsprogs-manifest-sha256")
        return load("e2fsprogs.py", "obfuscation_e2fsprogs").admit(Path(build), digest)
    return {name: require(name) for name in ("mke2fs", "e2fsck", "debugfs")}


def version(program: str, environment: dict) -> str:
    result = subprocess.run([program, "-V"], capture_output=True, text=True, env=environment)
    return ((result.stdout + result.stderr).splitlines() or [""])[0]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--size", help="image size (default 16M legacy, 32M journalled)")
    parser.add_argument("--format", choices=sorted(FORMATS), default="legacy")
    parser.add_argument("--profile", choices=("bootstrap", "linux-stat-fixture-v1"), default="bootstrap",
                        help="Explicit disposable stat fixture policy; normal images use bootstrap")
    parser.add_argument("--e2fsprogs", help="pinned e2fsprogs host build directory")
    parser.add_argument("--e2fsprogs-manifest-sha256")
    parser.add_argument("--source-date-epoch", type=int)
    parser.add_argument("--identity", help="Stable product identity for the UUID and directory hash seed")
    args = parser.parse_args()
    root = Path(args.root).resolve()
    out = Path(args.out).resolve()
    if not root.is_dir():
        raise SystemExit(f"root must be an existing directory: {root}")
    programs = tools(args.e2fsprogs, args.e2fsprogs_manifest_sha256)
    journalled = args.format == "journalled"
    size = args.size or ("32M" if journalled else "16M")
    out.parent.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, LC_ALL="C", TZ="UTC")
    for name in ("MKE2FS_CONFIG", "E2FSCK_CONFIG", "LD_PRELOAD", "LD_AUDIT", "LD_LIBRARY_PATH"):
        environment.pop(name, None)
    if args.source_date_epoch is not None:
        if not journalled or not args.identity or not 0 < args.source_date_epoch <= 0x7fffffff:
            raise SystemExit("a product epoch requires a journalled image, identity and positive 32-bit time")
        environment["E2FSPROGS_FAKE_TIME"] = str(args.source_date_epoch)
    if "mke2fs.conf" in programs:
        environment["MKE2FS_CONFIG"] = programs["mke2fs.conf"]
    with tempfile.TemporaryDirectory(prefix=".ext4-", dir=out.parent) as directory:
        image = Path(directory) / "rootfs.img"
        argv = [programs["mke2fs"], "-q", "-t", "ext4", "-b", "4096", "-I", "256", "-O", FORMATS[args.format]]
        if journalled:
            argv += ["-J", "size=4", "-E", "lazy_itable_init=0,lazy_journal_init=0"]
        else:
            argv += ["-E", "lazy_itable_init=0"]
        if args.source_date_epoch is not None:
            identity = uuid.uuid5(uuid.NAMESPACE_URL, f"{args.identity}/{args.source_date_epoch}")
            argv[-1] += ",hash_seed=" + str(uuid.uuid5(identity, "hash"))
            argv += ["-U", str(identity)]
        argv += ["-L", "ObfuscationOS", "-m", "0", "-d", str(root), str(image), size]
        subprocess.check_call(argv, env=environment)
        # The native /init bootstrap runs as guest root. Host ownership and
        # umask must not become guest policy through mke2fs -d staging.
        if journalled:
            # libext2fs (debugfs) rewrites the inode checksums; raw patches
            # are only for the non-checksummed legacy format.
            policy = load("rootfs_policy.py", "obfuscation_native_rootfs_policy")
            bootstrap = policy.JournalledBootstrap(root, args.profile)
            commands = Path(directory) / "bootstrap.debugfs"
            plan = bootstrap.plan(image.read_bytes())
            if args.source_date_epoch is not None:
                # -d imports the staging host's inode times even with a fixed filesystem clock.
                for number in sorted(set(bootstrap.paths.values())):
                    for field in ("atime", "ctime", "mtime", "crtime"):
                        plan.append(f"set_inode_field <{number}> {field} @{args.source_date_epoch}")
                        plan.append(f"set_inode_field <{number}> {field}_extra 0")
            commands.write_text("\n".join(plan) + "\n")
            subprocess.run([programs["debugfs"], "-w", "-f", str(commands), str(image)], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=environment)
            bootstrap.verify(image.read_bytes())
        else:
            image.write_bytes(normalize_bootstrap_root(image.read_bytes(), root, profile=args.profile))
        subprocess.check_call([programs["e2fsck"], "-fn", str(image)], env=environment)
        image.replace(out)
    record = {"format": args.format, "features": FORMATS[args.format], "size": size,
              "mke2fs": version(programs["mke2fs"], environment),
              "pinned_e2fsprogs": bool(args.e2fsprogs)}
    print(f"[ext4] wrote {out} {json.dumps(record, sort_keys=True)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
