#!/usr/bin/env python3
"""Build the window compositor (docs/WINDOW_COMPOSITOR.md) for one profile.

  build_window_compositor.py --arch ARCH --mode MODE --musl-build DIR --toolchain DIR
                             [--ppc-clang FILE] [--softfp-build DIR --softfp-manifest-sha256 HEX]
                             --kernel-sdk DIR --archives DIR --fonts DIR [--fonts-manifest-sha256 HEX]
                             --out NEW_DIR

Static Linux-personality programs through tools/musl_cc.py, as the other musl
programs: stage/bin/window-compositor (C++23 with the toolchain's freestanding
library headers, and FreeType) and window-probe, the guest gate's programs.
stage/share/fonts/okgui holds the toolkit's fonts from an admitted
`build_desktop.py fonts` build. The interfaces come from the explicit
--kernel-sdk, validated for the profile and compiler. Nothing is executed;
manifest.json records inputs, commands and hashes, and `admit` rechecks them.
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

import build_compositor as wl  # noqa: E402
import build_desktop  # noqa: E402
import freetype_sources  # noqa: E402
import kernel_sdk  # noqa: E402
import startup_flags  # noqa: E402
import ports  # noqa: E402

SCHEMA = 1
APP = ROOT / "apps/window-compositor"
SOURCES = [APP / name for name in ("main.cpp", "scene.cpp", "pictures.cpp", "title_cache.cpp", "titles.cpp")]
HEADERS = [APP / name for name in ("broker.hpp", "canvas.hpp", "controls.hpp", "cursors.hpp", "pictures.hpp", "scene.hpp", "titles.hpp", "utf8.hpp")]
BROKER = [ROOT / "apps/seat/seat_protocol.c"]
PROBE = ROOT / "tests/window_compositor/probe.c"
HEADERS += [APP / "screenshot.hpp", ROOT / "apps/gui/session/shot.h"]
PROBE_SOURCES = [PROBE, ROOT / "lib/gui/canvas.c"]
PROBE_HEADERS = [PROBE.with_name("limits.h"), ROOT / "lib/gui/native.h", ROOT / "lib/gui/gui.h", ROOT / "lib/gui/access.h"]
THEME = ROOT / "lib/gui/theme.h"
PROGRAMS = ("window-compositor", "window-probe")
FONTS = tuple(build_desktop.FONT_FILES.values())
INTERFACES = ("display.h", "input.h", "window.h")
CXXFLAGS = ["-std=c++23", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
            "-fno-threadsafe-statics"]


def source_hashes() -> dict[str, str]:
    files = [*startup_flags.INPUTS, *SOURCES, *HEADERS, *BROKER, ROOT / "apps/seat/seat_protocol.h", ROOT / "apps/seat/display_size.h", ROOT / "lib/gui/fileio.c", ROOT / "lib/gui/display_client.h", ROOT / "lib/gui/reports.h", ROOT / "apps/seat/scanout.h", ROOT / "apps/seat/present.h", *PROBE_SOURCES, *PROBE_HEADERS, THEME, Path(__file__).resolve(), Path(wl.__file__).resolve(),
             Path(build_desktop.__file__).resolve(), Path(freetype_sources.__file__).resolve(),
             Path(kernel_sdk.__file__).resolve(), *ports.tree_files(build_desktop.CXX_SHIM)]
    return ports.source_hashes(files, ("freetype",))


def build_inputs() -> dict:
    return {**ports.target_inputs(source_hashes()), "startup_trace": startup_flags.enabled()}


def build(args) -> int:
    from build_musl_probe import admit_musl_build
    from musl_source import inspect_elf, ppc_frontend, validate_build_path
    musl = args.musl_build.resolve()
    musl_manifest = admit_musl_build(musl, args.arch)
    if musl_manifest["mode"] != args.mode:
        raise ValueError("musl build mode differs from the requested mode")
    toolchain = ports.fallback_toolchain(args.toolchain, args.arch)
    if musl_manifest["tool_sha256"]["gcc"] != toolchain["tool_sha256"]["gcc"]:
        raise ValueError("compiler differs from the compiler that built the admitted musl sysroot")
    frontend = ppc_frontend(args.arch, args.ppc_clang, required=True)
    if bool(args.softfp_build) != bool(args.softfp_manifest_sha256):
        raise ValueError("soft-fp build and manifest hash must be supplied together")
    if args.arch == "mips64" and not args.softfp_build:
        # musl's printf family needs binary128 helpers.
        raise ValueError("mips64 needs --softfp-build and --softfp-manifest-sha256 (tools/mips64_softfp.py)")
    supplements = []
    if args.softfp_build:
        from mips64_softfp import admit as admit_softfp
        archive, _ = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch, args.mode,
                                  Path(toolchain["compiler"]))
        supplements = [str(archive)]
    sdk = args.kernel_sdk.resolve()
    sdk_manifest = kernel_sdk.validate_sdk(sdk, args.arch, args.mode, Path(toolchain["compiler"]))
    for name in INTERFACES:
        if f"include/ok/uapi/{name}" not in sdk_manifest["files"]:
            raise ValueError(f"kernel SDK lacks a hashed window service interface: {name}")
    build_desktop.admit_fonts(args.fonts, args.fonts_manifest_sha256)
    out = wl.new_output(args.out)
    validate_build_path(out)
    profile = ports.driver_profile(args.arch, musl, musl_manifest, toolchain, frontend, supplements, out, sdk)
    (out / "driver.json").write_text(json.dumps(profile, indent=2) + "\n")
    driver = [sys.executable, "-B", str(ROOT / "tools/musl_cc.py"), str(out / "driver.json")]
    prefix = str(Path(toolchain["bindir"]) / toolchain["triple"])
    manifest = {"schema_version": SCHEMA, "name": "window-compositor", "architecture": args.arch, "mode": args.mode,
                "programs": list(PROGRAMS), "musl_build": str(musl), "musl_manifest_sha256": wl.digest(musl / "manifest.json"),
                "toolchain": toolchain, "frontend": frontend, "supplements": [wl.digest(Path(p)) for p in supplements],
                "kernel_sdk_manifest_sha256": wl.digest(sdk / "manifest.json"),
                "kernel_sdk_abi": sdk_manifest["abi_version"], "window_version": kernel_sdk.WINDOW_VERSION,
                "fonts_manifest_sha256": wl.digest(args.fonts / "manifest.json"), **build_inputs(),
                "personality": {"elf_osabi": 3, "name": "linux"}, "linkage": "static",
                "session_protocols": ["windows-3", "OKSEAT1-revoked"],
                "status": "building", "executed": False, "files": {}, "elf": {}}
    try:
        with (out / "build.log").open("w") as log:
            port = wl.port_descriptors()["freetype"]
            tree = wl.extract(wl.admit_archive(args.archives.resolve(), port), port, out / "work")
            wl.apply_patches(tree, port, log)
            freetype_sources.config(tree, out / "generated")
            builder = wl.Builder(driver, prefix + "-ar", out, log, args.mode == "debug", host=False,
                                 readelf=prefix + "-readelf")
            if args.arch == "arm32":  # as tools/build_compositor.py: the Linux EABI's enums are int-sized
                builder.common = ["-fno-short-enums"]
                builder.link_common = ["-Wl,--no-enum-size-warning"]
            builder.common += startup_flags.compile_flags(args.mode == "release")
            builder.link_common += startup_flags.link_flags(args.mode == "release")
            includes = ["-I" + str(out / "generated"), "-I" + str(tree / "include")]
            kernel = ["-I" + str(sdk / "include")]
            abi = profile["abi_flags"]
            freetype = builder.archive("libfreetype.a", builder.objects(
                "freetype", [tree / s for s in freetype_sources.SOURCES], freetype_sources.CFLAGS + includes))
            program = builder.objects("window-compositor", SOURCES, CXXFLAGS + build_desktop.cxx_include_dirs(
                toolchain, frontend, abi) + includes + kernel)
            program += builder.objects("display-size", [ROOT / "lib/gui/fileio.c", *BROKER], ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"])
            probe = builder.objects("window-probe", PROBE_SOURCES, ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"] + kernel)
            programs = {"window-compositor": builder.link("window-compositor", program, [freetype], []),
                        "window-probe": builder.link("window-probe", probe, [], [])}
            manifest["commands"] = builder.commands
            for name, path in programs.items():
                manifest["elf"][name] = inspect_elf(path, args.arch)
                manifest["files"][f"stage/bin/{name}"] = wl.digest(path)
            target = out / "stage/share/fonts/okgui"
            target.mkdir(parents=True)
            for name in FONTS:
                shutil.copyfile(args.fonts / "share/fonts/okgui" / name, target / name)
                manifest["files"][f"stage/share/fonts/okgui/{name}"] = wl.digest(target / name)
        manifest["status"] = "built-not-executed"
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        manifest.update(status="build-failed", failure=str(error))
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2, default=str) + "\n")
    shutil.rmtree(out / "work")
    print(f"[window-compositor] {args.arch}/{args.mode}: built {', '.join(PROGRAMS)}; manifest "
          f"{wl.digest(out / 'manifest.json')}")
    return 0


def admit(directory: Path, manifest_sha256: str | None, arch: str, mode: str | None = None) -> dict:
    """Rechecks a build: manifest pin (when given), profile, status and every staged file."""
    directory = directory.resolve()
    path = directory / "manifest.json"
    if manifest_sha256 is not None and wl.digest(path) != manifest_sha256:
        raise ValueError("window compositor manifest differs from the pinned SHA-256")
    manifest = json.loads(path.read_text())
    if manifest.get("schema_version") != SCHEMA or manifest.get("name") != "window-compositor":
        raise ValueError("not a window compositor build manifest")
    if manifest.get("architecture") != arch or (mode is not None and manifest.get("mode") != mode):
        raise ValueError("window compositor build profile differs from the image profile")
    if manifest.get("status") != "built-not-executed":
        raise ValueError("window compositor build is not complete")
    if not manifest.get("musl_build"):
        raise ValueError("window compositor build does not name its musl build")  # tools/release_records.py looks for its path
    kernel_sdk.validate_window_build(manifest)
    wanted = {*(f"stage/bin/{name}" for name in PROGRAMS), *(f"stage/share/fonts/okgui/{name}" for name in FONTS)}
    if set(manifest.get("files", {})) != wanted:
        raise ValueError("window compositor build lacks a file or has another")
    ports.check_inventory(directory, manifest["files"])
    for name, expected in manifest["files"].items():
        target = directory / name
        if not target.is_file() or target.is_symlink() or wl.digest(target) != expected:
            raise ValueError(f"window compositor artifact mismatch: {name}")
        if name.startswith("stage/bin/") and (target.read_bytes()[:4] != b"\x7fELF" or target.read_bytes()[7] != 3):
            raise ValueError(f"window compositor program is not marked Linux: {name}")
    ports.check_inputs(manifest, build_inputs())
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", choices=sorted(kernel_sdk.ARCH_TRIPLES), required=True)
    parser.add_argument("--mode", choices=("debug", "release"), required=True)
    for name in ("--musl-build", "--toolchain", "--kernel-sdk", "--archives", "--fonts", "--out"):
        parser.add_argument(name, type=Path, required=True)
    parser.add_argument("--fonts-manifest-sha256")
    parser.add_argument("--ppc-clang", type=Path)
    parser.add_argument("--softfp-build", type=Path)
    parser.add_argument("--softfp-manifest-sha256")
    try:
        return build(parser.parse_args())
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        print(f"build_window_compositor: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
