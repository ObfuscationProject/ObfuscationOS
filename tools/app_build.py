"""Build and inspect applications using only an admitted SDK and explicit cross tools."""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile

import app_sdk
import musl_cc
import okpkg
from static_elf import inspect_static_elf


def check(program: Path, arch: str, *, c_only: bool = False) -> dict:
    """Require a stripped executable, including a readable section name table."""
    data = program.read_bytes()
    result = inspect_static_elf(data, arch)
    endian = "<" if result["byte_order"] == "little" else ">"
    small = result["class"] == 32
    offset, = struct.unpack_from(endian + ("I" if small else "Q"), data, 32 if small else 40)
    size, count, strings = struct.unpack_from(endian + "HHH", data, 46 if small else 58)
    section = struct.Struct(endian + ("10I" if small else "IIQQQQIIQQ"))
    if (not offset or size != section.size or offset + count * size > len(data) or not 0 < strings < count):
        raise ValueError("invalid section table")
    _, kind, _, _, start, length, *_ = section.unpack_from(data, offset + strings * size)
    if kind != 3 or start + length > len(data):
        raise ValueError("invalid section name table")
    names = data[start:start + length]
    for index in range(count):
        name, kind, _, _, pos, length, *_ = section.unpack_from(data, offset + index * size)
        end = names.find(b"\0", name)
        if end < 0 or (kind != 8 and pos + length > len(data)):
            raise ValueError("invalid section bounds or name")
        label = names[name:end]
        if c_only and label == b".ctors" and length:
            raise ValueError("musl C startup does not run .ctors")
        if kind in (2, 6, 11) or label.startswith((b".debug", b".zdebug", b".stab", b".gnu_debug",
                                                 b".symtab", b".dynsym", b".dynamic", b".interp")):
            raise ValueError("application must be static and stripped")
    return {**result, "stripped": True, "arch": arch, "sha256": hashlib.sha256(data).hexdigest()}


def profile(root: Path, sdk: dict, tools: Path, clang: Path | None, work: Path, source_dirs=()) -> dict:
    """Only this local driver profile contains installation paths."""
    toolchain = sdk["toolchain"]
    triple = toolchain["triple"]
    prefix = str(tools / "bin" / triple) + "-"
    for tool in app_sdk.TOOLS:
        if app_sdk.digest(Path(prefix + tool)) != toolchain["sha256"][tool]:
            raise ValueError(f"cross tool SHA-256 mismatch: {tool}")

    def query(*args):
        return subprocess.check_output(args, text=True).strip()

    compiler = prefix + "gcc"
    if (query(compiler, "-dumpmachine") != triple or
            query(compiler, "-dumpfullversion") != toolchain["version"]):
        raise ValueError("compiler target or version mismatch")
    flags = sdk["driver"]
    builtin = Path(query(compiler, *flags["abi_flags"], "-print-file-name=include"))
    frontend = flags["frontend"]
    if frontend:
        if not clang or app_sdk.digest(clang) != frontend["sha256"]:
            raise ValueError("ppc requires the pinned Clang frontend")
        if (query(clang, *frontend["flags"], "-dumpmachine") != frontend["target"] or
                query(compiler, *flags["abi_flags"], "-print-multi-directory") != "nof"):
            raise ValueError("ppc Clang target or GCC soft-float multilib mismatch")
        resource = Path(query(clang, "-print-resource-dir")) / "include"
        frontend = {**frontend, "path": str(clang.resolve()), "include": str(resource)}
        if not resource.is_dir():
            raise ValueError("missing Clang builtin headers")
    elif clang:
        raise ValueError("only ppc uses Clang")
    if not builtin.is_absolute() or not builtin.is_dir():
        raise ValueError("missing GCC builtin headers")
    usr = root / app_sdk.USR
    roots = {root: "sdk", tools: "toolchain", Path.cwd(): "app", work: "build"}
    for index, path in enumerate(source_dirs):
        roots.setdefault(path, f"source{index}")
    maps = [f"-ffile-prefix-map={path}=/usr/src/{roots[path]}" for path in sorted(roots, key=lambda p: len(str(p)))]
    return {**flags, "schema_version": 1, "arch": sdk["arch"], "mode": sdk["mode"], "compiler": compiler,
            "prefix_maps": maps, "frontend": frontend, "compiler_include": str(builtin),
            "include": str(usr / "include"), "lib": str(usr / "lib"), "linker_script": str(root / "static-exec.ld"),
            "supplements": [str(usr / "lib" / name) for name in app_sdk.supplements(sdk["arch"])]}


