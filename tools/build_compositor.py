#!/usr/bin/env python3
"""Build the WT3.2 Wayland stack: libwayland (server and client), pixman, the
compositor and its test clients (wlprobe, wlgrow).

  build_compositor.py scanner --archives DIR [--cc CC] --out NEW_DIR
      Build wayland-scanner for the host from the pinned libwayland source
      (host cc and expat). It only generates C; nothing it builds runs on a
      target.

  build_compositor.py build --arch ARCH --mode MODE --musl-build DIR --toolchain DIR
                            [--ppc-clang FILE] [--softfp-build DIR --softfp-manifest-sha256 HEX]
                            --kernel-sdk DIR --scanner DIR --archives DIR --out NEW_DIR
      Cross-build static musl libraries (libwayland-server.a,
      libwayland-client.a, libpixman-1.a) and the static Linux-personality
      executables stage/bin/compositor, wlprobe and wlgrow for one profile,
      through tools/musl_cc.py exactly as the other ports. The compositor's
      seat backend (apps/compositor/backend_seat0.c) includes the kernel's
      seat0 UAPI headers from the explicit --kernel-sdk (its manifest must
      name the profile); nothing else of the SDK is used.
      Never executes target code. The output holds manifest.json (inputs,
      commands, hashes, ELF identities); `admit` rechecks it.

  build_compositor.py host --scanner DIR --archives DIR [--cc CC] [--sanitize] --out NEW_DIR
      The same sources built with the host C compiler for the hosted model test
      (tests/compositor/run_host_tests.py); the compositor links the in-memory
      seat backend (tests/compositor/backend_fake.c) instead of seat0's.

Archives are admitted by the SHA-256 pins in ports/{wayland,wayland-protocols,
pixman}/port.json; `tools/ports.py fetch --name NAME --dir DIR` downloads them.
The libraries are static because the shared musl loader (WT3.1) is not merged;
switching to shared objects later changes only the link lines here.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

SCHEMA = 1
PORT_NAMES = ("wayland", "wayland-protocols", "pixman")
BIG_ENDIAN = {"mips", "mips64", "ppc"}
LP64 = {"x86_64", "aarch64", "rv64", "loongarch64", "mips64"}

WAYLAND_UTIL = ["src/wayland-util.c"]
WAYLAND_PRIVATE = ["src/connection.c", "src/wayland-os.c"]
WAYLAND_SERVER = ["src/wayland-server.c", "src/wayland-shm.c", "src/event-loop.c"]
WAYLAND_CLIENT = ["src/wayland-client.c"]
PIXMAN = ["pixman.c", "pixman-access.c", "pixman-access-accessors.c", "pixman-arm.c", "pixman-bits-image.c",
          "pixman-combine32.c", "pixman-combine-float.c", "pixman-conical-gradient.c", "pixman-edge.c",
          "pixman-edge-accessors.c", "pixman-fast-path.c", "pixman-filter.c", "pixman-glyph.c", "pixman-general.c",
          "pixman-gradient-walker.c", "pixman-image.c", "pixman-implementation.c", "pixman-linear-gradient.c",
          "pixman-matrix.c", "pixman-mips.c", "pixman-noop.c", "pixman-ppc.c", "pixman-radial-gradient.c",
          "pixman-region16.c", "pixman-region32.c", "pixman-region64f.c", "pixman-riscv.c", "pixman-solid-fill.c",
          "pixman-timer.c", "pixman-trap.c", "pixman-utils.c", "pixman-x86.c"]
COMPOSITOR = [ROOT / "apps/compositor" / name for name in ("main.c", "surface.c", "xdg.c", "seat.c")]
SEAT0_BACKEND = ROOT / "apps/compositor/backend_seat0.c"
FAKE_BACKEND = ROOT / "tests/compositor/backend_fake.c"
WLPROBE = [ROOT / "apps/wlprobe/main.c"]
WLGROW = [ROOT / "apps/wlgrow/main.c"]
APP_HEADERS = [ROOT / "apps/compositor" / name for name in ("compositor.h", "backend.h", "frame_digest.h")] + \
    [ROOT / "apps/wlprobe/pattern.h"]
PROGRAMS = ("compositor", "wlprobe", "wlgrow")

WAYLAND_CFLAGS = ["-std=c99", "-D_POSIX_C_SOURCE=200809L", "-O2", "-fvisibility=hidden", "-Wno-unused-parameter"]
PIXMAN_CFLAGS = ["-std=gnu99", "-DHAVE_CONFIG_H", "-O2", "-fno-strict-aliasing", "-Wno-unused-parameter"]
APP_CFLAGS = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"]


def digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def port_descriptors() -> dict[str, dict]:
    import ports
    descriptors = ports.load()
    errors = ports.validate(descriptors)
    if errors:
        raise ValueError("\n".join(errors))
    return {name: descriptors[name] for name in PORT_NAMES}


def admit_archive(archives: Path, port: dict) -> Path:
    """The descriptor's archive under `archives`, admitted by its SHA-256 pin."""
    path = (archives / port["archive"]).resolve()
    if not path.is_file() or digest(path) != port["sha256"]:
        raise ValueError(f"{port['archive']}: missing or differs from the ports/{port['name']} pin")
    return path


