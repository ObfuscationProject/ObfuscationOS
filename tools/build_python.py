#!/usr/bin/env python3
"""Build CPython as an installable package for one profile; never execute target code.

  build_python.py host    --archives DIR --out NEW_DIR [--jobs N]
  build_python.py package --arch ARCH --mode MODE --archives DIR --host-python DIR
                          --musl-build DIR --toolchain DIR [--ppc-clang FILE]
                          [--softfp-build DIR --softfp-manifest-sha256 HEX] --out NEW_DIR [--jobs N]

`host` builds the same Python for the build machine. Cross-building CPython
needs an interpreter of its own version: it runs the generators and compiles
the library to byte code. One host build serves all ten profiles.

`package` builds zlib and CPython through tools/musl_cc.py into one static
program for the Linux personality, with every extension module built in, since
the system has no loader for shared objects. The output holds
packages/python-<version>.okpkg, which contains

  bin/python3                    the interpreter, stripped (python is a link to it)
  lib/python315.zip              the library: sources and unchecked byte code
  lib/python3.15/lib-dynload     empty; Python looks for it to find its prefix
  share/licenses/python/         licences of Python, its bundled parts and zlib

and manifest.json (inputs, commands, ELF identity, configured modules, hashes).
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import okpkg  # noqa: E402
import package_seed  # noqa: E402
import ports  # noqa: E402

SCHEMA = 1
RUNTIME = ROOT / "ports/python/runtime.c"
# Profiles whose compiler needs functions of RUNTIME, and options for one of its bugs.
RUNTIME_ARCHES = ("mips", "mips64", "ppc", "rv32")
ARCH_CFLAGS = {
    # binutils 2.42 leaves a foreign thread variable untyped after an explicit
    # %le_hi20_r relocation, and ld then refuses the variable's definition.
    "loongarch64": "-mno-explicit-relocs",
}
# Written into every ZIP member: the package must not depend on the build time.
ZIP_TIME = (2024, 2, 17, 0, 0, 0)
# Extension modules whose libraries the system does not have. Their Python
# wrappers stay out of the package too (LIBRARY_LEFT_OUT).
MISSING_MODULES = ("_ctypes", "_ssl", "_hashlib", "_tkinter", "readline", "_curses", "_curses_panel", "_dbm", "_gdbm",
                   "_sqlite3", "_bz2", "_lzma", "_zstd", "_uuid", "_decimal")
CONFIGURE = ["--prefix=/usr", "--disable-shared", "--without-ensurepip", "--disable-test-modules",
             "--with-pkg-config=no", "--disable-ipv6", *(f"py_cv_module_{name}=n/a" for name in MISSING_MODULES)]
# Answers configure can only find by running a target program.
CONFIGURE_CACHE = {
    "ac_cv_file__dev_ptmx": "yes",
    "ac_cv_file__dev_ptc": "no",
    "ac_cv_buggy_getaddrinfo": "no",
    # musl reports the touched part of the main stack only; RLIMIT_STACK is right.
    "ac_cv_unreliable_pthread_getattr_np": "yes",
}
LIBRARY_LEFT_OUT = ("test", "idlelib", "tkinter", "turtledemo", "turtle.py", "ensurepip", "venv", "lib-dynload",
                    "pydoc_data", "__phello__", "__hello__.py", "ctypes", "curses", "sqlite3", "dbm", "site-packages",
                    "profiling/sampling")


def digest(path: Path) -> str:
    return ports.digest(path)


def build_inputs() -> dict:
    files = [Path(__file__).resolve(), ROOT / "tools/okpkg.py", ROOT / "tools/package_seed.py", ROOT / "tools/static_elf.py", RUNTIME]
    return ports.target_inputs(ports.source_hashes(files, ["python", "zlib"]))


def unpack(name: str, archives: Path, work: Path) -> Path:
    """Admit a pinned archive and extract it below `work`; returns the source tree."""
    port = ports.load()[name]
    archive = archives / port["archive"]
    # Python's archive writes its name with a capital letter.
    top = ports.admit_archive(archive, {**port, "name": port["archive"].split("-")[0]})
    ports.extract(archive, work)
    return work / top


class Log:
    """Runs the build's commands with their output in one file and in the manifest."""

    def __init__(self, path: Path, commands: list, env: dict):
        self.path, self.commands, self.env = path, commands, env

    def run(self, command: list, cwd: Path) -> None:
        command = [str(part) for part in command]
        self.commands.append(command)
        with self.path.open("a") as stream:
            stream.write("$ " + " ".join(command) + "\n")
            stream.flush()
            if subprocess.run(command, cwd=cwd, env=self.env, stdin=subprocess.DEVNULL, stdout=stream,
                              stderr=subprocess.STDOUT).returncode:
                raise ValueError(f"{Path(command[0]).name} failed; see {self.path}")


