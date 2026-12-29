#!/usr/bin/env python3
"""Build one static musl store package without running target code. See docs/STORE.md."""
from __future__ import annotations

import argparse
import json
import shlex
import shutil
import sys
import tarfile
from pathlib import Path

import build_neovim
import musl_cc
import okpkg
import package_seed
import ports
from build_musl_probe import admit_musl_build
from build_python import ARCH_CFLAGS, Log, new_directory
from kernel_sdk import ARCH_TRIPLES
from mips64_softfp import admit as admit_softfp
from musl_source import ppc_frontend
from static_elf import inspect_static_elf

ROOT = Path(__file__).resolve().parents[1]


def unpack(port: dict, archives: Path, out: Path) -> Path:
    archive = out / port["archive"]
    shutil.copyfile(archives / archive.name, archive)
    if port["name"] == "cacert":
        if ports.digest(archive) != port["sha256"]:
            raise ValueError("CA bundle checksum differs from the descriptor pin")
        return archive
    # SQLite uses a decimal release code in the tar directory.
    if port["name"] == "sqlite":
        version = archive.name.removesuffix(".tar.gz").removeprefix("sqlite-autoconf-")
        port = {**port, "name": "sqlite-autoconf", "version": version}
    if port["name"] == "lua51":
        port = {**port, "name": "lua"}
    top = ports.admit_archive(archive, port)
    ports.extract(archive, out / "source")
    return out / "source" / top


class Build:
    def __init__(self, out, profile, prefix, cc, log):
        self.out, self.profile, self.prefix, self.cc, self.log = out, profile, prefix, cc, log
        self.flags = ["-std=gnu11", "-O2", "-ffunction-sections", "-fdata-sections"]
        if profile["mode"] == "debug":
            self.flags.append("-g")
        if profile["arch"] in ARCH_CFLAGS:
            self.flags.append(ARCH_CFLAGS[profile["arch"]])
        self.elf = {}

    def shim(self, flags=()):
        path = self.out / "cc"
        path.write_text("#!/bin/sh\nexec " + shlex.join(map(str, [*self.cc, *flags])) + ' "$@"\n')
        path.chmod(0o755)
        return path

    def compile(self, source, flags):
        obj = self.out / (source.stem + ".o")
        if obj.exists():
            raise ValueError(f"duplicate object: {obj}")
        self.log.run([*self.cc, *self.flags, *flags, "-c", source, "-o", obj], self.out)
        return obj

    def library(self, name, objects):
        target = self.out / name
        self.log.run([self.prefix + "ar", "rcsD", target, *objects], self.out)
        return target

    def program(self, name, inputs):
        target = self.out / name
        self.log.run([*self.cc, "-static", "-Wl,--gc-sections", *inputs, "-o", target], self.out)
        return self.strip(name, target)

    def strip(self, name, target):
        self.log.run([self.prefix + "strip", target], self.out)
        musl_cc.mark_linux(target, self.profile)
        self.elf[name] = inspect_static_elf(target.read_bytes(), self.profile["arch"])
        return target


def sqlite(b: Build, source: Path):
    flags = ["-DSQLITE_OMIT_LOAD_EXTENSION", "-DSQLITE_THREADSAFE=1", "-D_GNU_SOURCE"]
    library = b.library("libsqlite3.a", [b.compile(source / "sqlite3.c", flags)])
    shell = b.program("sqlite3", [b.compile(source / "shell.c", flags), library])
    header = source / "sqlite3.h"
    notice = header.read_bytes().split(b"*/", 1)[0]
    if b"disclaims copyright" not in notice:
        raise ValueError("missing SQLite public domain notice")
    (b.out / "NOTICE").write_bytes(notice + b"*/\n")
    return {"bin/sqlite3": shell, "lib/libsqlite3.a": library, "include/sqlite3.h": header,
            "include/sqlite3ext.h": source / "sqlite3ext.h", "share/licenses/sqlite/NOTICE": b.out / "NOTICE"}