def extract(archive: Path, port: dict, destination: Path) -> Path:
    """Extract regular files and directories of the single top directory;
    symlinks (CI scaffolding in these archives) are skipped, never followed."""
    top = f"{port['name']}-{port['version']}"
    with tarfile.open(archive, "r:*") as stream:
        for member in stream:
            name = PurePosixPath(member.name)
            if name.is_absolute() or ".." in name.parts or not name.parts or name.parts[0] != top:
                raise ValueError(f"unsafe {port['name']} archive member: {member.name}")
            target = destination / member.name
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
            elif member.isfile():
                target.parent.mkdir(parents=True, exist_ok=True)
                with stream.extractfile(member) as source, target.open("xb") as output:
                    shutil.copyfileobj(source, output)
    return destination / top


def apply_patches(tree: Path, port: dict, log) -> list[dict]:
    applied = []
    for patch in port["build"].get("patches", []):
        path = ROOT / "ports" / port["name"] / patch
        subprocess.run(["patch", "-p1", "--forward", "--batch", "--no-backup-if-mismatch", "-d", str(tree),
                        "-i", str(path)], check=True, stdout=log, stderr=subprocess.STDOUT)
        applied.append({"patch": f"ports/{port['name']}/{patch}", "sha256": digest(path)})
    return applied


def wayland_config(version: str) -> str:
    # Values for musl and glibc alike. wl_shm grows pools with mremap
    # (MREMAP_MAYMOVE), which the kernel's Linux personality implements.
    return "\n".join([
        "/* Written by tools/build_compositor.py (upstream: meson). */",
        '#define PACKAGE "wayland"', f'#define PACKAGE_VERSION "{version}"',
        "#define HAVE_ACCEPT4 1", "#define HAVE_MKOSTEMP 1", "#define HAVE_POSIX_FALLOCATE 1",
        "#define HAVE_MEMFD_CREATE 1", "#define HAVE_MREMAP 1", "#define HAVE_STRNDUP 1", "#define HAVE_XUCRED_CR_PID 0",
        "#define HAVE_BROKEN_MSG_CMSG_CLOEXEC 0", ""])


def pixman_config(arch: str | None) -> str:
    big = arch in BIG_ENDIAN if arch else sys.byteorder == "big"
    long_size = (8 if arch in LP64 else 4) if arch else (8 if sys.maxsize > 2**32 else 4)
    # No TOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR: the freestanding *-elf GCCs
    # put constructors in .ctors, which musl never runs; pixman then chooses
    # its implementation lazily (pixman-private.h, get_implementation).
    lines = ["/* Written by tools/build_compositor.py (upstream: meson). Generic C paths only. */",
             '#define PACKAGE "pixman"', "#define HAVE_PTHREADS 1", "#define TLS __thread",
             "#define HAVE_BUILTIN_CLZ 1", f"#define SIZEOF_LONG {long_size}"]
    if big:
        lines.append("#define WORDS_BIGENDIAN 1")
    return "\n".join(lines + [""])


def substitute(template: Path, values: dict[str, str]) -> str:
    text = template.read_text()
    for key, value in values.items():
        text = text.replace(f"@{key}@", value)
    if "@" in "".join(line for line in text.splitlines() if line.startswith("#define")):
        raise ValueError(f"unsubstituted value in {template.name}")
    return text


def prepare_sources(archives: Path, work: Path, log) -> dict:
    """Extract and patch the three ports; return their trees and records."""
    descriptors = port_descriptors()
    trees, records = {}, {}
    for name, port in descriptors.items():
        archive = admit_archive(archives, port)
        trees[name] = extract(archive, port, work / "src")
        records[name] = {"version": port["version"], "archive": port["archive"], "sha256": port["sha256"],
                         "url": port["url"], "patches": apply_patches(trees[name], port, log)}
    return {"trees": trees, "records": records, "descriptors": descriptors}