def build(sdk: dict, driver: dict, sources: list[Path], gui: bool, work: Path, output: Path) -> None:
    lib = Path(driver["lib"])
    objects = []
    cxx = None
    for index, source in enumerate(sources):
        flags = ["-O2"] + (["-g"] if sdk["mode"] == "debug" else [])
        if source.suffix in (".cc", ".cpp", ".cxx"):
            cxx = sdk["cxx"]
            if not cxx:
                raise ValueError("this SDK has no hosted libstdc++")
            headers = Path(driver["include"]) / "c++" / cxx["version"]
            flags += ["-std=c++20", "-D_GNU_SOURCE", "-nostdinc++"]
            # The C++ wrappers use include_next to reach musl.
            flags = ["-isystem", str(headers), "-isystem", str(headers / cxx["host"]), *flags]
        elif source.suffix != ".c":
            raise ValueError(f"expected a C or C++ source file: {source}")
        elif gui:
            flags += ["-std=c11", "-D_POSIX_C_SOURCE=200809L"]
        obj = str(work / f"{index}.o")
        compile_driver = {**driver, "defines": [*driver["defines"], *flags]}
        subprocess.run(musl_cc.compile_command(compile_driver, ["-c", str(source), "-o", obj]), check=True)
        objects.append(obj)
    libraries = [*app_sdk.GUI_LIBS] if gui else []
    libraries.append("libimage.a")
    if cxx:
        objects.insert(0, str(lib / "crtbegin.o"))
        libraries += ["libstdc++.a", *cxx["runtimes"]]
    link = {**driver, "supplements": [*(str(lib / name) for name in libraries), *driver["supplements"]]}
    command = musl_cc.link_command(link, [*objects, "-o", str(output)])
    if cxx:
        command.insert(-1, str(lib / "crtend.o"))
    subprocess.run(command, check=True)
    subprocess.run([driver["compiler"].removesuffix("gcc") + "strip", output], check=True)
    musl_cc.mark_linux(output, driver)
    check(output, sdk["arch"], c_only=not cxx)
    output.chmod(0o755)


def run(root: Path, sdk: dict, args) -> None:
    for key in ("CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "LIBRARY_PATH",
                "GCC_EXEC_PREFIX", "COMPILER_PATH"):
        os.environ.pop(key, None)
    os.environ.update(LC_ALL="C", SOURCE_DATE_EPOCH="1708128000")
    out, tools = args.out.resolve(), args.toolchain.resolve()
    if out.is_relative_to(root):
        raise ValueError("keep application outputs outside the SDK")
    sources = [p.parent.resolve() / p.name if p.is_absolute() else p for p in getattr(args, "sources", [])]
    source_dirs = list(dict.fromkeys(p.parent.resolve() for p in sources))
    driver = profile(root, sdk, tools, args.ppc_clang, out, source_dirs)
    out.mkdir(parents=True, exist_ok=True)
    if args.command == "configure":
        (out / "driver.json").write_bytes(app_sdk.encoded(driver))
        return
    name, version = args.name, args.version
    okpkg.check_identity(name, version, sdk["arch"], "store")
    filename = okpkg.package_filename(name, version)
    repo, records = out / "repo", out / "records"
    repo.mkdir(exist_ok=True)
    records.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out) as temp:
        work = Path(temp)
        stage = work / "stage"
        (stage / "bin").mkdir(parents=True)
        (stage / "bin").chmod(0o755)
        build(sdk, driver, sources, args.gui, work, stage / "bin" / name)
        launcher = getattr(args, "launcher", None)
        if launcher is not None:
            if not args.gui or launcher.suffix != ".desktop" or not launcher.is_file() or launcher.stat().st_size > 4096:
                raise ValueError("expected a GUI launcher declaration of at most 4096 bytes")
            directory = stage / "share" / "applications"
            directory.mkdir(parents=True)
            directory.parent.chmod(0o755)
            directory.chmod(0o755)
            entry = directory / launcher.name
            entry.write_bytes(launcher.read_bytes())
            entry.chmod(0o644)
        blob = okpkg.pack(name, version, sdk["arch"], "store", stage, ["bin/" + name])
        okpkg.admit_bytes("package", blob)
        record = okpkg.producer_record(blob, [root, tools, Path.cwd(), out, *source_dirs])
        okpkg.check_producer(filename, blob, record)
        (out / "bin").mkdir(exist_ok=True)
        package = repo / filename
        (work / "record").write_bytes(app_sdk.encoded(record))
        (work / "package").write_bytes(blob)
        with okpkg.repository_lock(repo):
            if (repo / "INDEX").exists() or (repo / "INDEX.sig").exists():
                raise ValueError("cannot publish into an indexed repository")
            if package.exists():
                old = okpkg.parse(package.read_bytes())
                if (old["name"], old["version"], old["arch"], old["layout"]) != (name, version, sdk["arch"], "store"):
                    raise ValueError(f"package identity collision: {filename}")
            (stage / "bin" / name).replace(out / "bin" / name)
            (work / "record").replace(records / (filename + ".json"))
            (work / "package").replace(package)
    print(f"{filename} {record['sha256']}")
