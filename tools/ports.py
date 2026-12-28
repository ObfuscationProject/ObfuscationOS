#!/usr/bin/env python3
"""Validate ports/*/port.json, print the build order and build one port.

  ports.py validate            check every descriptor
  ports.py order [NAME...]     print build order for the named ports (default: all)
  ports.py fetch --name NAME --dir DIR
                               download the descriptor's archive by its URL into
                               DIR/<archive>, admitted by the descriptor SHA-256
  ports.py build --name NAME --arch ARCH --mode MODE --archive FILE --toolchain DIR --out DIR
                 [--musl-build DIR] [--ppc-clang FILE] [--softfp-build DIR --softfp-manifest-sha256 HEX]

`build` runs the descriptor's recipe with the freestanding-GCC fallback
(tools/musl_cc.py) until the `<arch>-linux-musl` toolchain family exists. Every
input is explicit: the archive must match the descriptor pin, a dependent port
names its admitted musl build, and the output directory must be new. A failed
build keeps its logs and partial output, labelled in its manifest. Nothing here
executes target code.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parents[1]
PORTS = ROOT / "ports"
STATES = {"planned", "builds", "executes"}
PROFILES = {"i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc"}
REQUIRED = {"name", "version", "archive", "sha256", "license", "depends", "profiles", "state", "build"}
SYSTEMS = {"musl", "kconfig", "configure", "make", "xmake", "sources"}
RECIPES = {"musl", "kconfig", "configure"}
DEFINES = ["-D__linux__=1", "-D__linux=1", "-D__unix__=1", "-D__unix=1"]
# The Linux personality runs vfork and CLONE_VM|CLONE_VFORK as a
# copy-on-write fork, so ports keep upstream's vfork calls.
PORT_CFLAGS: list[str] = []
LINKER_SCRIPT = PORTS / "musl/static-exec.ld"
# The kconfig recipe sets these; a fragment may not.
RECIPE_SYMBOLS = {"CONFIG_EXTRA_CFLAGS", "CONFIG_EXTRA_LDFLAGS", "CONFIG_EXTRA_LDLIBS", "CONFIG_DEBUG",
                  "CONFIG_CROSS_COMPILER_PREFIX", "CONFIG_SYSROOT"}
APPLET = re.compile(r"\[\[?|[a-z0-9][a-z0-9_.+-]*")


def load() -> dict[str, dict]:
    ports = {}
    for descriptor in tree_files(PORTS, "*/port.json"):
        data = json.loads(descriptor.read_text())
        ports[descriptor.parent.name] = data
    return ports


def validate(ports: dict[str, dict]) -> list[str]:
    errors = []
    for directory, p in ports.items():
        missing = REQUIRED - set(p)
        if missing:
            errors.append(f"{directory}: missing fields {sorted(missing)}")
            continue
        if p["name"] != directory:
            errors.append(f"{directory}: name {p['name']!r} differs from directory")
        if p["sha256"] and not re.fullmatch(r"[0-9a-f]{64}", p["sha256"]):
            errors.append(f"{directory}: sha256 is not 64 hex digits")
        if not p["sha256"] and p["state"] != "planned":
            errors.append(f"{directory}: state {p['state']} requires a pinned sha256")
        if p["state"] not in STATES:
            errors.append(f"{directory}: unknown state {p['state']}")
        if p["license"] == "review" and p["state"] != "planned":
            errors.append(f"{directory}: licence under review cannot leave planned")
        if not set(p["profiles"]) <= PROFILES:
            errors.append(f"{directory}: unknown profiles {sorted(set(p['profiles']) - PROFILES)}")
        if p["state"] == "executes" and not p["profiles"]:
            errors.append(f"{directory}: executes requires at least one qualified profile")
        for dep in p["depends"]:
            if dep not in ports:
                errors.append(f"{directory}: unknown dependency {dep}")
        limit = p.get("download_limit_bytes", FETCH_LIMIT)
        if type(limit) is not int or not FETCH_LIMIT <= limit <= FETCH_LIMIT_MAX:
            errors.append(f"{directory}: download_limit_bytes must be an integer from 64 to 256 MiB")
        if p["build"].get("system") not in SYSTEMS:
            errors.append(f"{directory}: unknown build system")
        if p["build"].get("system") == "kconfig" and not (PORTS / directory / str(p["build"].get("config"))).is_file():
            errors.append(f"{directory}: kconfig build needs its config fragment")
        if p["build"].get("system") == "sources":
            builder = PurePosixPath(str(p["build"].get("builder")))
            if builder.is_absolute() or ".." in builder.parts or builder.parts[:1] != ("tools",) or \
                    not (ROOT / builder).is_file():
                errors.append(f"{directory}: a sources build names its builder under tools/")
        for patch in p["build"].get("patches", []):
            if PurePosixPath(patch).parts[:1] != ("patches",) or ".." in PurePosixPath(patch).parts or \
                    not (PORTS / directory / patch).is_file():
                errors.append(f"{directory}: patch {patch} must be a file under ports/{directory}/patches")
    return errors


def order(ports: dict[str, dict], wanted: list[str]) -> list[str]:
    result: list[str] = []
    visiting: set[str] = set()

    def visit(name: str) -> None:
        if name in result:
            return
        if name in visiting:
            raise SystemExit(f"dependency cycle through {name}")
        visiting.add(name)
        for dep in ports[name]["depends"]:
            visit(dep)
        visiting.discard(name)
        result.append(name)

    for name in wanted:
        if name not in ports:
            raise SystemExit(f"unknown port {name}")
        visit(name)
    return result


def digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def tree_files(directory: Path, pattern: str = "*") -> list[Path]:
    """Check a source glob against the index, including ignored additions."""
    files = sorted(directory.glob(pattern))
    if (ROOT / ".git").exists():
        relative = directory.relative_to(ROOT)
        names = subprocess.check_output(["git", "-C", str(ROOT), "ls-files", "-z", "--", str(relative)])
        tracked = sorted(ROOT / os.fsdecode(name) for name in names.split(b"\0") if name and
                         Path(os.fsdecode(name)).match(pattern))
        if files != tracked:
            raise ValueError(f"untracked or missing build input: {relative}")
    if any(path.is_symlink() or not path.is_file() for path in files):
        raise ValueError(f"expected regular build inputs: {directory}")
    return files


def source_hashes(files, names=()) -> dict:
    paths = set(files)
    for name in names:
        descriptor = PORTS / name / "port.json"
        paths.add(descriptor)
        recipe = json.loads(descriptor.read_bytes())["build"]
        paths.update(descriptor.parent / patch for patch in recipe.get("patches", []))
    return {path.relative_to(ROOT).as_posix(): digest(path) for path in sorted(paths)}


def target_inputs(sources: dict) -> dict:
    from musl_source import musl_inputs
    common = source_hashes([ROOT / "tools" / name for name in ("ports.py", "mips64_softfp.py", "build_musl_probe.py")] +
                           [ROOT / "docs/plans/contracts/mips64-softfp.json"])
    return {"sources": sources | common | musl_inputs(), "driver_sha256": digest(ROOT / "tools/musl_cc.py"),
            "linker_script_sha256": digest(LINKER_SCRIPT)}


def check_inputs(manifest: dict, expected: dict) -> None:
    for field, value in expected.items():
        if manifest.get(field) != value:
            raise ValueError(f"rebuild {manifest['name']}: stale or missing {field}")


def kconfig_inputs(port: dict) -> dict:
    directory = PORTS / port["name"]
    recipe = port["build"]
    return {**target_inputs(source_hashes([directory / "NOTICES"])),
            "archive_sha256": port["sha256"], "descriptor_sha256": digest(directory / "port.json"),
            "config_fragment_sha256": digest(directory / recipe["config"]),
            "patches": {f"{port['name']}/{patch}": digest(directory / patch) for patch in recipe.get("patches", [])}}


def config_lines(text: str) -> list[str]:
    """Requested `CONFIG_X=value` lines of a kconfig fragment, in order."""
    lines = [line.strip() for line in text.splitlines() if line.strip() and not line.startswith("#")]
    for line in lines:
        if not re.fullmatch(r'CONFIG_[A-Z0-9_]+=(y|[0-9]+|"[^"\\]*")', line):
            raise ValueError(f"unsupported kconfig fragment line: {line}")
    names = [line.split("=", 1)[0] for line in lines]
    if len(set(names)) != len(names):
        raise ValueError("kconfig fragment sets a symbol twice")
    if RECIPE_SYMBOLS & set(names):
        raise ValueError("kconfig fragment sets recipe-owned symbols: " + ", ".join(sorted(RECIPE_SYMBOLS & set(names))))
    return lines


def config_symbol(line: str) -> str | None:
    match = re.fullmatch(r"(CONFIG_[A-Za-z0-9_]+)=.*|# (CONFIG_[A-Za-z0-9_]+) is not set", line.strip())
    return (match.group(1) or match.group(2)) if match else None


def merge_config(text: str, requested: list[str]) -> str:
    """Set the requested symbols in a .config, appending those it omits."""
    wanted = {line.split("=", 1)[0]: line for line in requested}
    lines = [wanted.pop(config_symbol(line)) if config_symbol(line) in wanted else line for line in text.splitlines()]
    return "\n".join(lines + list(wanted.values())) + "\n"


def disable_unrequested(text: str, requested: list[str]) -> str:
    names = {line.split("=", 1)[0] for line in requested}
    return "".join(f"# {config_symbol(line)} is not set\n" if line.endswith("=y") and config_symbol(line) not in names
                   else line + "\n" for line in text.splitlines())


def resolve_config(path: Path, base: str, requested: list[str], oldconfig) -> str:
    """Requested symbols on, every other boolean off unless a `select` forces it.

    BusyBox's kconfig resets all changeable symbols in allnoconfig even after
    reading KCONFIG_ALLCONFIG, so the fragment is merged into the allnoconfig
    result and `oldconfig` (default answers) runs until nothing changes.
    """
    current, previous = merge_config(base, requested), None
    for _ in range(12):
        path.write_text(current)
        oldconfig()
        resolved = path.read_text()
        if resolved == previous:
            return resolved
        previous = resolved
        current = merge_config(disable_unrequested(resolved, requested), requested)
    raise ValueError("kconfig resolution did not converge")


def unmet_config(requested: list[str], resolved: str) -> list[str]:
    """Requested lines the resolved .config does not contain verbatim."""
    present = set(resolved.splitlines())
    return [line for line in requested if line not in present]


def applet_names(links: str) -> list[str]:
    """Basenames of a BusyBox `busybox.links` install list, all to /bin."""
    names = []
    for line in links.splitlines():
        path = PurePosixPath(line.strip())
        if not line.strip():
            continue
        if (not path.is_absolute() or path.parts[1:-1] not in (("bin",), ("sbin",), ("usr", "bin"), ("usr", "sbin"))
                or not APPLET.fullmatch(path.name) or path.name == "busybox"):
            raise ValueError(f"unexpected applet install path: {line.strip()}")
        names.append(path.name)
    if not names or len(set(names)) != len(names):
        raise ValueError("applet list is empty or names an applet twice")
    return sorted(names)


def admit_archive(path: Path, port: dict) -> str:
    """Check the pinned archive bytes and that every member stays in one tree."""
    if digest(path) != port["sha256"]:
        raise ValueError(f"{port['name']} archive checksum differs from the descriptor pin")
    top = f"{port['name']}-{port['version']}"
    seen, total = set(), 0
    with tarfile.open(path, "r:*") as archive:
        for member in archive:
            name = PurePosixPath(member.name)
            # A descriptor may name symlinks it tolerates; extraction skips them.
            skipped = member.issym() and member.name in port.get("build", {}).get("skip_symlinks", [])
            if (name.is_absolute() or ".." in name.parts or "\\" in member.name or not name.parts or
                    name.parts[0] != top or not (member.isfile() or member.isdir() or skipped) or member.name in seen):
                raise ValueError(f"unsafe or duplicate {port['name']} archive member: {member.name}")
            seen.add(member.name)
            total += member.size
            if len(seen) > 20000 or total > 256 * 1024 * 1024:
                raise ValueError(f"{port['name']} archive exceeds the source extraction budget")
    return top


def extract(path: Path, directory: Path) -> None:
    # Called only after admit_archive on the same copied bytes.
    with tarfile.open(path, "r:*") as archive:
        for member in archive:
            target = directory / member.name
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            if member.issym():
                continue  # admitted only through the descriptor's skip_symlinks
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.extractfile(member) as source, target.open("xb") as output:
                shutil.copyfileobj(source, output)
            target.chmod(member.mode & 0o755)


def clean_env() -> dict:
    env = os.environ.copy()
    for name in ("CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "LIBRARY_PATH",
                 "GCC_EXEC_PREFIX", "COMPILER_PATH", "CFLAGS", "CPPFLAGS", "LDFLAGS", "DESTDIR", "CC",
                 "CROSS_COMPILE", "MAKEFLAGS", "MFLAGS", "KCONFIG_CONFIG", "KCONFIG_ALLCONFIG"):
        env.pop(name, None)
    env.update(LC_ALL="C", SOURCE_DATE_EPOCH="1708128000", KCONFIG_NOTIMESTAMP="1",
               PYTHONDONTWRITEBYTECODE="1")
    return env


def fallback_toolchain(toolchain: Path, arch: str) -> dict:
    """Admit the freestanding `*-elf` compiler family for one profile."""
    from kernel_sdk import ARCH_TRIPLES
    from musl_source import FLAGS, validate_build_path
    triple = ARCH_TRIPLES[arch]
    bindir = toolchain.resolve() / "bin"
    linux = next(row["linux_target"] for row in json.loads((ROOT / "docs/plans/contracts/ledger.json").read_text())
                 ["architectures"] if row["id"] == arch)
    if (bindir / f"{linux}-gcc").exists():
        raise ValueError(f"{linux}-gcc found: the hosted musl toolchain family is not wired into this recipe yet")
    tools = {}
    for tool in ("gcc", "ar", "ranlib", "strip", "nm", "objcopy", "objdump", "readelf", "as", "ld"):
        if not (bindir / f"{triple}-{tool}").is_file():
            raise ValueError(f"missing explicit cross tool: {triple}-{tool}")
        tools[tool] = digest(bindir / f"{triple}-{tool}")
    compiler = bindir / f"{triple}-gcc"
    if subprocess.check_output([str(compiler), "-dumpmachine"], text=True).strip() != triple:
        raise ValueError(f"cross compiler target is not {triple}")
    validate_build_path(toolchain.resolve())
    if arch == "ppc":
        # Soft-float callers need the soft-float libgcc; a --disable-multilib
        # powerpc-eabi GCC only has the hard-float one and cannot link them.
        multilib = subprocess.check_output([str(compiler), *FLAGS[arch], "-print-multi-directory"], text=True).strip()
        if multilib != "nof":
            raise ValueError("PowerPC ports need a powerpc-eabi GCC whose -msoft-float multilib is 'nof'")
    return {"family": "elf-fallback", "triple": triple, "linux_target": linux, "bindir": str(bindir),
            "compiler": str(compiler), "tool_sha256": tools,
            "version": subprocess.check_output([str(compiler), "-dumpfullversion"], text=True).strip()}


def driver_profile(arch: str, musl: Path, manifest: dict, toolchain: dict, frontend: dict | None,
                   supplements: list[str], work: Path, *extra: Path) -> dict:
    abi = [flag for flag in manifest["cflags"] if flag not in ("-O2", "-g")]
    include = subprocess.check_output([toolchain["compiler"], *abi, "-print-file-name=include"], text=True).strip()
    # Keep assertion paths out of strings as well as debug information.
    roots = {"os": ROOT, "musl": musl, "toolchain": Path(toolchain["bindir"]).parent, "build": work}
    roots.update({f"include{i}": path for i, path in enumerate(extra)})
    maps = [f"-ffile-prefix-map={path.resolve()}=/usr/src/{name}" for name, path in roots.items()]
    return {"schema_version": 1, "arch": arch, "mode": manifest["mode"], "compiler": toolchain["compiler"], "prefix_maps": maps,
            "frontend": None if frontend is None else {
                "path": frontend["path"], "flags": frontend["flags"],
                "include": subprocess.check_output([frontend["path"], "-print-resource-dir"], text=True).strip() + "/include"},
            "abi_flags": abi, "defines": DEFINES, "include": str(musl / "sysroot/usr/include"),
            "lib": str(musl / "sysroot/usr/lib"), "compiler_include": include, "ldflags": manifest["ldflags"],
            "linker_script": str(LINKER_SCRIPT), "user_base": "0x10000000" if arch in ("aarch64", "arm32") else "0x40000000",
            "supplements": supplements, "elf_abi_version": 1 if arch in ("mips", "mips64") else 0}


def build_musl(port: dict, args) -> dict:
    from musl_source import build_static, source_pin
    if port["sha256"] != source_pin()["archive_sha256"]:
        raise ValueError("musl descriptor pin differs from the ledger musl reference")
    fallback_toolchain(args.toolchain, args.arch)
    return build_static(argparse.Namespace(archive=args.archive, arch=args.arch, toolchain=args.toolchain,
                                           mode=args.mode, out=args.out, jobs=args.jobs, ppc_clang=args.ppc_clang))


def build_kconfig(port: dict, args) -> dict:
    from build_musl_probe import admit_musl_build
    from musl_source import inspect_elf, ppc_frontend, validate_build_path
    from mips64_softfp import admit as admit_softfp
    import musl_cc
    if args.musl_build is None:
        raise ValueError(f"{port['name']} needs --musl-build with the admitted musl sysroot")
    musl = args.musl_build.resolve()
    musl_manifest = admit_musl_build(musl, args.arch)
    if musl_manifest["mode"] != args.mode:
        raise ValueError("musl build mode differs from the requested port mode")
    toolchain = fallback_toolchain(args.toolchain, args.arch)
    if musl_manifest["tool_sha256"]["gcc"] != toolchain["tool_sha256"]["gcc"]:
        raise ValueError("port compiler differs from the compiler that built the admitted musl sysroot")
    frontend = ppc_frontend(args.arch, args.ppc_clang, required=True)
    if bool(args.softfp_build) != bool(args.softfp_manifest_sha256):
        raise ValueError("soft-fp build and manifest hash must be supplied together")
    if (args.arch == "mips64") != bool(args.softfp_build):
        raise ValueError("MIPS64 ports need --softfp-build; other profiles refuse it")
    supplements, softfp = [], None
    if args.softfp_build:
        archive, runtime = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch,
                                        args.mode, Path(toolchain["compiler"]))
        supplements = [str(archive)]
        softfp = {"manifest_sha256": args.softfp_manifest_sha256, "archive_sha256": digest(archive),
                  "profile": runtime["profile"]}
    inputs = kconfig_inputs(port)
    fragment = PORTS / port["name"] / port["build"]["config"]
    patches = [PORTS / patch for patch in inputs["patches"]]
    requested = config_lines(fragment.read_text()) + (["CONFIG_DEBUG=y"] if args.mode == "debug" else [])
    # clang_cflags apply only where the Linux clang frontend compiles the port.
    cflags = PORT_CFLAGS + (port["build"].get("clang_cflags", []) if frontend else [])
    requested.append(f'CONFIG_EXTRA_CFLAGS="{" ".join(cflags)}"')
    output = args.out.resolve()
    if output.exists() or output.is_symlink():
        raise ValueError(f"output already exists; choose a new --out directory: {output}")
    validate_build_path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    host_cc = shutil.which("gcc")
    if host_cc is None:
        raise ValueError("kconfig ports need a host gcc for their generators")
    work = Path(tempfile.mkdtemp(prefix=f".{port['name']}-stage-", dir=output.parent))
    commands: list[list[str]] = []
    manifest = {"schema_version": 1, "name": port["name"], "version": port["version"], "license": port["license"],
                **inputs,
                "architecture": args.arch, "mode": args.mode, "toolchain": toolchain, "frontend": frontend,
                "musl_manifest_sha256": digest(musl / "manifest.json"), "musl_build": str(musl),
                "compiler_runtime_supplement": softfp,
                "requested_config": requested, "port_cflags": cflags,
                "host_compiler": {"path": host_cc, "sha256": digest(Path(host_cc))},
                "personality": {"elf_osabi": 3, "name": "linux"}, "qualification": "cross-build-only",
                "commands": commands, "status": "building", "executed": False, "files": {}}
    env = clean_env()

    def run(command: list[str], log: str, answers: bytes | None = None) -> None:
        commands.append(command)
        with (work / log).open("a") as stream:
            if subprocess.run(command, cwd=work, env=env, input=answers, stdout=stream,
                              stderr=subprocess.STDOUT).returncode:
                raise ValueError(f"{log} failed")

    try:
        copy = work / port["archive"]
        shutil.copyfile(args.archive, copy)
        source = work / "source" / admit_archive(copy, port)
        extract(copy, work / "source")
        for patch in patches:
            run(["patch", "-p1", "--forward", "--batch", "--no-backup-if-mismatch", "-d", str(source),
                 "-i", str(patch)], "patch.log")
        driver = work / "driver"
        driver.mkdir()
        profile = driver_profile(args.arch, musl, musl_manifest, toolchain, frontend, supplements, work)
        (driver / "profile.json").write_text(json.dumps(profile, indent=2) + "\n")
        shim = driver / "cc"
        shim.write_text(f'#!/bin/sh\nexec {sys.executable} -B {musl_cc.__file__} {driver / "profile.json"} "$@"\n')
        shim.chmod(0o755)
        build = work / "build"
        build.mkdir()
        common = ["make", "-C", str(source), f"O={build}", f"HOSTCC={host_cc}"]
        run([*common, "allnoconfig"], "config.log")
        # Empty answers take each new symbol's default; resolve_config then
        # switches off everything not requested or selected.
        resolved = resolve_config(build / ".config", (build / ".config").read_text(), requested,
                                  lambda: run([*common, "oldconfig"], "config.log", b"\n" * 8192))
        unmet = unmet_config(requested, resolved)
        if unmet:
            raise ValueError("resolved .config drops requested symbols: " + ", ".join(unmet))
        cross = f"CROSS_COMPILE={toolchain['bindir']}/{toolchain['triple']}-"
        links = port["build"]["program"] + ".links"
        run([*common, f"CC={shim}", cross, f"-j{args.jobs}", port["build"]["program"], links], "build.log")
        program = build / port["build"]["program"]
        musl_cc.mark_linux(program, profile)
        manifest["elf"] = inspect_elf(program, args.arch)
        applets = applet_names((build / links).read_text())
        stage = work / "stage"
        (stage / "bin").mkdir(parents=True)
        shutil.copy2(program, stage / "bin" / program.name)
        share = stage / "share" / port["name"]
        shutil.copytree(source / port["build"]["testsuite"], share / "testsuite")
        shutil.copy2(build / ".config", share / ".config")
        (share / "applets").write_text("\n".join(applets) + "\n")
        licenses = stage / "share/licenses" / port["name"]
        licenses.mkdir(parents=True)
        shutil.copy2(source / "LICENSE", licenses / "LICENSE")
        shutil.copyfile(PORTS / port["name"] / "NOTICES", licenses / "NOTICES")
        manifest.update(applets=applets, elf_sha256=digest(program), config_sha256=digest(build / ".config"),
                        status="built-not-executed")
    except (ValueError, OSError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        manifest["status"] = "build-failed"
        manifest["failure"] = str(exc)
    finally:
        for path in sorted((work / "stage").rglob("*")) if (work / "stage").is_dir() else []:
            if path.is_file():
                manifest["files"][path.relative_to(work).as_posix()] = digest(path)
        (work / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        work.rename(output)
    if manifest["status"] != "built-not-executed":
        raise ValueError(f"{manifest['failure']}; failure record preserved in {output}")
    return manifest


def configure_inputs(port: dict) -> dict:
    directory = PORTS / port["name"]
    recipe = port["build"]
    include = directory / recipe["include"] if recipe.get("include") else None
    shims = sorted(p for p in include.rglob("*") if p.is_file()) if include else []
    return {**target_inputs(source_hashes([directory / "port.json"])),
            "archive_sha256": port["sha256"], "descriptor_sha256": digest(directory / "port.json"),
            "configure": recipe["configure"], "cppflags": recipe.get("cppflags", []),
            "configure_cache": recipe.get("configure_cache", {}),
            "shims": {p.relative_to(PORTS).as_posix(): digest(p) for p in shims},
            "patches": {f"{port['name']}/{p}": digest(directory / p) for p in recipe.get("patches", [])}}


def build_configure(port: dict, args) -> dict:
    """An autoconf port cross-configured for `<linux_target>` with the musl
    driver as CC; the descriptor names the make steps, the programs to stage
    and an optional include directory of Linux UAPI shims (musl ships none)."""
    from build_musl_probe import admit_musl_build
    from musl_source import inspect_elf, ppc_frontend, validate_build_path
    from mips64_softfp import admit as admit_softfp
    import musl_cc
    if args.musl_build is None:
        raise ValueError(f"{port['name']} needs --musl-build with the admitted musl sysroot")
    musl = args.musl_build.resolve()
    musl_manifest = admit_musl_build(musl, args.arch)
    if musl_manifest["mode"] != args.mode:
        raise ValueError("musl build mode differs from the requested port mode")
    toolchain = fallback_toolchain(args.toolchain, args.arch)
    if musl_manifest["tool_sha256"]["gcc"] != toolchain["tool_sha256"]["gcc"]:
        raise ValueError("port compiler differs from the compiler that built the admitted musl sysroot")
    frontend = ppc_frontend(args.arch, args.ppc_clang, required=True)
    if bool(args.softfp_build) != bool(args.softfp_manifest_sha256):
        raise ValueError("soft-fp build and manifest hash must be supplied together")
    if (args.arch == "mips64") != bool(args.softfp_build):
        raise ValueError("MIPS64 ports need --softfp-build; other profiles refuse it")
    supplements, softfp = [], None
    if args.softfp_build:
        archive, runtime = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch,
                                        args.mode, Path(toolchain["compiler"]))
        supplements = [str(archive)]
        softfp = {"manifest_sha256": args.softfp_manifest_sha256, "archive_sha256": digest(archive),
                  "profile": runtime["profile"]}
    recipe = port["build"]
    patches = [PORTS / port["name"] / patch for patch in recipe.get("patches", [])]
    include = PORTS / port["name"] / recipe["include"] if recipe.get("include") else None
    output = args.out.resolve()
    if output.exists() or output.is_symlink():
        raise ValueError(f"output already exists; choose a new --out directory: {output}")
    validate_build_path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    host_cc = shutil.which("gcc")
    if host_cc is None:
        raise ValueError("configure ports need a host gcc for their build-time generators")
    work = Path(tempfile.mkdtemp(prefix=f".{port['name']}-stage-", dir=output.parent))
    commands: list[list[str]] = []
    manifest = {"schema_version": 1, "name": port["name"], "version": port["version"], "license": port["license"],
                **configure_inputs(port),
                "architecture": args.arch, "mode": args.mode, "toolchain": toolchain, "frontend": frontend,
                "musl_manifest_sha256": digest(musl / "manifest.json"), "musl_build": str(musl),
                "compiler_runtime_supplement": softfp,
                "host_compiler": {"path": host_cc, "sha256": digest(Path(host_cc))},
                "personality": {"elf_osabi": 3, "name": "linux"}, "qualification": "cross-build-only",
                "commands": commands, "status": "building", "executed": False, "files": {}, "elf": {},
                "programs": sorted(recipe["programs"])}
    env = clean_env()
    env.update(PATH="/usr/bin:/bin")

    def run(command: list[str], log: str, cwd: Path) -> None:
        commands.append(command)
        with (work / log).open("a") as stream:
            if subprocess.run(command, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=stream,
                              stderr=subprocess.STDOUT).returncode:
                raise ValueError(f"{log} failed")

    try:
        copy = work / port["archive"]
        shutil.copyfile(args.archive, copy)
        source = work / "source" / admit_archive(copy, port)
        extract(copy, work / "source")
        for patch in patches:
            run(["patch", "-p1", "--forward", "--batch", "--no-backup-if-mismatch", "-d", str(source),
                 "-i", str(patch)], "patch.log", work)
        driver = work / "driver"
        driver.mkdir()
        profile = driver_profile(args.arch, musl, musl_manifest, toolchain, frontend, supplements, work)
        (driver / "profile.json").write_text(json.dumps(profile, indent=2) + "\n")
        shim = driver / "cc"
        shim.write_text(f'#!/bin/sh\nexec {sys.executable} -B {musl_cc.__file__} {driver / "profile.json"} "$@"\n')
        shim.chmod(0o755)
        build = work / "build"
        build.mkdir()
        prefix = f"{toolchain['bindir']}/{toolchain['triple']}-"
        variables = [f"CC={shim}", f"BUILD_CC={host_cc}", f"AR={prefix}ar", f"RANLIB={prefix}ranlib",
                     f"STRIP={prefix}strip", "CFLAGS=" + ("-g -O2" if args.mode == "debug" else "-O2")]
        # musl 1.2.5 has lseek64 only as a macro (_LARGEFILE64_SOURCE), so a
        # descriptor may preset configure's link-test results.
        cppflags = ([f"-I{include}"] if include else []) + recipe.get("cppflags", [])
        if cppflags:
            variables.append("CPPFLAGS=" + " ".join(cppflags))
        variables += [f"{key}={value}" for key, value in sorted(recipe.get("configure_cache", {}).items())]
        run(["env", *variables, str(source / "configure"), f"--host={toolchain['linux_target']}",
             "--build=x86_64-pc-linux-gnu", "--prefix=/usr", *recipe["configure"]], "configure.log", build)
        for step in recipe["make"]:
            run(["make", f"-j{args.jobs}", *step], "build.log", build)
        stage = work / "stage"
        (stage / "bin").mkdir(parents=True)
        for name, relative in sorted(recipe["programs"].items()):
            program = build / relative
            musl_cc.mark_linux(program, profile)
            target = stage / "bin" / name
            # Staged programs are stripped; the build tree keeps the debug ELF.
            subprocess.run([f"{prefix}strip", "-o", str(target), str(program)], check=True, env=env)
            musl_cc.mark_linux(target, profile)
            target.chmod(0o755)
            manifest["elf"][name] = inspect_elf(target, args.arch)
        licenses = stage / "share/licenses" / port["name"]
        licenses.mkdir(parents=True)
        for license_file in recipe.get("licenses", []):
            shutil.copy2(source / license_file, licenses / license_file)
        manifest["status"] = "built-not-executed"
    except (ValueError, OSError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        manifest["status"] = "build-failed"
        manifest["failure"] = str(exc)
    finally:
        for path in sorted((work / "stage").rglob("*")) if (work / "stage").is_dir() else []:
            if path.is_file():
                manifest["files"][path.relative_to(work).as_posix()] = digest(path)
        (work / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        work.rename(output)
    if manifest["status"] != "built-not-executed":
        raise ValueError(f"{manifest['failure']}; failure record preserved in {output}")
    return manifest


def admit_programs(build: Path, manifest_sha256: str, arch: str, name: str, mode: str | None = None) -> dict:
    """Admit one finished configure port build (its staged programs) for image staging."""
    from musl_source import inspect_elf
    build = build.resolve()
    path = build / "manifest.json"
    if not re.fullmatch(r"[0-9a-f]{64}", manifest_sha256 or "") or digest(path) != manifest_sha256:
        raise ValueError("port build manifest hash mismatch")
    manifest = json.loads(path.read_text())
    port = load().get(name, {})
    if (manifest.get("schema_version") != 1 or manifest.get("name") != name or
            manifest.get("status") != "built-not-executed" or manifest.get("executed") is not False or
            manifest.get("architecture") != arch or (mode is not None and manifest.get("mode") != mode) or
            port.get("build", {}).get("system") != "configure" or manifest.get("version") != port.get("version") or
            manifest.get("archive_sha256") != port.get("sha256") or
            manifest.get("programs") != sorted(port["build"]["programs"])):
        raise ValueError("port build is not a finished build of the pinned descriptor for this profile")
    files = manifest.get("files")
    if not isinstance(files, dict):
        raise ValueError("port build has no file inventory")
    check_inputs(manifest, configure_inputs(port))
    check_inventory(build, files)
    required = {f"stage/bin/{p}" for p in manifest["programs"]}
    required.update(f"stage/share/licenses/{name}/{p}" for p in port["build"].get("licenses", []))
    if set(files) != required:
        raise ValueError("unexpected configure port inventory")
    for relative, expected in files.items():
        target = build / relative
        pure = PurePosixPath(relative)
        if (pure.is_absolute() or ".." in pure.parts or target.is_symlink() or not target.is_file() or
                digest(target) != expected):
            raise ValueError("port build artifact mismatch: " + relative)
    for program in manifest["programs"]:
        target = build / "stage/bin" / program
        if f"stage/bin/{program}" not in files or inspect_elf(target, arch) != manifest["elf"].get(program) or \
                target.read_bytes()[7] != 3:
            raise ValueError(f"port program {program} differs from its manifest")
    return manifest


def check_inventory(build: Path, files: dict, tree: str = "stage") -> None:
    """Only regular manifest files and their parent directories may be staged."""
    root = build / tree
    if root.is_symlink() or not root.is_dir():
        raise ValueError(f"invalid stage directory: {root}")
    parents = {parent for name in files for parent in Path(name).parents}
    remaining = set(files)
    for path in root.rglob("*"):
        name = path.relative_to(build)
        if path.is_symlink():
            raise ValueError(f"symlink in stage: {name}")
        if path.is_dir() and name in parents:
            continue
        if not path.is_file() or name.as_posix() not in remaining:
            raise ValueError(f"unexpected entry in stage inventory: {name}")
        remaining.remove(name.as_posix())
    if remaining:
        raise ValueError(f"stage missing manifest entries: {sorted(remaining)}")


def admit(build: Path, manifest_sha256: str, arch: str, mode: str | None = None) -> dict:
    """Admit one finished kconfig port build for image staging."""
    from musl_source import inspect_elf
    build = build.resolve()
    path = build / "manifest.json"
    if not re.fullmatch(r"[0-9a-f]{64}", manifest_sha256 or "") or digest(path) != manifest_sha256:
        raise ValueError("port build manifest hash mismatch")
    manifest = json.loads(path.read_text())
    port = load().get(manifest.get("name"), {})
    if (manifest.get("schema_version") != 1 or manifest.get("status") != "built-not-executed" or
            manifest.get("executed") is not False or manifest.get("architecture") != arch or
            (mode is not None and manifest.get("mode") != mode) or port.get("build", {}).get("system") != "kconfig" or
            manifest.get("version") != port.get("version") or manifest.get("archive_sha256") != port.get("sha256")):
        raise ValueError("port build is not a finished build of the pinned descriptor for this profile")
    check_inputs(manifest, kconfig_inputs(port))
    files = manifest.get("files")
    program = f"stage/bin/{port['build']['program']}"
    if not isinstance(files, dict) or program not in files or files[program] != manifest.get("elf_sha256"):
        raise ValueError("port build lacks its audited program")
    if files.get(f"stage/share/licenses/{port['name']}/NOTICES") != digest(PORTS / port["name"] / "NOTICES"):
        raise ValueError("missing or stale port notices")
    check_inventory(build, files)
    for name, expected in files.items():
        target = build / name
        pure = PurePosixPath(name)
        if (pure.is_absolute() or ".." in pure.parts or target.is_symlink() or not target.is_file() or
                digest(target) != expected):
            raise ValueError("port build artifact mismatch: " + name)
    if inspect_elf(build / program, arch) != manifest.get("elf") or (build / program).read_bytes()[7] != 3:
        raise ValueError("port program ELF identity differs from its manifest")
    applets = manifest.get("applets")
    if not isinstance(applets, list) or applets != sorted(set(applets)) or not all(
            isinstance(name, str) and APPLET.fullmatch(name) for name in applets):
        raise ValueError("port build applet list is invalid")
    return manifest


FETCH_LIMIT = 64 * 1024 * 1024
FETCH_LIMIT_MAX = 256 * 1024 * 1024


FETCH_ATTEMPTS = 3


def fetch(port: dict, directory: Path, opener=urllib.request.urlopen, pause=time.sleep) -> Path:
    """Download the descriptor archive into directory/<archive>, admitted by its pin.

    An existing file is kept only when its bytes match the pin; a mismatch is an
    error, never overwritten. A download lands under a temporary name and is
    renamed only after its SHA-256 equals the descriptor's. Network errors are
    retried (FETCH_ATTEMPTS in all); a checksum mismatch is not.
    """
    if not re.fullmatch(r"[0-9a-f]{64}", port.get("sha256") or ""):
        raise ValueError(f"{port['name']} has no pinned archive hash")
    url = port.get("url") or ""
    if not url.startswith("https://"):
        raise ValueError(f"{port['name']} descriptor has no https archive URL")
    name = port["archive"]
    if PurePosixPath(name).name != name or name in ("", ".", ".."):
        raise ValueError(f"{port['name']} archive name is not a plain file name")
    target = directory / name
    if target.exists():
        if target.is_symlink() or not target.is_file() or digest(target) != port["sha256"]:
            raise ValueError(f"{target} exists and differs from the {port['name']} descriptor pin")
        return target
    # A descriptor may raise the budget for one large archive (GCC), bounded.
    limit = port.get("download_limit_bytes", FETCH_LIMIT)
    directory.mkdir(parents=True, exist_ok=True)
    for attempt in range(1, FETCH_ATTEMPTS + 1):
        print(f"[ports] fetching {name} from {url} (attempt {attempt}/{FETCH_ATTEMPTS})", file=sys.stderr)
        handle, temporary = tempfile.mkstemp(prefix=f".{name}.", dir=directory)
        try:
            h, total = hashlib.sha256(), 0
            with os.fdopen(handle, "wb") as output, opener(url, timeout=60) as response:
                while chunk := response.read(1024 * 1024):
                    total += len(chunk)
                    if total > limit:
                        raise ValueError(f"{port['name']} archive exceeds the download budget")
                    h.update(chunk)
                    output.write(chunk)
            if h.hexdigest() != port["sha256"]:
                raise ValueError(f"{port['name']} download from {url} differs from the descriptor pin")
            os.chmod(temporary, 0o644)
            os.rename(temporary, target)
            return target
        except OSError as exc:  # URLError, timeouts and resets; ValueError is final
            if attempt == FETCH_ATTEMPTS:
                raise
            print(f"[ports] {name}: {exc}; retrying", file=sys.stderr)
            pause(15 * attempt)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)
    raise AssertionError("unreachable")


def build_port(args) -> dict:
    ports = load()
    errors = validate(ports)
    if errors:
        raise ValueError("\n".join(errors))
    if args.name not in ports:
        raise ValueError(f"unknown port {args.name}")
    port = ports[args.name]
    if not port["sha256"]:
        raise ValueError(f"{args.name} has no pinned archive hash")
    if not 1 <= args.jobs <= 64:
        raise ValueError("jobs must be between 1 and 64")
    system = port["build"]["system"]
    if system not in RECIPES:
        raise ValueError(f"build system {system} has no recipe yet")
    if system == "musl":
        return build_musl(port, args)
    return build_kconfig(port, args) if system == "kconfig" else build_configure(port, args)


def main(argv: list[str]) -> int:
    if argv and argv[0] == "build":
        parser = argparse.ArgumentParser(prog="ports.py build")
        parser.add_argument("--name", required=True)
        parser.add_argument("--arch", choices=sorted(PROFILES), required=True)
        parser.add_argument("--mode", choices=("debug", "release"), required=True)
        parser.add_argument("--archive", type=Path, required=True)
        parser.add_argument("--toolchain", type=Path, required=True)
        parser.add_argument("--out", type=Path, required=True)
        parser.add_argument("--musl-build", type=Path)
        parser.add_argument("--ppc-clang", type=Path)
        parser.add_argument("--softfp-build", type=Path)
        parser.add_argument("--softfp-manifest-sha256")
        parser.add_argument("--jobs", type=int, default=8)
        args = parser.parse_args(argv[1:])
        try:
            result = build_port(args)
        except (OSError, ValueError, subprocess.CalledProcessError) as exc:
            print(f"port build error: {exc}", file=sys.stderr)
            return 1
        print(json.dumps({"name": args.name, **{key: result.get(key) for key in ("architecture", "mode", "status")}}))
        return 0
    if argv and argv[0] == "fetch":
        parser = argparse.ArgumentParser(prog="ports.py fetch")
        parser.add_argument("--name", required=True)
        parser.add_argument("--dir", type=Path, required=True)
        args = parser.parse_args(argv[1:])
        ports = load()
        errors = validate(ports)
        try:
            if errors:
                raise ValueError("\n".join(errors))
            if args.name not in ports:
                raise ValueError(f"unknown port {args.name}")
            print(fetch(ports[args.name], args.dir.resolve()))
        except (OSError, ValueError) as exc:
            print(f"port fetch error: {exc}", file=sys.stderr)
            return 1
        return 0
    ports = load()
    if not argv or argv[0] == "validate":
        errors = validate(ports)
        for e in errors:
            print(e)
        print(f"{len(ports)} ports, {'ok' if not errors else f'{len(errors)} errors'}")
        return 1 if errors else 0
    if argv[0] == "order":
        errors = validate(ports)
        if errors:
            raise SystemExit("\n".join(errors))
        print(" ".join(order(ports, argv[1:] or sorted(ports))))
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