def generate(scanner: Path, trees: dict, generated: Path, arch: str | None, run) -> None:
    """Scanner output, version headers and configs into `generated`."""
    generated.mkdir(parents=True)
    wayland, protocols, pixman = trees["wayland"], trees["wayland-protocols"], trees["pixman"]
    core = wayland / "protocol/wayland.xml"
    xdg = protocols / "stable/xdg-shell/xdg-shell.xml"
    for mode, source, target in (("server-header", core, "wayland-server-protocol.h"),
                                 ("client-header", core, "wayland-client-protocol.h"),
                                 ("public-code", core, "wayland-protocol.c"),
                                 ("server-header", xdg, "xdg-shell-server-protocol.h"),
                                 ("client-header", xdg, "xdg-shell-client-protocol.h"),
                                 ("private-code", xdg, "xdg-shell-protocol.c")):
        run([str(scanner), "-s", mode, str(source), str(generated / target)])
    version = json.loads((ROOT / "ports/wayland/port.json").read_text())["version"].split(".")
    (generated / "wayland-version.h").write_text(substitute(wayland / "src/wayland-version.h.in", {
        "WAYLAND_VERSION_MAJOR": version[0], "WAYLAND_VERSION_MINOR": version[1],
        "WAYLAND_VERSION_MICRO": version[2], "WAYLAND_VERSION": ".".join(version)}))
    (wayland / "config.h").write_text(wayland_config(".".join(version)))
    pversion = json.loads((ROOT / "ports/pixman/port.json").read_text())["version"].split(".")
    (generated / "pixman").mkdir()
    (generated / "pixman/pixman-version.h").write_text(substitute(pixman / "pixman/pixman-version.h.in", {
        "PIXMAN_VERSION_MAJOR": pversion[0], "PIXMAN_VERSION_MINOR": pversion[1],
        "PIXMAN_VERSION_MICRO": pversion[2]}))
    (generated / "pixman/pixman-config.h").write_text(pixman_config(arch))


def ctors_size(readelf: str, program: Path) -> int:
    """Bytes of .ctors beyond the -1/0 terminators GCC's crtstuff may add."""
    listing = subprocess.run([readelf, "-SW", str(program)], capture_output=True, text=True, check=True).stdout
    for line in listing.splitlines():
        fields = line.replace("[ ", "[").split()
        if len(fields) > 5 and fields[1] == ".ctors":
            return int(fields[5], 16)
    return 0


class Builder:
    """Compiles, archives and links with one compiler command; records every
    command. `cc` is the compile/link driver, `ar` the archiver."""

    def __init__(self, cc: list[str], ar: str, out: Path, log, debug: bool, host: bool, readelf: str | None = None):
        self.cc, self.ar, self.out, self.log, self.debug, self.host = cc, ar, out, log, debug, host
        self.readelf = readelf
        self.commands: list[list[str]] = []

    def run(self, command: list[str]) -> None:
        self.commands.append(command)
        self.log.write(" ".join(command) + "\n")
        self.log.flush()
        subprocess.run(command, check=True, stdout=self.log, stderr=subprocess.STDOUT)

    def objects(self, group: str, sources: list[Path], flags: list[str]) -> list[Path]:
        directory = self.out / "objects" / group
        directory.mkdir(parents=True, exist_ok=True)
        result = []
        for source in sources:
            obj = directory / (source.stem + ".o")
            if obj.exists():
                raise ValueError(f"object name collision in {group}: {source.name}")
            self.run([*self.cc, *flags, *(["-g"] if self.debug else []), "-c", str(source), "-o", str(obj)])
            result.append(obj)
        return result

    def archive(self, name: str, objects: list[Path]) -> Path:
        target = self.out / "lib" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        self.run([self.ar, "rcs", str(target), *map(str, objects)])
        return target

    def link(self, name: str, objects: list[Path], libraries: list[Path], extra: list[str]) -> Path:
        target = self.out / "stage/bin" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        self.run([*self.cc, *map(str, objects), *map(str, libraries), *extra, "-o", str(target)])
        target.chmod(0o755)
        if self.readelf and ctors_size(self.readelf, target):
            raise ValueError(f"{name} has .ctors entries, which musl's startup never runs")
        return target