def lua(b: Build, source: Path):
    src = source / "src"
    # LUA_USE_LINUX would also enable dlopen.
    flags = ["-DLUA_USE_POSIX"]
    programs = ("lua", "luac")
    objects = [b.compile(path, flags) for path in sorted(src.glob("*.c")) if path.stem not in programs]
    library = b.library("liblua.a", objects)
    files = {"lib/liblua.a": library, "share/licenses/lua/readme.html": source / "doc/readme.html"}
    for name in programs:
        files[f"bin/{name}"] = b.program(name, [b.compile(src / f"{name}.c", flags), library])
    for header in ("lua.h", "luaconf.h", "lauxlib.h", "lualib.h", "lua.hpp"):
        files[f"include/{header}"] = src / header
    return files


TERMINALS = ("vt100", "xterm", "xterm-256color")
TERMINFO = "/var/pkg/store/nano/cur/files/share/terminfo"


def build_ncurses(b: Build, ncurses: Path, terminfo: str):
    host, target, info = (b.out / name for name in ("host", "target", "terminfo"))
    for directory in (host, target, info):
        directory.mkdir()
    options = ["--without-shared", "--without-debug", "--without-ada", "--without-cxx",
               "--without-cxx-binding", "--without-tests", "--without-manpages", "--enable-widec"]
    # Only the build machine runs tic. Both builds use the same terminal descriptions.
    b.log.run([ncurses / "configure", *options], host)
    b.log.run(["make", "-C", "include"], host)
    b.log.run(["make", "-C", "progs", "tic"], host)
    b.log.run([host / "progs/tic", "-o", info, "-e", ",".join(TERMINALS), ncurses / "misc/terminfo.src"], host)

    shim = b.shim()
    tools = ["env", f"CC={shim}", "BUILD_CC=gcc", f"AR={b.prefix}ar", f"RANLIB={b.prefix}ranlib",
             f"STRIP={b.prefix}strip", "CFLAGS=" + " ".join(b.flags), "PKG_CONFIG=false"]
    cross = ["--build=x86_64-pc-linux-gnu", f"--host={b.linux_target}", "--prefix=/usr"]
    b.log.run([*tools, ncurses / "configure", *cross, *options, "--with-build-cc=gcc", "--without-progs", "--without-dlsym",
               "--without-gpm", "--without-sysmouse", "--disable-home-terminfo",
               f"--with-default-terminfo-dir={terminfo}", f"--with-terminfo-dirs={terminfo}"], target)
    b.log.run(["make", "-C", "include"], target)
    b.log.run(["make", "-C", "ncurses"], target)
    library = target / "lib/libncursesw.a"
    if not library.is_file():
        raise ValueError("missing static ncursesw")
    files = {"share/licenses/ncurses/COPYING": ncurses / "COPYING"}
    for name in TERMINALS:
        entry = info / name[0] / name
        if entry.read_bytes()[:2] not in (b"\x1a\x01", b"\x1e\x02"):
            raise ValueError(f"invalid terminfo entry for {name}")
        files[f"share/terminfo/{name[0]}/{name}"] = entry
    return tools, cross, target, library, files


def nano(b: Build, source: Path, ncurses: Path):
    tools, cross, target, library, files = build_ncurses(b, ncurses, TERMINFO)
    b.log.run([*tools, f"CPPFLAGS=-I{target}/include", f"LDFLAGS=-static -L{target}/lib",
               "ac_cv_prog_NCURSESW_CONFIG=false", "ac_cv_prog_NCURSES_CONFIG=false",
               "./configure", *cross, "--disable-nls", "--disable-libmagic"], source)
    b.log.run(["make", f"CURSES_LIB={library}"], source)
    files.update({"bin/nano": b.strip("nano", source / "src/nano"), "share/licenses/nano/COPYING": source / "COPYING",
                  "share/licenses/nano/AUTHORS": source / "AUTHORS"})
    return files


TLS_DIR = ROOT / "ports/mbedtls"
NET = ROOT / "apps/net"
PROTO = ROOT / "lib/netproto"
FETCH = [ROOT / "apps/https-fetch/main.c", NET / "net.c",
         *(PROTO / "src" / name for name in ("text.c", "dns.c", "http.c"))]
TLS_INPUTS = [*FETCH, NET / "net.h", PROTO / "include/netproto/netproto.h", TLS_DIR / "store_config.h",
              TLS_DIR / "store_entropy.c", ROOT / "ports/cacert/NOTICE", ROOT / "LICENSE"]