def new_directory(path: Path) -> Path:
    from musl_source import validate_build_path
    out = path.resolve()
    if out.exists() or out.is_symlink():
        raise ValueError(f"output already exists; choose a new --out directory: {out}")
    validate_build_path(out)
    out.mkdir(parents=True)
    return out


def environment() -> dict:
    env = ports.clean_env()
    env["PATH"] = "/usr/bin:/bin"
    return env


def build_host(args) -> Path:
    out = new_directory(args.out)
    port = ports.load()["python"]
    commands: list[list[str]] = []
    log = Log(out / "build.log", commands, environment())
    source = unpack("python", args.archives, out / "source")
    build = out / "build"
    build.mkdir()
    log.run([source / "configure", "--without-ensurepip", "--disable-test-modules", "--with-pkg-config=no"], build)
    log.run(["make", f"-j{args.jobs}", "python", "sharedmods"], build)
    program = build / "python"
    version = subprocess.check_output([str(program), "-I", "-c", "import platform; print(platform.python_version())"],
                                      text=True, env=environment()).strip()
    if version != port["version"]:
        raise ValueError(f"host Python reports {version}, not {port['version']}")
    (out / "manifest.json").write_text(json.dumps({
        "schema_version": SCHEMA, "name": "python-host", "version": version, "archive_sha256": port["sha256"],
        "program_sha256": digest(program), "commands": commands}, indent=2) + "\n")
    return program


def admit_host(directory: Path) -> Path:
    directory = directory.resolve()
    manifest = json.loads((directory / "manifest.json").read_text())
    program = directory / "build/python"
    if manifest.get("name") != "python-host" or manifest.get("archive_sha256") != ports.load()["python"]["sha256"] or \
            manifest.get("program_sha256") != digest(program):
        raise ValueError("not a host Python of the pinned version")
    return program


