#!/usr/bin/env python3
"""Package the explicit compositor fixture: the rescue root plus the static
musl programs /bin/compositor, /bin/wlprobe and /bin/wlgrow and the staged
xkeyboard-config subset (/usr/share/X11/xkb) from an admitted
tools/build_compositor.py build.

The programs are staged with their debug sections removed (`--objcopy`), so
the embedded boot archive stays small; the manifest records the hashes of the
admitted build and of the staged copies. scripts/test_compositor.py runs it.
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
sys.path.insert(0, str(ROOT / "tools"))
from build_compositor import PROGRAMS, STAGED_XKB, admit  # noqa: E402


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--mode", required=True)
    parser.add_argument("--compositor-build", type=Path, required=True)
    parser.add_argument("--compositor-manifest-sha256", required=True)
    parser.add_argument("--wayland-stage-manifest-sha256")
    parser.add_argument("--objcopy", type=Path, required=True)
    parser.add_argument("--rescue-root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    build = admit(args.compositor_build, args.compositor_manifest_sha256, args.arch, args.mode,
                  args.wayland_stage_manifest_sha256)
    if not args.objcopy.is_file():
        raise SystemExit(f"missing objcopy: {args.objcopy}")
    if not (args.rescue_root / "init").is_file():
        raise SystemExit(f"rescue root is not staged: {args.rescue_root}")
    if args.out.exists():
        shutil.rmtree(args.out)
    root = args.out / "root"
    shutil.copytree(args.rescue_root, root, symlinks=True)
    # The SimpleFS gate runs from this root-owned archive, outside the desktop session.
    marker = root / "etc/gui-reports"
    marker.touch(exist_ok=False)
    marker.chmod(0o600)
    staged = {"/etc/gui-reports": digest(marker)}
    for program in PROGRAMS:
        target = root / "bin" / program
        if target.exists():
            raise SystemExit(f"rescue root already has {target.name}")
        subprocess.run([str(args.objcopy), "--strip-debug", str(args.compositor_build / "stage/bin" / program),
                        str(target)], check=True)
        if target.read_bytes()[7] != 3:
            raise SystemExit(f"{program}: stripping lost the Linux personality mark")
        target.chmod(0o755)
        staged[f"/bin/{program}"] = digest(target)
    # The keymap data the compositor includes (its default --xkb-root).
    for relative in STAGED_XKB:
        target = root / "usr/share/X11/xkb" / relative
        if target.exists():
            raise SystemExit(f"rescue root already has {target}")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(args.compositor_build / "stage/share/X11/xkb" / relative, target)
        target.chmod(0o644)
        staged[f"/usr/share/X11/xkb/{relative}"] = digest(target)
    archive = args.out / "boot.okar"
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/mkarchive.py"), "--root", str(root), "--out", str(archive)],
                   check=True)
    manifest = {"schema": 1, "fixture": "compositor", "architecture": args.arch, "mode": args.mode,
                "compositor_manifest_sha256": args.compositor_manifest_sha256,
                "admitted_files": build["files"], "ports": build.get("ports"), "staged": staged,
                "objcopy_sha256": digest(args.objcopy), "archive_sha256": digest(archive)}
    (args.out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"[compositor] packaged {args.arch} programs into {archive}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