def build_stack(builder: Builder, trees: dict, generated: Path, backend: Path, backend_flags: list[str]) -> dict:
    """Build the three libraries and the programs; returns {name: path}."""
    wayland, pixman = trees["wayland"], trees["pixman"]
    winc = ["-I" + str(generated), "-I" + str(wayland / "src"), "-I" + str(wayland)]
    pinc = ["-I" + str(generated / "pixman"), "-I" + str(pixman / "pixman")]
    wflags = WAYLAND_CFLAGS + winc
    util = builder.objects("wayland-util", [wayland / s for s in WAYLAND_UTIL], wflags)
    private = builder.objects("wayland-private", [wayland / s for s in WAYLAND_PRIVATE], wflags)
    protocol = builder.objects("wayland-protocol", [generated / "wayland-protocol.c"], wflags)
    server = builder.objects("wayland-server", [wayland / s for s in WAYLAND_SERVER], wflags)
    client = builder.objects("wayland-client", [wayland / s for s in WAYLAND_CLIENT], wflags)
    libraries = {
        "libwayland-server.a": builder.archive("libwayland-server.a", server + protocol + private + util),
        "libwayland-client.a": builder.archive("libwayland-client.a", client + protocol + private + util),
        "libpixman-1.a": builder.archive("libpixman-1.a", builder.objects(
            "pixman", [pixman / "pixman" / s for s in PIXMAN], PIXMAN_CFLAGS + pinc)),
    }
    app_flags = APP_CFLAGS + winc + pinc + ["-I" + str(ROOT / "apps/compositor"), "-I" + str(ROOT / "apps/wlprobe")]
    compositor = builder.objects("compositor", COMPOSITOR + [generated / "xdg-shell-protocol.c"], app_flags)
    compositor += builder.objects("backend", [backend], app_flags + backend_flags)
    wlprobe = builder.objects("wlprobe", WLPROBE + [generated / "xdg-shell-protocol.c"], app_flags)
    wlgrow = builder.objects("wlgrow", WLGROW + [generated / "xdg-shell-protocol.c"], app_flags)
    system = ["-lm"] if builder.host else []
    programs = {
        "compositor": builder.link("compositor", compositor, [libraries["libwayland-server.a"],
                                   libraries["libpixman-1.a"]], system),
        "wlprobe": builder.link("wlprobe", wlprobe, [libraries["libwayland-client.a"]], system),
        "wlgrow": builder.link("wlgrow", wlgrow, [libraries["libwayland-client.a"]], system),
    }
    return {"libraries": libraries, "programs": programs}


def new_output(out: Path) -> Path:
    out = out.resolve()
    if out.exists() or out.is_symlink():
        raise ValueError(f"output already exists; choose a new --out directory: {out}")
    out.mkdir(parents=True)
    return out


def source_hashes() -> dict:
    files = [*COMPOSITOR, SEAT0_BACKEND, FAKE_BACKEND, *WLPROBE, *WLGROW, *APP_HEADERS, Path(__file__).resolve(),
             *[ROOT / "ports" / name / "port.json" for name in PORT_NAMES]]
    return {str(path.relative_to(ROOT)): digest(path) for path in files}


def command_scanner(args) -> int:
    out = new_output(args.out)
    port = port_descriptors()["wayland"]
    with (out / "build.log").open("w") as log:
        tree = extract(admit_archive(args.archives, port), port, out / "src")
        apply_patches(tree, port, log)
        (tree / "config.h").write_text(wayland_config(port["version"]))
        major, minor, micro = port["version"].split(".")
        (out / "include").mkdir()
        (out / "include/wayland-version.h").write_text(substitute(tree / "src/wayland-version.h.in", {
            "WAYLAND_VERSION_MAJOR": major, "WAYLAND_VERSION_MINOR": minor, "WAYLAND_VERSION_MICRO": micro,
            "WAYLAND_VERSION": port["version"]}))
        (out / "bin").mkdir()
        command = [args.cc, "-std=c99", "-D_POSIX_C_SOURCE=200809L", "-Werror=implicit-function-declaration", "-O2",
                   "-DHAVE_LIBXML=0", "-include", str(tree / "config.h"),
                   "-I" + str(out / "include"), "-I" + str(tree / "src"), str(tree / "src/scanner.c"),
                   str(tree / "src/wayland-util.c"), "-lexpat", "-o", str(out / "bin/wayland-scanner")]
        log.write(" ".join(command) + "\n")
        log.flush()
        subprocess.run(command, check=True, stdout=log, stderr=subprocess.STDOUT)
    version = subprocess.run([str(out / "bin/wayland-scanner"), "--version"], capture_output=True, text=True)
    reported = (version.stdout + version.stderr).strip()
    if port["version"] not in reported:
        raise ValueError(f"wayland-scanner reports {reported!r}, expected {port['version']}")
    manifest = {"schema_version": SCHEMA, "name": "wayland-scanner", "wayland": port["version"],
                "archive_sha256": port["sha256"], "host_cc": args.cc,
                "host_cc_version": subprocess.check_output([args.cc, "--version"], text=True).splitlines()[0],
                "command": command, "reported": reported,
                "files": {"bin/wayland-scanner": digest(out / "bin/wayland-scanner")}}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"[compositor] host wayland-scanner {reported} in {out / 'bin'}")
    return 0


