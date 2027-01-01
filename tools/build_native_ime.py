#!/usr/bin/env python3
"""Build the native text input archive and pinyin for one musl profile."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys

import build_compositor as build
import kernel_sdk
import ports
import startup_flags

ROOT = Path(__file__).resolve().parents[1]
GUI = ROOT / "lib/gui"
IME = ROOT / "apps/gui/ime"
COMMON = [GUI / name for name in ("textinput_protocol.c", "textinput_field.c")]
CLIENT = [GUI / name for name in ("textinput_native.c",)]
ENGINE = [IME / name for name in ("native_main.c", "native.c", "engine.c", "dict.c", "learn.c", "store.c", "indicator.c")]
ENGINE.append(GUI / "textinput_popup.c")
SUPPORT = [GUI / name for name in ("keymap.c", "edit.c", "utf8.c", "fileio.c", "report.c", "canvas.c")]
HEADERS = [GUI / name for name in ("gui.h", "grapheme_data.h", "native.h", "theme.h", "textinput.h", "textinput_popup.h", "textinput_protocol.h", "textinput_start.h")]
HEADERS += [IME / name for name in ("ime_native.h", "engine.h", "dict.h", "learn.h", "store.h", "indicator.h")]
HEADERS.append(GUI / "reports.h")


def validate(sdk, arch, mode, compiler=None):
    manifest = kernel_sdk.validate_sdk(sdk, arch, mode, compiler)
    for name in ("window", "input"):
        if f"include/ok/uapi/{name}.h" not in manifest["files"]:
            raise ValueError("missing window service interface " + name)
    return manifest


def components(builder, sdk):
    flags = ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-DOK_GUI_NATIVE", "-O2", "-Wall", "-Wextra", "-Werror",
             "-I" + str(GUI), "-I" + str(IME), "-I" + str(sdk / "include")]
    common = builder.objects("transport", COMMON, flags)
    archive = builder.archive("libtextinput-native.a", builder.objects("client", CLIENT, flags) + common)
    # The standalone tool does not link the desktop font libraries.
    engine = builder.objects("engine", ENGINE + SUPPORT, flags + ["-DOK_IME_HEADLESS"])
    return archive, builder.link("pinyin", engine + common, [], [])


def target(args):
    from build_musl_probe import admit_musl_build
    from musl_source import inspect_elf, ppc_frontend, validate_build_path

    arch, mode = args.arch, args.mode
    musl, sdk = args.musl_build.resolve(), args.kernel_sdk.resolve()
    manifest = admit_musl_build(musl, arch)
    toolchain = ports.fallback_toolchain(args.toolchain, arch)
    if manifest["mode"] != mode or manifest["tool_sha256"]["gcc"] != toolchain["tool_sha256"]["gcc"]:
        raise ValueError("musl mode or compiler mismatch")
    compiler = Path(toolchain["compiler"])
    kernel = validate(sdk, arch, mode, compiler)
    frontend = ppc_frontend(arch, args.ppc_clang, required=True)
    supplements = []
    if bool(args.softfp_build) != bool(args.softfp_manifest_sha256) or (arch == "mips64" and not args.softfp_build):
        raise ValueError("supply the soft-fp build and its manifest hash together (required for mips64)")
    if args.softfp_build:
        from mips64_softfp import admit
        archive, _ = admit(args.softfp_build, args.softfp_manifest_sha256, arch, mode, compiler)
        supplements.append(str(archive))
    out = build.new_output(args.out)
    validate_build_path(out)
    profile = ports.driver_profile(arch, musl, manifest, toolchain, frontend, supplements, out, sdk)
    (out / "driver.json").write_text(json.dumps(profile, indent=2) + "\n")
    driver = [sys.executable, "-B", str(ROOT / "tools/musl_cc.py"), str(out / "driver.json")]
    prefix = str(Path(toolchain["bindir"]) / toolchain["triple"])
    with (out / "build.log").open("w") as log:
        builder = build.Builder(driver, prefix + "-ar", out, log, mode == "debug", False, prefix + "-readelf")
        if arch == "arm32":
            builder.common = ["-fno-short-enums"]
            builder.link_common = ["-Wl,--no-enum-size-warning"]
        builder.common += startup_flags.compile_flags(mode == "release")
        builder.link_common += startup_flags.link_flags(mode == "release")
        client, program = components(builder, sdk)
    files = [*COMMON, *CLIENT, *ENGINE, *SUPPORT, *HEADERS, *startup_flags.INPUTS, Path(__file__).resolve(), Path(build.__file__).resolve()]
    record = {"schema_version": 1, "startup_trace": startup_flags.enabled(), "name": "native-ime", "architecture": arch, "mode": mode,
              "kernel_sdk_abi": kernel["abi_version"], "kernel_sdk_manifest_sha256": build.digest(sdk / "manifest.json"),
              "musl_manifest_sha256": build.digest(musl / "manifest.json"), "toolchain": toolchain, "frontend": frontend,
              "supplements": [build.digest(Path(p)) for p in supplements], "commands": builder.commands,
              "elf": {"pinyin": inspect_elf(program, arch)}, "executed": False, "status": "built-not-executed",
              "files": {str(p.relative_to(out)): build.digest(p) for p in (client, program)},
              **ports.target_inputs(ports.source_hashes(files))}
    (out / "manifest.json").write_text(json.dumps(record, indent=2, default=str) + "\n")
    print(f"[native-ime] {arch}/{mode} built {client.name} and {program.name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=sorted(kernel_sdk.ARCH_TRIPLES), required=True)
    parser.add_argument("--mode", choices=("debug", "release"), required=True)
    for name in ("kernel-sdk", "musl-build", "toolchain", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--ppc-clang", type=Path)
    parser.add_argument("--softfp-build", type=Path)
    parser.add_argument("--softfp-manifest-sha256")
    try:
        target(parser.parse_args())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"native-ime: {error}")


if __name__ == "__main__":
    main()
