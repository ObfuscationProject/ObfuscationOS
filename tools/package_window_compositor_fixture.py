#!/usr/bin/env python3
"""Package the window compositor's fixture: the rescue root plus
/bin/window-compositor, /bin/window-probe and the toolkit's fonts from an
admitted tools/build_window_compositor.py build. The programs are staged without
their debug sections. scripts/test_window_compositor.py runs it. An optional
native desktop build adds the shell, session owner, editor and input method.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_compositor import digest  # noqa: E402
from build_window_compositor import admit  # noqa: E402
import build_desktop  # noqa: E402
import kernel_sdk  # noqa: E402
import mkarchive  # noqa: E402


def desktop_files(args, sdk: dict, sdk_digest: str, compositor: dict) -> dict:
    if bool(args.native_desktop_build) != bool(args.native_desktop_manifest_sha256):
        raise ValueError("supply the native desktop build and pin together")
    if not args.native_desktop_build:
        return {}
    native = build_desktop.admit(args.native_desktop_build, args.native_desktop_manifest_sha256,
                                 args.arch, args.mode, "native")
    if (native["kernel_sdk_manifest_sha256"] != sdk_digest
            or native["window_header_sha256"] != sdk["files"][build_desktop.WINDOW_HEADER]
            or not native.get("musl_manifest_sha256")
            or native["musl_manifest_sha256"] != compositor.get("musl_manifest_sha256")):
        raise ValueError("native desktop and compositor require the same SDK and musl")
    files = native["files"]
    for name, checksum in compositor["files"].items():
        if name.startswith("stage/share/fonts/") and files.get(name) != checksum:
            raise ValueError("native desktop font differs from compositor: " + name)
    # Leave space in the rescue archive. Only Editor has a launcher here.
    wanted = {"stage/bin/" + name for name in ("native-session", "wldesktop", "pinyin", "wledit")}
    wanted.update(("stage/share/applications/editor.desktop", "stage/share/okgui/names.tsv",
                   "stage/share/okgui/pinyin.dat"))
    wanted.update(name for name in files if name.startswith("stage/share/licenses/"))
    if not wanted.issubset(files):
        raise ValueError("native desktop lacks Editor or its resources")
    return {name: files[name] for name in sorted(wanted)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--mode", required=True)
    parser.add_argument("--kernel-sdk", type=Path, required=True)
    parser.add_argument("--window-compositor-build", type=Path, required=True)
    parser.add_argument("--window-compositor-manifest-sha256", required=True)
    parser.add_argument("--native-desktop-build", type=Path)
    parser.add_argument("--native-desktop-manifest-sha256")
    parser.add_argument("--objcopy", type=Path, required=True)
    parser.add_argument("--rescue-root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    build = admit(args.window_compositor_build, args.window_compositor_manifest_sha256, args.arch, args.mode)
    sdk = kernel_sdk.validate_sdk(args.kernel_sdk, args.arch, args.mode)
    sdk_digest = digest(args.kernel_sdk / "manifest.json")
    if build.get("kernel_sdk_manifest_sha256") != sdk_digest:
        raise ValueError("window compositor was built with a different kernel SDK manifest")
    native = desktop_files(args, sdk, sdk_digest, build)
    if not args.objcopy.is_file():
        raise SystemExit(f"missing objcopy: {args.objcopy}")
    if not (args.rescue_root / "init").is_file():
        raise SystemExit(f"rescue root is not staged: {args.rescue_root}")
    out = args.out.resolve()
    inputs = [args.window_compositor_build, args.kernel_sdk, args.rescue_root, args.objcopy]
    if native:
        inputs.append(args.native_desktop_build)
    for source in inputs:
        path = source.resolve()
        if out.is_relative_to(path) or path.is_relative_to(out):
            raise ValueError(f"fixture output overlaps input: {source}")
    if args.out.is_symlink() or (out.exists() and not out.is_dir()):
        raise ValueError(f"expected a package directory: {args.out}")
    out.parent.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=f".{out.name}-", dir=out.parent))
    staged, previous = work / "new", work / "previous"
    try:
        stage(args, build, native, sdk_digest, staged, out / "boot.okar")
        if out.exists():
            out.rename(previous)
        try:
            staged.rename(out)
        except BaseException:
            if previous.exists():
                previous.rename(out)
            raise
    except BaseException:
        # Keep the backup if even restoring its name failed.
        if not previous.exists():
            shutil.rmtree(work)
        raise
    shutil.rmtree(work)
    print(f"[window-compositor] packaged {args.arch} programs into {out / 'boot.okar'}")
    return 0


def stage(args, build: dict, native: dict, sdk_digest: str, directory: Path, final_archive: Path) -> None:
    root = directory / "root"
    shutil.copytree(args.rescue_root, root, symlinks=True)
    if any(path.is_symlink() for path in root.rglob("*")):
        raise ValueError("boot archives cannot contain symlinks")
    staged = {}
    admitted = build["files"] | native
    for name in sorted(admitted):
        relative = name.removeprefix("stage/")
        program = relative.startswith("bin/")
        target = root / (relative if program else f"usr/{relative}")
        if target.exists():
            raise SystemExit(f"rescue root already has {target}")
        # The desktop runs as an ordinary user even under a private build umask.
        for relative_dir in reversed(target.relative_to(root).parents):
            parent = root / relative_dir
            if not parent.exists():
                parent.mkdir()
                parent.chmod(0o755)
        source = (args.native_desktop_build if name in native else args.window_compositor_build) / name
        if program:
            subprocess.run([str(args.objcopy), "--strip-debug", str(source), str(target)], check=True)
            if target.read_bytes()[7] != 3:
                raise SystemExit(f"{relative}: stripping lost the Linux personality mark")
        else:
            shutil.copyfile(source, target)
        target.chmod(0o755 if program else 0o644)
        staged["/" + str(target.relative_to(root))] = digest(target)
    archive = directory / "boot.okar"
    archive.write_bytes(mkarchive.pack(root))
    archive_digest = digest(archive)
    (directory / "boot.okar.inc").write_text(f'// {archive_digest}\n.incbin "{final_archive}"\n')
    manifest = {"schema": 1, "fixture": "window-compositor", "architecture": args.arch, "mode": args.mode,
                "kernel_sdk_manifest_sha256": sdk_digest,
                "window_compositor_manifest_sha256": args.window_compositor_manifest_sha256,
                "admitted_files": admitted, "staged": staged, "objcopy_sha256": digest(args.objcopy),
                "archive_sha256": archive_digest}
    if native:
        manifest["native_desktop_manifest_sha256"] = args.native_desktop_manifest_sha256
    (directory / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