def admit_scanner(directory: Path) -> Path:
    directory = directory.resolve()
    manifest = json.loads((directory / "manifest.json").read_text())
    port = port_descriptors()["wayland"]
    scanner = directory / "bin/wayland-scanner"
    if (manifest.get("name") != "wayland-scanner" or manifest.get("archive_sha256") != port["sha256"] or
            not scanner.is_file() or digest(scanner) != manifest["files"]["bin/wayland-scanner"]):
        raise ValueError("wayland-scanner build does not match the wayland pin")
    return scanner


def command_build(args) -> int:
    import ports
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
        # musl's printf family (used by libwayland's logging) needs binary128 helpers.
        raise ValueError("mips64 needs --softfp-build and --softfp-manifest-sha256 (tools/mips64_softfp.py)")
    supplements, softfp = [], None
    if args.softfp_build:
        from mips64_softfp import admit as admit_softfp
        archive, runtime = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch, args.mode,
                                        Path(toolchain["compiler"]))
        supplements = [str(archive)]
        softfp = {"manifest_sha256": args.softfp_manifest_sha256, "archive_sha256": digest(archive),
                  "profile": runtime["profile"]}
    scanner = admit_scanner(args.scanner)
    sdk = args.kernel_sdk.resolve()
    sdk_manifest = json.loads((sdk / "manifest.json").read_text())
    if sdk_manifest.get("arch") != args.arch or not (sdk / "include/ok/uapi/display.h").is_file() or \
            not (sdk / "include/ok/uapi/input.h").is_file():
        raise ValueError("--kernel-sdk is not an SDK for this profile with the seat0 UAPI")
    out = new_output(args.out)
    validate_build_path(out)
    profile = ports.driver_profile(args.arch, musl, musl_manifest, toolchain, frontend, supplements)
    (out / "driver.json").write_text(json.dumps(profile, indent=2) + "\n")
    driver = [sys.executable, "-B", str(ROOT / "tools/musl_cc.py"), str(out / "driver.json")]
    ar = str(Path(toolchain["bindir"]) / f"{toolchain['triple']}-ar")
    manifest = {"schema_version": SCHEMA, "name": "compositor", "architecture": args.arch, "mode": args.mode,
                "programs": list(PROGRAMS), "musl_manifest_sha256": digest(musl / "manifest.json"),
                "musl_build": str(musl), "toolchain": toolchain, "frontend": frontend,
                "compiler_runtime_supplement": softfp, "kernel_sdk": str(sdk),
                "kernel_sdk_manifest_sha256": digest(sdk / "manifest.json"),
                "kernel_sdk_abi": sdk_manifest.get("abi_version"), "scanner_sha256": digest(scanner), "sources": source_hashes(),
                "driver_sha256": digest(ROOT / "tools/musl_cc.py"),
                "linker_script_sha256": digest(ports.LINKER_SCRIPT),
                "personality": {"elf_osabi": 3, "name": "linux"}, "linkage": "static",
                "qualification": "cross-build-only", "status": "building", "executed": False,
                "files": {}, "elf": {}, "libraries": {}}
    try:
        with (out / "build.log").open("w") as log:
            prepared = prepare_sources(args.archives.resolve(), out / "work", log)
            manifest["ports"] = prepared["records"]
            builder = Builder(driver, ar, out, log, args.mode == "debug", host=False,
                              readelf=str(Path(toolchain["bindir"]) / f"{toolchain['triple']}-readelf"))
            generate(scanner, prepared["trees"], out / "generated", args.arch, builder.run)
            result = build_stack(builder, prepared["trees"], out / "generated", SEAT0_BACKEND,
                                 ["-I" + str(sdk / "include")])
            manifest["commands"] = builder.commands
            for name, path in result["libraries"].items():
                manifest["libraries"][f"lib/{name}"] = digest(path)
            for name, path in result["programs"].items():
                manifest["elf"][name] = inspect_elf(path, args.arch)
                manifest["files"][f"stage/bin/{name}"] = digest(path)
        manifest["status"] = "built-not-executed"
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        manifest["status"] = "build-failed"
        manifest["failure"] = str(exc)
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2, default=str) + "\n")
    shutil.rmtree(out / "work")
    print(f"[compositor] {args.arch}/{args.mode}: built {', '.join(PROGRAMS)}; manifest "
          f"{digest(out / 'manifest.json')}")
    return 0