def mbedtls(b: Build, source: Path, cacert: Path):
    flags = [f"-I{TLS_DIR}", '-DMBEDTLS_USER_CONFIG_FILE="store_config.h"']
    shim = b.shim(flags)
    lib = source / "library"
    b.log.run(["make", "static", f"CC={shim}", f"AR={b.prefix}ar", "ARFLAGS=rcsD",
               "CFLAGS=" + " ".join(b.flags)], lib)
    flags += [f"-I{source}/include", f"-I{NET}", f"-I{PROTO}/include"]
    entropy = b.compile(TLS_DIR / "store_entropy.c", flags)
    libraries = [lib / name for name in ("libmbedtls.a", "libmbedx509.a", "libmbedcrypto.a")]
    b.log.run([b.prefix + "ar", "rcsD", libraries[-1], entropy], lib)
    objects = [b.compile(path, flags) for path in FETCH]
    fetch = b.program("https-fetch", [*objects, *libraries])
    # Some PSA header names exceed the package format's component limit.
    headers = b.out / "headers.tar"
    with tarfile.open(headers, "w") as output:
        for path in [*sorted((source / "include").glob("*/*.h")), TLS_DIR / "store_config.h"]:
            name = path.name if path.parent == TLS_DIR else path.relative_to(source / "include").as_posix()
            info = tarfile.TarInfo(name)
            info.size = path.stat().st_size
            with path.open("rb") as stream:
                output.addfile(info, stream)
    files = {f"lib/{path.name}": path for path in libraries}
    files.update({"bin/https-fetch": fetch, "include/headers.tar": headers, "share/cacert.pem": cacert,
                  "share/licenses/cacert/NOTICE": ROOT / "ports/cacert/NOTICE",
                  "share/licenses/mbedtls/LICENSE": source / "LICENSE",
                  "share/licenses/https-fetch/LICENSE": ROOT / "LICENSE"})
    for directory in [source, *sorted((source / "3rdparty").glob("*"))]:
        for path in sorted(directory.glob("*")):
            if path.is_file() and path.name.startswith(("LICENSE", "NOTICE", "COPYING")):
                name = "mbedtls" if directory == source else directory.name
                files[f"share/licenses/{name}/{path.name}"] = path
    return files


RECIPES = {"neovim": (build_neovim.neovim, "Neovim editor with Lua and Tree-sitter"),
           "sqlite": (sqlite, "SQLite library and command line shell"),
           "lua": (lua, "Lua interpreter, bytecode compiler and library"),
           "nano": (nano, "GNU nano full-screen editor and terminal descriptions"),
           "mbedtls": (mbedtls, "Mbed TLS, CA certificates and HTTPS fetch client")}


def package(out: Path, port: dict, arch: str, files: dict) -> dict:
    tree = out / "tree"
    exports = sorted(name for name in files if name.startswith("bin/"))
    for name, source in files.items():
        target = tree / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
        target.chmod(0o755 if name in exports else 0o644)
    for directory in (tree, *(p for p in tree.rglob("*") if p.is_dir())):
        directory.chmod(0o755)
    name, version = port["name"], port["version"]
    blob = okpkg.pack(name, version, arch, "store", tree, exports, RECIPES[name][1])
    target = out / "packages" / okpkg.package_filename(name, version)
    target.parent.mkdir()
    target.write_bytes(blob)
    return {"file": target.relative_to(out).as_posix(), "bytes": len(blob), "sha256": ports.digest(target),
            "exports": exports}


