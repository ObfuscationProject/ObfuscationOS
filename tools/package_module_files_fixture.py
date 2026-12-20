#!/usr/bin/env python3
"""Package the explicit module-files fixture: the rescue root plus

- /lib/modules/files-fixture.okmod, the test module (drivers/test/files_fixture.cpp),
  which only this image's boot glue loads (OS_MODULE_FILES_FIXTURE);
- /bin/module-files-native, the okcrt build of tests/native/module_files_probe.c;
- /bin/module-files-musl, the static musl build of the same source from an
  admitted tools/build_musl_probe.py output (`xmake module-files-musl-probe`).

The musl probe is staged with its debug sections removed (`--objcopy`) so the
embedded boot archive stays small; the manifest records the hashes of the
inputs and of the staged copies. No product image carries these files.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROBE_SOURCE = ROOT / "tests/native/module_files_probe.c"
MODULE = "files-fixture"


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def admit_musl_probe(build: Path, pin: str, arch: str, mode: str) -> dict:
    """The exact admitted musl build of the probe source for this profile."""
    manifest_path = build / "manifest.json"
    if not manifest_path.is_file() or digest(manifest_path) != pin:
        raise SystemExit(f"musl probe manifest does not match the pinned SHA-256: {manifest_path}")
    manifest = json.loads(manifest_path.read_text())
    elf = build / "bootstrap.elf"
    if (manifest.get("architecture") != arch or manifest.get("mode") != mode or
            manifest.get("status") != "built-not-executed" or manifest.get("executed") is not False):
        raise SystemExit(f"musl probe build is not a finished {arch}/{mode} build: {build}")
    if manifest.get("probe_sha256") != digest(PROBE_SOURCE):
        raise SystemExit(f"musl probe was built from another revision of {PROBE_SOURCE.name}")
    if not elf.is_file() or manifest.get("elf_sha256") != digest(elf):
        raise SystemExit(f"musl probe ELF does not match its manifest: {elf}")
    if elf.read_bytes()[7] != 3:
        raise SystemExit("musl probe lacks the Linux personality mark")
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--mode", required=True)
    parser.add_argument("--rescue-root", type=Path, required=True)
    parser.add_argument("--module", type=Path, required=True, help="files-fixture.okmod from driver-modules")
    parser.add_argument("--native-probe", type=Path, required=True, help="module-files-native.elf")
    parser.add_argument("--musl-probe-build", type=Path, required=True)
    parser.add_argument("--musl-probe-manifest-sha256", required=True)
    parser.add_argument("--objcopy", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    musl = admit_musl_probe(args.musl_probe_build.resolve(), args.musl_probe_manifest_sha256, args.arch, args.mode)
    for path, what in ((args.module, "fixture module"), (args.native_probe, "native probe"),
                       (args.objcopy, "objcopy")):
        if not path.is_file():
            raise SystemExit(f"missing {what}: {path}")
    if not (args.rescue_root / "init").is_file() or not (args.rescue_root / "bin/kmodload").is_file():
        raise SystemExit(f"rescue root is not staged (init, /bin/kmodload): {args.rescue_root}")
    if args.out.exists():
        shutil.rmtree(args.out)
    root = args.out / "root"
    shutil.copytree(args.rescue_root, root, symlinks=True)
    staged = {}
    module = root / "lib/modules" / f"{MODULE}.okmod"
    native = root / "bin/module-files-native"
    musl_probe = root / "bin/module-files-musl"
    for target in (module, native, musl_probe):
        if target.exists():
            raise SystemExit(f"rescue root already has {target.relative_to(root)}")
    module.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(args.module, module)
    module.chmod(0o644)
    shutil.copyfile(args.native_probe, native)
    native.chmod(0o755)
    subprocess.run([str(args.objcopy), "--strip-debug", str(args.musl_probe_build / "bootstrap.elf"),
                    str(musl_probe)], check=True)
    if musl_probe.read_bytes()[7] != 3:
        raise SystemExit("stripping lost the musl probe's Linux personality mark")
    musl_probe.chmod(0o755)
    for target in (module, native, musl_probe):
        staged["/" + str(target.relative_to(root))] = digest(target)
    archive = args.out / "boot.okar"
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/mkarchive.py"), "--root", str(root), "--out", str(archive)],
                   check=True)
    manifest = {"schema": 1, "fixture": "module-files", "architecture": args.arch, "mode": args.mode,
                "probe_source_sha256": digest(PROBE_SOURCE),
                "musl_probe_manifest_sha256": args.musl_probe_manifest_sha256,
                "musl_probe_elf_sha256": musl["elf_sha256"],
                "module_sha256": digest(args.module), "native_probe_sha256": digest(args.native_probe),
                "staged": staged, "objcopy_sha256": digest(args.objcopy), "archive_sha256": digest(archive)}
    (args.out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"[module-files] packaged {args.arch} fixture into {archive}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
