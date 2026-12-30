#!/usr/bin/env python3
"""Build static musl store packages without running target code. See docs/STORE.md."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
import shlex
import shutil
import sys
import tarfile
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

import build_neovim
import musl_cc
import oap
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
    if "source_version" in port["build"]:
        port = {**port, "version": port["build"]["source_version"]}
    top = ports.admit_archive(archive, port)
    ports.extract(archive, out / "source")
    return out / "source" / top


POPCOUNT = ROOT / "tools/desktop/runtime/popcount.c"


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
        self.strip_library(target)
        return target

    def strip_library(self, target):
        # An installed library is package payload; debug information alone can pass its limit.
        self.log.run([self.prefix + "strip", "--strip-debug", "--enable-deterministic-archives", target], self.out)

    def program(self, name, inputs):
        target = self.out / name
        self.log.run([*self.cc, "-static", "-Wl,--gc-sections", *inputs, "-o", target], self.out)
        return self.strip(name, target)

    def strip(self, name, target):
        self.log.run([self.prefix + "strip", target], self.out)
        musl_cc.mark_linux(target, self.profile)
        self.elf[name] = inspect_static_elf(target.read_bytes(), self.profile["arch"])
        return target


def sqlite_notice(header: bytes) -> bytes:
    notice, end, _ = header.partition(b"*/")
    if not end or b"disclaims copyright" not in notice:
        raise ValueError("missing SQLite public domain notice")
    return notice + end + b"\n"


def sqlite(b: Build, source: Path):
    flags = ["-DSQLITE_OMIT_LOAD_EXTENSION", "-DSQLITE_THREADSAFE=1", "-D_GNU_SOURCE"]
    library = b.library("libsqlite3.a", [b.compile(source / "sqlite3.c", flags)])
    shell = b.program("sqlite3", [b.compile(source / "shell.c", flags), library])
    # Keep the URI examples in the installed header clear of host home paths.
    header = b.out / "sqlite3.h"
    header.write_bytes((source / header.name).read_bytes().replace(b"/home/fred/data.db", b"/var/db/data.db"))
    return {"bin/sqlite3": shell, "lib/libsqlite3.a": library, "include/sqlite3.h": header,
            "include/sqlite3ext.h": source / "sqlite3ext.h"}


def lua(b: Build, source: Path):
    src = source / "src"
    # LUA_USE_LINUX would also enable dlopen.
    flags = ["-DLUA_USE_POSIX"]
    programs = ("lua", "luac")
    objects = [b.compile(path, flags) for path in sorted(src.glob("*.c")) if path.stem not in programs]
    library = b.library("liblua.a", objects)
    files = {"lib/liblua.a": library}
    for name in programs:
        files[f"bin/{name}"] = b.program(name, [b.compile(src / f"{name}.c", flags), library])
    for header in ("lua.h", "luaconf.h", "lauxlib.h", "lualib.h", "lua.hpp"):
        files[f"include/{header}"] = src / header
    return files


WLTERM = ROOT / "apps/gui/terminal/wlterm.terminfo"
TERMINALS = ("vt100", "xterm", "xterm-256color", "wlterm-256color")
TERMINFO = "/var/pkg/store/nano/cur/files/share/terminfo"


def build_ncurses(b: Build, ncurses: Path, terminfo: str, terminals=TERMINALS):
    host, target, info = (b.out / name for name in ("host", "target", "terminfo"))
    for directory in (host, target, info):
        directory.mkdir()
    options = ["--without-shared", "--without-debug", "--without-ada", "--without-cxx",
               "--without-cxx-binding", "--without-tests", "--without-manpages", "--enable-widec"]
    # Only the build machine runs tic. Both builds use the same terminal descriptions.
    b.log.run([ncurses / "configure", *options], host)
    b.log.run(["make", "-C", "include"], host)
    b.log.run(["make", "-C", "progs", "tic"], host)
    standard = [name for name in terminals if name != "wlterm-256color"]
    b.log.run([host / "progs/tic", "-o", info, "-e", ",".join(standard), ncurses / "misc/terminfo.src"], host)
    if "wlterm-256color" in terminals:
        b.log.run([host / "progs/tic", "-x", "-o", info, WLTERM], host)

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
    for name in terminals:
        entry = info / name[0] / name
        if entry.read_bytes()[:2] not in (b"\x1a\x01", b"\x1e\x02"):
            raise ValueError(f"invalid terminfo entry for {name}")
        files[f"share/terminfo/{name[0]}/{name}"] = entry
    return tools, cross, target, library, files


def nano(b: Build, source: Path, ncurses: Path):
    tools, cross, target, library, files = build_ncurses(b, ncurses, TERMINFO)
    # Extraction order must not trigger regeneration of the release makefiles.
    b.log.run([*tools, f"CPPFLAGS=-I{target}/include", f"LDFLAGS=-static -L{target}/lib",
               "ac_cv_prog_NCURSESW_CONFIG=false", "ac_cv_prog_NCURSES_CONFIG=false",
               "./configure", *cross, "--disable-maintainer-mode", "--disable-nls", "--disable-libmagic"], source)
    b.log.run(["make", "-C", "lib"], source)
    # Use terminfo on every console. The guest does not supply Linux VT ioctls.
    b.log.run(["make", "-C", "src", f"CPPFLAGS=-I{target}/include -U__linux__", f"LIBS={library}"], source)
    files["bin/nano"] = b.strip("nano", source / "src/nano")
    return files


TLS_DIR = ROOT / "ports/mbedtls"
NET = ROOT / "apps/net"
PROTO = ROOT / "lib/netproto"
FETCH = [ROOT / "apps/https-fetch/main.c", NET / "net.c",
         *(PROTO / "src" / name for name in ("text.c", "dns.c", "http.c"))]
TLS_INPUTS = [*FETCH, NET / "net.h", PROTO / "include/netproto/netproto.h", TLS_DIR / "store_config.h",
              TLS_DIR / "store_entropy.c", ROOT / "ports/cacert/NOTICE", ROOT / "LICENSE"]


def tls_libraries(b: Build, source: Path, flags):
    shim = b.shim(flags)
    lib = source / "library"
    b.log.run(["make", "static", f"CC={shim}", f"AR={b.prefix}ar", "ARFLAGS=rcsD",
               "CFLAGS=" + " ".join(b.flags)], lib)
    return [lib / name for name in ("libmbedtls.a", "libmbedx509.a", "libmbedcrypto.a")]


def mbedtls(b: Build, source: Path, cacert: Path):
    flags = [f"-I{TLS_DIR}", '-DMBEDTLS_USER_CONFIG_FILE="store_config.h"']
    libraries = tls_libraries(b, source, flags)
    flags += [f"-I{source}/include", f"-I{NET}", f"-I{PROTO}/include"]
    entropy = b.compile(TLS_DIR / "store_entropy.c", flags)
    b.log.run([b.prefix + "ar", "rcsD", libraries[-1], entropy], source / "library")
    for library in libraries:
        b.strip_library(library)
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
    files.update({"bin/https-fetch": fetch, "include/headers.tar": headers, "share/cacert.pem": cacert})
    for directory in [source, *sorted((source / "3rdparty").glob("*"))]:
        for path in sorted(directory.glob("*")):
            if path.is_file() and path.name.startswith(("LICENSE", "NOTICE", "COPYING")):
                name = "mbedtls" if directory == source else directory.name
                files[f"share/licenses/{name}/{path.name}"] = path
    return files


def prefix(name):
    return f"/var/pkg/store/{name}/cur/files"


def configure(b, source, *options, cppflags="", ldflags="", variables=(), flags=()):
    # Extraction order must not make Automake regenerate the release files.
    epoch = int(b.log.env["SOURCE_DATE_EPOCH"])
    for path in source.rglob("*"):
        if path.is_file():
            os.utime(path, (epoch, epoch))
    # The libevent and tmux config.sub releases predate LoongArch.
    if b.profile["arch"] == "loongarch64" and source.name.startswith(("tmux-", "libevent-")):
        variables = (*variables, "ac_cv_host=loongarch64-unknown-linux-musl")
    tools = ["env", f"CC={b.shim(flags)}", f"AR={b.prefix}ar", f"RANLIB={b.prefix}ranlib",
             f"NM={b.prefix}nm", f"STRIP={b.prefix}strip", "PKG_CONFIG=false", "CFLAGS=" + " ".join(b.flags),
             f"CPPFLAGS={cppflags}", f"LDFLAGS=-static -Wl,--gc-sections {ldflags}", *variables]
    b.log.run([*tools, "./configure", "--build=x86_64-pc-linux-gnu", f"--host={b.linux_target}",
               "--prefix=/usr", *options], source)


def http_client(b, name, source, mbedtls, cacert, zlib):
    flags = [f"-I{ROOT}/ports/curl", '-DMBEDTLS_USER_CONFIG_FILE="tls.h"']
    libraries = tls_libraries(b, mbedtls, flags)
    b.log.run(["env", f"CC={b.shim()}", f"AR={b.prefix}ar", f"RANLIB={b.prefix}ranlib",
               "CFLAGS=" + " ".join(b.flags), "./configure", "--static"], zlib)
    b.log.run(["make", "libz.a"], zlib)
    root = prefix(name)
    configure(b, source, "--disable-shared", "--enable-static", "--with-mbedtls", "--with-zlib",
              "--without-libpsl", "--without-libidn2", "--without-libssh2", "--without-nghttp2",
              "--without-brotli", "--without-zstd", "--disable-ldap", "--disable-ldaps", "--disable-docs",
              "--disable-manual", "--disable-threaded-resolver", "--without-ca-path",
              f"--with-ca-bundle={root}/share/cacert.pem",
              cppflags=f"-I{mbedtls}/include -I{zlib}", ldflags=f"-L{mbedtls}/library -L{zlib}", flags=flags)
    b.log.run(["make", "-C", "lib", "libcurl.la"], source)
    return [source / "lib/.libs/libcurl.a", *libraries, zlib / "libz.a"], {"share/cacert.pem": cacert}


def curl(b, source, mbedtls, cacert, zlib):
    _, files = http_client(b, "curl", source, mbedtls, cacert, zlib)
    b.log.run(["make", "-C", "src", "curl"], source)
    files["bin/curl"] = b.strip("curl", source / "src/curl")
    return files


def git(b, source, curl, mbedtls, cacert, zlib):
    libs, files = http_client(b, "git", curl, mbedtls, cacert, zlib)
    root = prefix("git")
    b.log.run(["make", "git", "git-remote-http", f"prefix={root}", f"gitexecdir={root}/libexec",
               f"CC={b.shim()}", f"AR={b.prefix}ar", "CFLAGS=" + " ".join(b.flags),
               f"CPPFLAGS=-I{zlib}", f"LDFLAGS=-static -Wl,--gc-sections -L{zlib}",
               "CURL_CONFIG=false", f"CURL_CFLAGS=-I{curl}/include", "CURL_LDFLAGS=" + " ".join(map(str, libs)),
               "NO_REGEX=1", "NO_OPENSSL=1", "NO_EXPAT=1", "NO_GETTEXT=1", "NO_PERL=1", "NO_PYTHON=1", "NO_TCLTK=1",
               "NO_STRLCPY=", "HAVE_SYNC_FILE_RANGE=", "uname_S=Linux", "uname_R=musl",
               "HOST_CPU=" + b.linux_target.split("-")[0]], source)
    files["bin/git"] = b.strip("git", source / "git")
    files["libexec/git-remote-http"] = b.strip("git-remote-http", source / "git-remote-http")
    files["libexec/git-remote-https"] = "git-remote-http"
    for helper in ("upload-pack", "receive-pack", "upload-archive"):
        files["libexec/git-" + helper] = "../bin/git"
    files["share/git-core/templates/description"] = source / "templates/description"
    return files


HTTP_NOTICES = {"curl/COPYING": "COPYING", "mbedtls/LICENSE": "LICENSE", "zlib/LICENSE": "LICENSE",
                "cacert/NOTICE": ROOT / "ports/cacert/NOTICE"}
HTTP_INPUTS = (ROOT / "ports/curl/tls.h", ROOT / "ports/cacert/NOTICE")


def terminal(b, source, ncurses, libevent=None):
    name = source.name.split("-")[0]
    _, _, target, _, files = build_ncurses(b, ncurses, prefix(name) + "/share/terminfo",
                                            TERMINALS + ("screen", "screen-256color", "tmux", "tmux-256color"))
    includes, links = f"-I{target}/include", f"-L{target}/lib"
    if name in ("htop", "tmux"):
        (target / "include/ncurses.h").symlink_to("curses.h")
    if name == "tmux":
        configure(b, libevent, "--disable-shared", "--disable-openssl", "--disable-samples",
                  "--disable-libevent-regress", "--disable-gcc-warnings")
        b.log.run(["make", "include/event2/event-config.h"], libevent)
        b.log.run(["make", "libevent_core.la"], libevent)
        configure(b, source, "--enable-static", "--disable-utf8proc", "--disable-systemd",
                  cppflags=includes, ldflags=links,
                  variables=(f"LIBEVENT_CORE_CFLAGS=-I{libevent}/include",
                             f"LIBEVENT_CORE_LIBS={libevent}/.libs/libevent_core.a",
                             f"LIBNCURSESW_CFLAGS={includes}", "LIBNCURSESW_LIBS=-lncursesw"))
    elif name == "htop":
        includes += f" -I{HTOP_INCLUDE}"
        # procfs has process records but no /proc/PID/task/PID/stat.
        files["etc/htoprc"] = HTOP_INCLUDE.parent / "htoprc"
        configure(b, source, "--enable-static", "--disable-sensors", "--disable-capabilities",
                  "--disable-delayacct", "--disable-hwloc", "--with-proc=/proc",
                  f"--sysconfdir={prefix(name)}/etc", cppflags=includes, ldflags=links,
                  variables=(f"CURSES_CFLAGS={includes}", "CURSES_LIBS=-lncursesw"))
    else:
        configure(b, source, cppflags=includes, ldflags=links)
    # The freestanding GCC linker has no -rdynamic.
    options = ["AM_LDFLAGS="] if name == "htop" else []
    b.log.run(["make", *options, name], source)
    files[f"bin/{name}"] = b.strip(name, source / name)
    return files


def gnu_make(b, source):
    configure(b, source, "--disable-nls", "--disable-load", "--without-guile", "--disable-posix-spawn")
    b.log.run(["make", "-C", "lib"], source)
    b.log.run(["make", "make"], source)
    return {"bin/make": b.strip("make", source / "make")}


def tree(b, source):
    b.log.run(["make", f"CC={b.shim()}", "CFLAGS=" + " ".join(b.flags),
               "LDFLAGS=-static -Wl,--gc-sections"], source)
    return {"bin/tree": b.strip("tree", source / "tree")}


HTOP_INCLUDE = ROOT / "ports/htop/include"
CURSES_NOTICE = {"ncurses/COPYING": "COPYING"}


TCC_PORT = ROOT / "ports/tcc"
TCC_MUSL = ("crt1.o", "crti.o", "crtn.o", "libc.a", "libm.a", "libpthread.a", "librt.a", "libdl.a")
TCC_RUNTIME = {
    "i386": ("libtcc1.c", "alloca86.S", "alloca86-bt.S"),
    "x86_64": ("libtcc1.c", "alloca86_64.S", "alloca86_64-bt.S", "va_list.c"),
    "arm32": ("libtcc1.c", "armeabi.c", "alloca-arm.S", "armflush.c"),
    "aarch64": ("lib-arm64.c",),
}


def tcc(b, source):
    arch = b.profile["arch"]
    root = prefix("tcc")
    required = {"include/stdio.h", *("lib/" + name for name in TCC_MUSL)}
    if any("sysroot/usr/" + name not in b.musl_files for name in required):
        raise ValueError("TinyCC needs the complete static musl development files")
    # Use {B} throughout so one -B relocates both the compiler and musl.
    config = {"TCC_VERSION": (source / "VERSION").read_text().strip(), "CONFIG_TCCDIR": root + "/lib",
              "CONFIG_TCC_SYSINCLUDEPATHS": "{B}/include:{B}/../include",
              "CONFIG_TCC_LIBPATHS": "{B}", "CONFIG_TCC_CRTPREFIX": "{B}"}
    (source / "config.h").write_text("".join(f'#define {key} "{value}"\n' for key, value in config.items()))
    flags = ["-DONE_SOURCE=1", "-DTCC_MUSL", f"-I{TCC_PORT}", "-DSTORE_BASE=" + b.profile["user_base"]]
    if arch == "arm32":
        # Auto-detection in 0.9.27 assumes the hard-float calling convention.
        flags.extend(("-DTCC_TARGET_ARM", "-DTCC_ARM_EABI", "-DTCC_ARM_VFP"))
    files = {"bin/tcc": b.program("tcc", [b.compile(source / "tcc.c", flags)])}
    if arch == "arm32":
        runtime = b.compiler_runtime
        if not runtime or ports.digest(Path(runtime["path"])) != runtime["sha256"]:
            raise ValueError("arm32 musl compiler runtime mismatch")
        files["lib/libgcc.a"] = b.out / "libgcc.a"
        b.log.run([b.prefix + "strip", "-g", "-x", "-D", "-o", files["lib/libgcc.a"], runtime["path"]], b.out)
    runtime = [b.compile(source / "lib" / name, []) for name in TCC_RUNTIME[arch]]
    files["lib/libtcc1.a"] = b.library("libtcc1.a", runtime)
    for path in sorted((source / "include").glob("*.h")):
        files["lib/include/" + path.name] = path
    for name in b.musl_files:
        if name.startswith("sysroot/usr/include/"):
            member = name.removeprefix("sysroot/usr/include/")
            files["include/" + member] = Path(b.profile["include"]) / member
    for name in TCC_MUSL:
        files["lib/" + name] = Path(b.profile["lib"]) / name
    return files


@dataclass(frozen=True)
class Recipe:
    build: Callable
    summary: str
    # Paths under share/licenses and their sources in the named port or OS tree.
    notices: dict[str, str | Path]
    inputs: tuple[Path, ...] = ()
    offered: tuple[str, ...] = tuple(ARCH_TRIPLES)


RECIPES = {
    "tcc": Recipe(tcc, "Tiny C Compiler with static musl development files",
                  {"tcc/COPYING": "COPYING", "tcc/NOTICES": TCC_PORT / "NOTICES", "tcc/GPL-2": TCC_PORT / "GPL-2",
                   "tcc/GPL-3": ROOT / "LICENSE", "tcc/COPYING.RUNTIME": TCC_PORT / "COPYING.RUNTIME"},
                  (TCC_PORT / "run.h",), tuple(TCC_RUNTIME)),
    "tmux": Recipe(terminal, "tmux terminal multiplexer",
                   {**CURSES_NOTICE, "tmux/COPYING": "COPYING", "tmux/NOTICES": ROOT / "ports/tmux/NOTICES",
                    "libevent/LICENSE": "LICENSE"}, (WLTERM,)),
    "htop": Recipe(terminal, "htop interactive process viewer",
                   {**CURSES_NOTICE, "htop/COPYING": "COPYING", "htop/AUTHORS": "AUTHORS"},
                   (WLTERM, HTOP_INCLUDE / "linux/capability.h", HTOP_INCLUDE.parent / "htoprc")),
    "less": Recipe(terminal, "less terminal pager", {**CURSES_NOTICE, "less/LICENSE": "LICENSE"}, (WLTERM,)),
    "make": Recipe(gnu_make, "GNU Make build tool", {"make/COPYING": "COPYING", "make/AUTHORS": "AUTHORS"}),
    "tree": Recipe(tree, "tree directory listing", {"tree/LICENSE": "LICENSE"}),
    "curl": Recipe(curl, "curl with Mbed TLS and Mozilla roots", HTTP_NOTICES, HTTP_INPUTS),
    "git": Recipe(git, "Git version control with HTTPS transport",
                  {**HTTP_NOTICES, "git/COPYING": "COPYING", "git/sha1dc.txt": "sha1dc/LICENSE.txt",
                   "git/reftable.txt": "reftable/LICENSE", "git/NOTICES": ROOT / "ports/git/NOTICES",
                   "git/LGPL-2.1": ROOT / "ports/git/LGPL-2.1"}, HTTP_INPUTS),
    "neovim": Recipe(build_neovim.neovim, "Neovim editor with Lua and Tree-sitter", build_neovim.NOTICES,
                     tuple(build_neovim.INPUTS)),
    "sqlite": Recipe(sqlite, "SQLite library and command line shell", {"sqlite/NOTICE": "sqlite3.h"}),
    "lua": Recipe(lua, "Lua interpreter, bytecode compiler and library", {"lua/readme.html": "doc/readme.html"}),
    "nano": Recipe(nano, "GNU nano full-screen editor and terminal descriptions",
                   {"nano/COPYING": "COPYING", "nano/AUTHORS": "AUTHORS", "ncurses/COPYING": "COPYING"}, (WLTERM,)),
    "mbedtls": Recipe(mbedtls, "Mbed TLS, CA certificates and HTTPS fetch client",
                      {"mbedtls/LICENSE": "LICENSE", "cacert/NOTICE": ROOT / "ports/cacert/NOTICE",
                       "https-fetch/LICENSE": ROOT / "LICENSE"}, tuple(TLS_INPUTS)),
}


def notice_bytes(name: str, data: bytes) -> bytes:
    if not data.strip():
        raise ValueError(f"empty store notice: {name}")
    if name in build_neovim.NOTICES:
        return build_neovim.notice_bytes(build_neovim.NOTICES[name], data)
    return sqlite_notice(data) if name == "sqlite/NOTICE" else data


def package(out: Path, port: dict, arch: str, files: dict) -> dict:
    tree = out / "tree"
    exports = sorted(name for name in files if name.startswith("bin/"))
    for name, source in files.items():
        target = tree / name
        target.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(source, str):
            target.symlink_to(source)
        else:
            shutil.copyfile(source, target)
            target.chmod(0o755 if name in exports or name.startswith("libexec/") else 0o644)
    for directory in (tree, *(p for p in tree.rglob("*") if p.is_dir())):
        directory.chmod(0o755)
    name, version = port["name"], port["version"]
    blob = oap.pack(name, version, arch, "store", tree, exports, RECIPES[name].summary)
    target = out / "packages" / oap.package_filename(name, version)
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
    if args.arch == "mips64":
        # libgcc has no popcount for this ABI; GCC calls it for __builtin_popcount.
        helper = b.compile(POPCOUNT, ["-fno-builtin", "-Wall", "-Werror"])
        supplements.append(str(b.library("libpopcount.a", [helper])))
        driver.write_text(json.dumps(profile, indent=2) + "\n")

    b.musl_files = sysroot.get("files", {})
    b.compiler_runtime = sysroot.get("compiler_runtime")
    b.musl_archive = sysroot["archive_sha256"]
    return b, {"schema_version": 1, "architecture": args.arch, "mode": args.mode,
               "musl_manifest_sha256": ports.digest(musl / "manifest.json"), "toolchain": tools, "frontend": frontend,
               "softfp_manifest_sha256": args.softfp_manifest_sha256, "commands": log.commands, "elf": b.elf,
               "personality": {"elf_osabi": 3, "name": "linux"}, "qualification": "cross-build-only",
               "executed": False, "status": "build-failed"}


def build(args):
    if args.arch not in RECIPES[args.name].offered:
        raise ValueError(f"{args.name} is not offered on {args.arch}")
    descriptors = ports.load()
    port = descriptors[args.name]
    b, manifest = prepare(args)
    out, musl = b.out, args.musl_build.resolve()
    recipe = RECIPES[args.name]
    inputs = [ROOT / "tools" / name for name in ("build_store.py", "build_python.py", "oap.py", "package_seed.py",
                                                "release_paths.py", "static_elf.py")]
    inputs.extend(recipe.inputs)
    if args.arch == "mips64":
        inputs.append(POPCOUNT)
    inputs.extend(path for path in recipe.notices.values() if isinstance(path, Path))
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
        dependencies = {name: path for name, path in sources.items() if name != args.name}
        files = recipe.build(b, sources[args.name], **dependencies)
        for name, source in recipe.notices.items():
            path = source if isinstance(source, Path) else sources[name.split("/")[0]] / source
            notice = out / "notices" / name
            notice.parent.mkdir(parents=True, exist_ok=True)
            notice.write_bytes(notice_bytes(name, path.read_bytes()))
            files[f"share/licenses/{name}"] = notice
        files["share/licenses/musl/COPYRIGHT"] = musl / "sysroot/usr/share/licenses/musl/COPYRIGHT"
        item = package(out, port, args.arch, files)
        path = out / item["file"]
        archives = {**manifest["archives"], "musl": b.musl_archive}
        item["producer"] = package_seed.producer(path, b.profile, archives, args.archives)
        oap.check_producer(path.name, path.read_bytes(), item["producer"])
        manifest["package"] = item
        manifest["status"] = "built-not-executed"
    except (OSError, ValueError, tarfile.TarError, SystemExit) as error:
        manifest["failure"] = str(error)
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def build_recipes(options, jobs, packages):
    if jobs == 1:
        for item in options:
            packages[item.name] = {"status": "build-failed"}
            yield item, build(item)
        return
    # Each recipe extracts its own sources, uses its own HOME, driver and log,
    # and only reads the common sysroot. Start the two large trees early.
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        pending = {item.name: pool.submit(build, item) for item in
                   sorted(options, key=lambda item: item.name not in ("neovim", "git"))}
        try:
            for item in options:
                packages[item.name] = {"status": "build-failed"}
                yield item, pending[item.name].result()
        finally:
            for task in pending.values():
                task.cancel()


def build_all(args):
    out = new_directory(args.out)
    repo = out / "packages"
    repo.mkdir()
    report = {"architecture": args.arch, "mode": args.mode, "status": "build-failed",
              "executed": False, "packages": {}}
    producers = {}
    try:
        options = []
        for name, recipe in RECIPES.items():
            if args.arch not in recipe.offered:
                report.setdefault("not_offered", []).append(name)
                continue
            options.append(argparse.Namespace(**{**vars(args), "name": name, "out": out / name}))
        # Only the parent writes the combined repository, in recipe order.
        for option, manifest in build_recipes(options, getattr(args, "jobs", 1), report["packages"]):
            name = option.name
            item = manifest["package"]
            source = option.out / item["file"]
            shutil.copyfile(source, repo / source.name)
            producers[source.name] = item["producer"]
            report["packages"][name] = {"status": manifest["status"], "file": item["file"],
                                        "bytes": item["bytes"], "sha256": item["sha256"]}
        # Exercise the guest parser and the whole repository's signing checks.
        oap.index_text(repo, args.arch, 1, producers)
        if args.track is not None:
            catalogue = {"track": args.track, "minimum_abi": args.minimum_abi, "packages": producers}
            package_seed.source_inventory(package_seed.public_catalogue(catalogue))
            (out / "catalogue.json").write_text(json.dumps(catalogue, indent=2) + "\n")
        report["status"] = "built-not-executed"
    except (OSError, ValueError, tarfile.TarError, SystemExit) as error:
        report["failure"] = str(error)
        raise
    finally:
        (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    return report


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
    parser.add_argument("--name", choices=[*sorted(RECIPES), "all"], required=True)
    parser.add_argument("--jobs", type=int, default=1, help="independent package builds with --name all")
    build_options(parser)
    parser.add_argument("--track")
    parser.add_argument("--minimum-abi")
    args = parser.parse_args()
    if args.jobs < 1 or (args.jobs != 1 and args.name != "all"):
        parser.error("use a positive --jobs with --name all")
    if args.track is not None or args.minimum_abi is not None:
        if args.name != "all" or not args.track or not args.minimum_abi:
            parser.error("supply --track and --minimum-abi together with --name all")
    if args.name == "all":
        report = build_all(args)
        print(f"{args.arch}/{args.mode} {len(report['packages'])} packages, {args.out / 'report.json'}")
        return
    result = build(args)
    print(f"[{args.name}] {args.arch}/{args.mode} {result['package']['file']} {result['package']['bytes']} bytes")


if __name__ == "__main__":
    main()