def admit(build_dir: Path, manifest_sha256: str | None, arch: str, mode: str | None = None) -> dict:
    """Recheck a cross build: manifest pin (when given), profile, status and every staged file."""
    build_dir = build_dir.resolve()
    path = build_dir / "manifest.json"
    if manifest_sha256 is not None and digest(path) != manifest_sha256:
        raise ValueError("compositor manifest differs from the pinned SHA-256")
    manifest = json.loads(path.read_text())
    if manifest.get("schema_version") != SCHEMA or manifest.get("name") != "compositor":
        raise ValueError("not a compositor build manifest")
    if manifest.get("architecture") != arch or (mode is not None and manifest.get("mode") != mode):
        raise ValueError("compositor build profile differs from the image profile")
    if manifest.get("status") != "built-not-executed" or manifest.get("personality", {}).get("elf_osabi") != 3:
        raise ValueError("compositor build is not a completed Linux-personality build")
    if sorted(manifest.get("programs", [])) != sorted(PROGRAMS):
        raise ValueError("compositor build lacks a program")
    files = manifest.get("files", {})
    for program in PROGRAMS:
        name = f"stage/bin/{program}"
        target = build_dir / name
        if name not in files or not target.is_file() or target.is_symlink() or digest(target) != files[name]:
            raise ValueError(f"compositor artifact mismatch: {name}")
        data = target.read_bytes()[:9]
        if data[:4] != b"\x7fELF" or data[7] != 3:
            raise ValueError(f"compositor program is not marked Linux: {name}")
    return manifest


def command_host(args) -> int:
    scanner = admit_scanner(args.scanner)
    out = new_output(args.out)
    with (out / "build.log").open("w") as log:
        prepared = prepare_sources(args.archives.resolve(), out / "work", log)
        builder = Builder([args.cc] + (["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
                                       if args.sanitize else []), "ar", out, log, True, host=True)
        generate(scanner, prepared["trees"], out / "generated", None, builder.run)
        result = build_stack(builder, prepared["trees"], out / "generated", FAKE_BACKEND, [])
        manifest = {"schema_version": SCHEMA, "name": "compositor-host", "ports": prepared["records"],
                    "cc": args.cc, "sanitize": bool(args.sanitize), "sources": source_hashes(),
                    "commands": builder.commands,
                    "programs": {name: str(path) for name, path in result["programs"].items()}}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"[compositor] host build in {out / 'stage/bin'}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    scanner = commands.add_parser("scanner")
    scanner.add_argument("--archives", type=Path, required=True)
    scanner.add_argument("--cc", default="cc")
    scanner.add_argument("--out", type=Path, required=True)
    build = commands.add_parser("build")
    from kernel_sdk import ARCH_TRIPLES
    build.add_argument("--arch", choices=sorted(ARCH_TRIPLES), required=True)
    build.add_argument("--mode", choices=("debug", "release"), required=True)
    build.add_argument("--musl-build", type=Path, required=True)
    build.add_argument("--toolchain", type=Path, required=True)
    build.add_argument("--ppc-clang", type=Path)
    build.add_argument("--softfp-build", type=Path)
    build.add_argument("--softfp-manifest-sha256")
    build.add_argument("--kernel-sdk", type=Path, required=True)
    build.add_argument("--scanner", type=Path, required=True)
    build.add_argument("--archives", type=Path, required=True)
    build.add_argument("--out", type=Path, required=True)
    host = commands.add_parser("host")
    host.add_argument("--scanner", type=Path, required=True)
    host.add_argument("--archives", type=Path, required=True)
    host.add_argument("--cc", default="cc")
    host.add_argument("--sanitize", action="store_true")
    host.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        return {"scanner": command_scanner, "build": command_build, "host": command_host}[args.command](args)
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        print(f"build_compositor: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
