#!/usr/bin/env python3
"""Build the WT2.3 network programs (netd, ip, resolve, sntp, fetch) as static
musl executables for one profile; never execute target code.

  build_net_services.py --arch ARCH --mode MODE --musl-build DIR --toolchain DIR
                        [--ppc-clang FILE] [--softfp-build DIR --softfp-manifest-sha256 HEX]
                        --out NEW_DIR

The programs are first-party C (apps/net, lib/netproto) for the Linux
personality (decision 0001). Every compile and link goes through
tools/musl_cc.py with the driver profile of tools/ports.py, so they see only
the admitted musl headers, link the ports' static ET_EXEC layout and are marked
EI_OSABI Linux. The output holds stage/bin/<program> and manifest.json
(inputs, commands, ELF identities, file hashes); `admit` rechecks it.
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import startup_flags  # noqa: E402
import ports  # noqa: E402

PROGRAMS = ("netd", "ip", "resolve", "sntp", "fetch")
COMMON = [ROOT / "apps/net/net.c"]
# Interface configuration through the kernel's interface ioctls (netd, ip).
NETCFG = [ROOT / "apps/net/netcfg.c", ROOT / "apps/net/netcfg_parse.c"]
EXTRA = {"netd": NETCFG, "ip": NETCFG, "fetch": [ROOT / "apps/net/download.c"]}
HEADERS = [ROOT / "lib/netproto/include/netproto/netproto.h", ROOT / "apps/net/net.h", ROOT / "apps/net/netcfg.h",
           ROOT / "apps/net/netd6.h"]
CFLAGS = ["-std=c11", "-D_GNU_SOURCE", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-stack-protector",
          "-I" + str(ROOT / "lib/netproto/include"), "-I" + str(ROOT / "apps/net")]
SCHEMA = 1


def digest(path: Path) -> str:
    from musl_source import digest as sha256
    return sha256(path)


def program_sources() -> dict[str, list[Path]]:
    library = ports.tree_files(ROOT / "lib/netproto/src", "*.c")
    return {name: [*library, *COMMON, *EXTRA.get(name, []), ROOT / "apps/net" / f"{name}.c"] for name in PROGRAMS}


def build_inputs(sources=None) -> dict:
    sources = sources or program_sources()
    files = [Path(__file__).resolve(), *HEADERS, *startup_flags.INPUTS, *(path for group in sources.values() for path in group)]
    return {**ports.target_inputs(ports.source_hashes(files)), "startup_trace": startup_flags.enabled()}


def build(args) -> dict:
    from build_musl_probe import admit_musl_build
    from mips64_softfp import admit as admit_softfp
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
    supplements, softfp = [], None
    if args.softfp_build:
        # Optional: the programs use no floating point, so MIPS64 links without it.
        archive, runtime = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch, args.mode,
                                        Path(toolchain["compiler"]))
        supplements = [str(archive)]
        softfp = {"manifest_sha256": args.softfp_manifest_sha256, "archive_sha256": digest(archive),
                  "profile": runtime["profile"]}
    out = args.out.resolve()
    if out.exists() or out.is_symlink():
        raise ValueError(f"output already exists; choose a new --out directory: {out}")
    validate_build_path(out)
    profile = ports.driver_profile(args.arch, musl, musl_manifest, toolchain, frontend, supplements, out)
    (out / "objects").mkdir(parents=True)
    (out / "stage/bin").mkdir(parents=True)
    (out / "driver.json").write_text(json.dumps(profile, indent=2) + "\n")
    driver = [sys.executable, "-B", str(ROOT / "tools/musl_cc.py"), str(out / "driver.json")]
    debug = ["-g"] if args.mode == "debug" else []
    commands: list[list[str]] = []
    flags = CFLAGS + debug + startup_flags.compile_flags(args.mode == "release")
    sources = program_sources()
    manifest = {"schema_version": SCHEMA, "name": "net-services", "architecture": args.arch, "mode": args.mode,
                "programs": list(PROGRAMS), "musl_manifest_sha256": digest(musl / "manifest.json"),
                "musl_build": str(musl), "toolchain": toolchain, "frontend": frontend,
                "compiler_runtime_supplement": softfp, "cflags": flags,
                **build_inputs(sources),
                "personality": {"elf_osabi": 3, "name": "linux"}, "qualification": "cross-build-only",
                "commands": commands, "status": "building", "executed": False, "files": {}, "elf": {}}
    objects: dict[Path, Path] = {}
    try:
        with (out / "build.log").open("w") as log:
            def run(command: list[str]) -> None:
                commands.append(command)
                log.write(" ".join(command) + "\n")
                log.flush()
                subprocess.run(command, check=True, stdout=log, stderr=subprocess.STDOUT)

            for source in sorted({s for program in PROGRAMS for s in sources[program]}):
                obj = out / "objects" / (source.relative_to(ROOT).as_posix().replace("/", "_")[:-2] + ".o")
                run([*driver, *flags, "-c", str(source), "-o", str(obj)])
                objects[source] = obj
            link = startup_flags.link_flags(args.mode == "release")
            if args.mode == "release":
                link.append("-Wl,--strip-all")
            for program in PROGRAMS:
                target = out / "stage/bin" / program
                run([*driver, *link, *[str(objects[s]) for s in sources[program]], "-o", str(target)])
                target.chmod(0o755)
                manifest["elf"][program] = inspect_elf(target, args.arch)
                manifest["files"][f"stage/bin/{program}"] = digest(target)
        manifest["status"] = "built-not-executed"
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        manifest["status"] = "build-failed"
        manifest["failure"] = str(exc)
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def admit(build_dir: Path, manifest_sha256: str | None, arch: str, mode: str | None = None) -> dict:
    """Recheck a build: manifest pin (when given), profile, status and every staged file."""
    build_dir = build_dir.resolve()
    path = build_dir / "manifest.json"
    if manifest_sha256 is not None and digest(path) != manifest_sha256:
        raise ValueError("net-services manifest differs from the pinned SHA-256")
    manifest = json.loads(path.read_text())
    if manifest.get("schema_version") != SCHEMA or manifest.get("name") != "net-services":
        raise ValueError("not a net-services build manifest")
    if manifest.get("architecture") != arch or (mode is not None and manifest.get("mode") != mode):
        raise ValueError("net-services build profile differs from the image profile")
    if manifest.get("status") != "built-not-executed" or manifest.get("personality", {}).get("elf_osabi") != 3:
        raise ValueError("net-services build is not a completed Linux-personality build")
    if sorted(manifest.get("programs", [])) != sorted(PROGRAMS):
        raise ValueError("net-services build lacks a program")
    files = manifest.get("files", {})
    ports.check_inventory(build_dir, files)
    for program in PROGRAMS:
        name = f"stage/bin/{program}"
        target = build_dir / name
        if name not in files or not target.is_file() or target.is_symlink() or digest(target) != files[name]:
            raise ValueError(f"net-services artifact mismatch: {name}")
        data = target.read_bytes()[:9]
        if data[:4] != b"\x7fELF" or data[7] != 3:
            raise ValueError(f"net-services program is not marked Linux: {name}")
    ports.check_inputs(manifest, build_inputs())
    return manifest


def main() -> int:
    from kernel_sdk import ARCH_TRIPLES
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", choices=sorted(ARCH_TRIPLES), required=True)
    parser.add_argument("--mode", choices=("debug", "release"), required=True)
    parser.add_argument("--musl-build", type=Path, required=True)
    parser.add_argument("--toolchain", type=Path, required=True)
    parser.add_argument("--ppc-clang", type=Path)
    parser.add_argument("--softfp-build", type=Path)
    parser.add_argument("--softfp-manifest-sha256")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    manifest = build(args)
    print(f"[net-services] {args.arch}/{args.mode}: built {', '.join(PROGRAMS)}; manifest "
          f"{digest(args.out.resolve() / 'manifest.json')}")
    return 0 if manifest["status"] == "built-not-executed" else 1


if __name__ == "__main__":
    raise SystemExit(main())