def prepare(args):
    musl = args.musl_build.resolve()
    sysroot = admit_musl_build(musl, args.arch)
    tools = ports.fallback_toolchain(args.toolchain, args.arch)
    if sysroot["mode"] != args.mode or sysroot["tool_sha256"]["gcc"] != tools["tool_sha256"]["gcc"]:
        raise ValueError("musl mode or compiler mismatch")
    frontend = ppc_frontend(args.arch, args.ppc_clang, required=True)
    supplements = []
    if bool(args.softfp_build) != bool(args.softfp_manifest_sha256) or bool(args.softfp_build) != (args.arch == "mips64"):
        raise ValueError("supply the soft-fp build and manifest hash together for mips64 only")
    if args.softfp_build:
        runtime, _ = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch, args.mode,
                                  Path(tools["compiler"]))
        supplements.append(str(runtime))
    out = new_directory(args.out)
    profile = ports.driver_profile(args.arch, musl, sysroot, tools, frontend, supplements, out)
    driver = out / "driver.json"
    driver.write_text(json.dumps(profile, indent=2) + "\n")
    prefix = f"{tools['bindir']}/{tools['triple']}-"
    env = ports.clean_env()
    env.update(PATH="/usr/bin:/bin", HOME=str(out))
    log = Log(out / "build.log", [], env)
    b = Build(out, profile, prefix, [sys.executable, "-B", musl_cc.__file__, driver], log)
    b.linux_target = tools["linux_target"]
    return b, {"schema_version": 1, "architecture": args.arch, "mode": args.mode,
               "musl_manifest_sha256": ports.digest(musl / "manifest.json"), "toolchain": tools, "frontend": frontend,
               "softfp_manifest_sha256": args.softfp_manifest_sha256, "commands": log.commands, "elf": b.elf,
               "personality": {"elf_osabi": 3, "name": "linux"}, "qualification": "cross-build-only",
               "executed": False, "status": "build-failed"}


def build(args):
    descriptors = ports.load()
    port = descriptors[args.name]
    b, manifest = prepare(args)
    out, musl = b.out, args.musl_build.resolve()
    inputs = [ROOT / "tools" / name for name in ("build_store.py", "build_python.py", "okpkg.py", "static_elf.py")]
    if args.name == "mbedtls":
        inputs += TLS_INPUTS
    if args.name == "neovim":
        # Generators must not load host site modules or a user's init script.
        b.log.env.pop("LUA_INIT", None)
        b.log.env.update(LUA_PATH="", LUA_CPATH="")
        inputs += [*build_neovim.INPUTS, ROOT / "tools/package_seed.py"]
    names = ports.order(descriptors, [args.name])
    manifest.update(name=args.name + "-package", version=port["version"],
                    **ports.target_inputs(ports.source_hashes(inputs, names)),
                    archives={name: descriptors[name]["sha256"] for name in names})
    try:
        sources = {}
        for name in names:
            if name == "musl":
                continue
            archives = args.archives
            if args.name == "neovim" and name != "neovim" and not (archives / descriptors[name]["archive"]).exists():
                archives /= "nvim"
            sources[name] = unpack(descriptors[name], archives, out)
            for patch in descriptors[name]["build"].get("patches", []):
                b.log.run(["patch", "-p1", "--forward", "--batch", "--fuzz=0", "--no-backup-if-mismatch",
                         "-i", ports.PORTS / name / patch], sources[name])
        source = sources.pop(args.name)
        files = RECIPES[args.name][0](b, source, **sources)
        files["share/licenses/musl/COPYRIGHT"] = musl / "sysroot/usr/share/licenses/musl/COPYRIGHT"
        manifest["package"] = package(out, port, args.arch, files)
        if args.name == "neovim":
            package_path = out / manifest["package"]["file"]
            manifest["package"]["producer"] = package_seed.producer(package_path, b.profile, manifest["archives"],
                                                                     args.archives)
        manifest["status"] = "built-not-executed"
    except (OSError, ValueError, tarfile.TarError, SystemExit) as error:
        manifest["failure"] = str(error)
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def build_options(parser):
    parser.add_argument("--arch", choices=sorted(ARCH_TRIPLES), required=True)
    parser.add_argument("--mode", choices=("debug", "release"), required=True)
    for option in ("archives", "musl-build", "toolchain", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--ppc-clang", type=Path)
    parser.add_argument("--softfp-build", type=Path)
    parser.add_argument("--softfp-manifest-sha256")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--name", choices=sorted(RECIPES), required=True)
    build_options(parser)
    args = parser.parse_args()
    result = build(args)
    print(f"[{args.name}] {args.arch}/{args.mode} {result['package']['file']} {result['package']['bytes']} bytes")


if __name__ == "__main__":
    main()