def write_library(source: Path, build: Path, compiled: Path, target: Path, host: Path, log: Log, hidden: dict) -> int:
    """The library as one ZIP. Every module is there as source, for tracebacks
    and `inspect`, and as byte code, which zipimport takes first; the code is
    marked unchecked, so no time stamp of the archive matters."""
    shutil.copytree(source / "Lib", compiled, ignore=lambda directory, names: [
        name for name in names
        if name == "__pycache__" or (Path(directory) / name).relative_to(source / "Lib").as_posix() in LIBRARY_LEFT_OUT])
    for data in sorted((build / (build / "pybuilddir.txt").read_text()).glob("_sysconfig*")):
        text = data.read_text()
        for path, name in hidden.items():
            text = text.replace(path, name)
        (compiled / data.name).write_text(text)
    log.run([host, "-I", "-m", "compileall", "-q", "-b", "--invalidation-mode", "unchecked-hash", "-s", compiled,
             "-p", "/lib/python315.zip", compiled], build)
    count = 0
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for path in sorted(p for p in compiled.rglob("*") if p.is_file()):
            info = zipfile.ZipInfo(path.relative_to(compiled).as_posix(), ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            archive.writestr(info, path.read_bytes(), compresslevel=9)
            count += path.suffix == ".pyc"
    return count


def package_tree(tree: Path, program: Path, library: Path, licences: dict[str, Path], short: str) -> list[str]:
    for directory in ("bin", f"lib/python{short}/lib-dynload", "share/licenses/python"):
        (tree / directory).mkdir(parents=True)
    for path in (tree, *(p for p in tree.rglob("*") if p.is_dir())):
        path.chmod(0o755)
    files = {f"lib/python{short.replace('.', '')}.zip": library,
             **{f"share/licenses/python/{name}": path for name, path in licences.items()}}
    for name, path in files.items():
        shutil.copyfile(path, tree / name)
        (tree / name).chmod(0o644)
    shutil.copyfile(program, tree / "bin/python3")
    (tree / "bin/python3").chmod(0o755)
    (tree / "bin/python").symlink_to("python3")
    return ["bin/python", "bin/python3"]


def build_package(args) -> dict:
    from build_musl_probe import admit_musl_build
    from mips64_softfp import admit as admit_softfp
    from musl_source import ppc_frontend
    from static_elf import inspect_static_elf
    import musl_cc
    port = ports.load()["python"]
    short = port["version"].rsplit(".", 1)[0]
    host = admit_host(args.host_python)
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
    if (args.arch == "mips64") != bool(args.softfp_build):
        raise ValueError("MIPS64 needs --softfp-build; other profiles refuse it")
    supplements, softfp = [], None
    if args.softfp_build:
        archive, runtime = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch, args.mode,
                                        Path(toolchain["compiler"]))
        supplements = [str(archive)]
        softfp = {"manifest_sha256": args.softfp_manifest_sha256, "archive_sha256": digest(archive),
                  "profile": runtime["profile"]}
    out = new_directory(args.out)
    profile = ports.driver_profile(args.arch, musl, musl_manifest, toolchain, frontend, supplements, out)
    commands: list[list[str]] = []
    log = Log(out / "build.log", commands, environment())
    manifest = {"schema_version": SCHEMA, "name": "python-package", "version": port["version"],
                "architecture": args.arch, "mode": args.mode, **build_inputs(),
                "archives": {name: ports.load()[name]["sha256"] for name in ("python", "zlib")},
                "musl_manifest_sha256": digest(musl / "manifest.json"), "toolchain": toolchain, "frontend": frontend,
                "compiler_runtime_supplement": softfp, "configure": CONFIGURE, "configure_cache": CONFIGURE_CACHE,
                "missing_modules": list(MISSING_MODULES), "arch_cflags": ARCH_CFLAGS.get(args.arch),
                "personality": {"elf_osabi": 3, "name": "linux"}, "qualification": "cross-build-only",
                "commands": commands, "status": "building", "executed": False}
    try:
        driver = out / "driver"
        driver.mkdir()
        (driver / "profile.json").write_text(json.dumps(profile, indent=2) + "\n")
        shim = driver / "cc"
        shim.write_text(f'#!/bin/sh\nexec {sys.executable} -B {musl_cc.__file__} {driver / "profile.json"} "$@"\n')
        shim.chmod(0o755)
        prefix = f"{toolchain['bindir']}/{toolchain['triple']}-"
        flags = " ".join(filter(None, ["-g" if args.mode == "debug" else "", "-O2", ARCH_CFLAGS.get(args.arch)]))
        zlib = unpack("zlib", args.archives, out / "source")
        log.run(["env", f"CC={shim}", f"AR={prefix}ar", f"RANLIB={prefix}ranlib", f"CFLAGS={flags}",
                 "./configure", "--static"], zlib)
        log.run(["make", f"-j{args.jobs}", "libz.a"], zlib)
        source = unpack("python", args.archives, out / "source")
        build = out / "build"
        build.mkdir()
        runtime_objects = []
        if args.arch in RUNTIME_ARCHES:
            runtime_objects = [out / "runtime.o"]
            log.run([shim, "-O2", "-Wall", "-Wextra", "-Werror", "-c", RUNTIME, "-o", runtime_objects[0]], out)
        variables = {"CC": shim, "AR": f"{prefix}ar", "RANLIB": f"{prefix}ranlib", "READELF": f"{prefix}readelf",
                     "STRIP": f"{prefix}strip", "CFLAGS": flags, "LDFLAGS": "-static", "LINKFORSHARED": " ",
                     "MODULE_BUILDTYPE": "static", "ZLIB_CFLAGS": f"-I{zlib}", "ZLIB_LIBS": f"-L{zlib} -lz",
                     "LIBS": " ".join(map(str, runtime_objects)), **CONFIGURE_CACHE}
        log.run(["env", *(f"{key}={value}" for key, value in variables.items()), source / "configure",
                 f"--host={toolchain['linux_target']}", "--build=x86_64-pc-linux-gnu", f"--with-build-python={host}",
                 *CONFIGURE], build)
        log.run(["make", f"-j{args.jobs}", "python", "pybuilddir.txt"], build)
        program = out / "python3"
        log.run([f"{prefix}strip", "-o", program, build / "python"], out)
        musl_cc.mark_linux(program, profile)
        manifest["elf"] = inspect_static_elf(program.read_bytes(), args.arch)
        library = out / f"python{short.replace('.', '')}.zip"
        hidden = {str(out): "/usr/src/python", str(musl): "/usr/src/musl", str(host.parent): "/usr/src/python-host",
                  str(Path(toolchain["bindir"]).parent): "/usr/src/toolchain", str(ROOT): "/usr/src/os",
                  sys.executable: "/usr/bin/python3"}
        manifest["modules"] = write_library(source, build, out / "library", library, host, log, hidden)
        exports = package_tree(out / "tree", program, library, {
            "LICENSE": source / "LICENSE", "THIRD-PARTY.rst": source / "Doc/license.rst", "ZLIB": zlib / "LICENSE"}, short)
        blob = okpkg.pack("python", port["version"], args.arch, "store", out / "tree", exports,
                          f"Python {short} interpreter and library")
        package = out / "packages" / okpkg.package_filename("python", port["version"])
        package.parent.mkdir()
        package.write_bytes(blob)
        archives = {**manifest["archives"], "musl": musl_manifest["archive_sha256"]}
        manifest["package"] = {"file": package.relative_to(out).as_posix(), "bytes": len(blob), "sha256": digest(package),
                               "exports": exports,
                               "producer": package_seed.producer(package, profile, archives, args.host_python, args.archives)}
        manifest["status"] = "built-not-executed"
    except (ValueError, OSError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        manifest["status"], manifest["failure"] = "build-failed", str(exc)
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def main() -> int:
    from kernel_sdk import ARCH_TRIPLES
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    host = commands.add_parser("host")
    package = commands.add_parser("package")
    for command in (host, package):
        command.add_argument("--archives", type=Path, required=True)
        command.add_argument("--out", type=Path, required=True)
        command.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    package.add_argument("--arch", choices=sorted(ARCH_TRIPLES), required=True)
    package.add_argument("--mode", choices=("debug", "release"), required=True)
    package.add_argument("--host-python", type=Path, required=True)
    package.add_argument("--musl-build", type=Path, required=True)
    package.add_argument("--toolchain", type=Path, required=True)
    package.add_argument("--ppc-clang", type=Path)
    package.add_argument("--softfp-build", type=Path)
    package.add_argument("--softfp-manifest-sha256")
    args = parser.parse_args()
    if args.command == "host":
        print(f"[python] host interpreter {build_host(args)}")
        return 0
    manifest = build_package(args)
    print(f"[python] {args.arch}/{args.mode}: {manifest['package']['file']}, {manifest['package']['bytes']} bytes, "
          f"{manifest['modules']} modules")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
