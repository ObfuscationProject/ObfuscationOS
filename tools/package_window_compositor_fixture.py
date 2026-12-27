#!/usr/bin/env python3
"""Package the window compositor's fixture: the rescue root plus
/bin/window-compositor, /bin/window-probe and the toolkit's fonts from an
admitted tools/build_window_compositor.py build. The programs are staged without
their debug sections. scripts/test_window_compositor.py runs it.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_compositor import digest  # noqa: E402
from build_window_compositor import admit  # noqa: E402
import kernel_sdk  # noqa: E402


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--mode", required=True)
    parser.add_argument("--kernel-sdk", type=Path, required=True)
    parser.add_argument("--window-compositor-build", type=Path, required=True)
    parser.add_argument("--window-compositor-manifest-sha256", required=True)
    parser.add_argument("--objcopy", type=Path, required=True)
    parser.add_argument("--rescue-root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    build = admit(args.window_compositor_build, args.window_compositor_manifest_sha256, args.arch, args.mode)
    kernel_sdk.validate_sdk(args.kernel_sdk, args.arch, args.mode)
    sdk_digest = digest(args.kernel_sdk / "manifest.json")
    if build.get("kernel_sdk_manifest_sha256") != sdk_digest:
        raise ValueError("window compositor was built with a different kernel SDK manifest")
    if not args.objcopy.is_file():
        raise SystemExit(f"missing objcopy: {args.objcopy}")
    if not (args.rescue_root / "init").is_file():
        raise SystemExit(f"rescue root is not staged: {args.rescue_root}")
    if args.out.exists():
        shutil.rmtree(args.out)
    root = args.out / "root"
    shutil.copytree(args.rescue_root, root, symlinks=True)
    staged = {}
    for name in sorted(build["files"]):
        relative = name.removeprefix("stage/")
        program = relative.startswith("bin/")
        target = root / (relative if program else f"usr/{relative}")
        if target.exists():
            raise SystemExit(f"rescue root already has {target}")
        target.parent.mkdir(parents=True, exist_ok=True)
        source = args.window_compositor_build / name
        if program:
            subprocess.run([str(args.objcopy), "--strip-debug", str(source), str(target)], check=True)
            if target.read_bytes()[7] != 3:
                raise SystemExit(f"{relative}: stripping lost the Linux personality mark")
        else:
            shutil.copyfile(source, target)
        target.chmod(0o755 if program else 0o644)
        staged["/" + str(target.relative_to(root))] = digest(target)
    archive = args.out / "boot.okar"
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/mkarchive.py"), "--root", str(root), "--out", str(archive)],
                   check=True)
    manifest = {"schema": 1, "fixture": "window-compositor", "architecture": args.arch, "mode": args.mode,
                "kernel_sdk_manifest_sha256": sdk_digest,
                "window_compositor_manifest_sha256": args.window_compositor_manifest_sha256,
                "admitted_files": build["files"], "staged": staged, "objcopy_sha256": digest(args.objcopy),
                "archive_sha256": digest(archive)}
    (args.out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"[window-compositor] packaged {args.arch} programs into {archive}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
