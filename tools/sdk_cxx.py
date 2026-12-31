"""Hosted C++ driver shared by oksdk and the standalone ok-c++ command."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess

import app_sdk
import musl_cc


def bind(driver: dict, cxx: dict) -> dict:
    compiler = driver["compiler"].removesuffix("gcc") + "g++"
    if app_sdk.digest(Path(compiler)) != cxx["gxx_sha256"]:
        raise ValueError("cross tool SHA-256 mismatch: g++")
    arch = driver["arch"]
    flags = list(driver["abi_flags"])
    if arch == "ppc":
        # EABI g++ otherwise omits registration of thread-local destructors.
        flags += ["-msecure-plt", "-fuse-cxa-atexit"]
    if cxx["binutils"]:
        # Some bare-metal linkers cannot emit Linux executables for this ABI.
        adapter = os.getenv("OK_APP_CXX_BINUTILS")
        if not adapter:
            raise ValueError("set OK_APP_CXX_BINUTILS to the matching Linux Binutils adapter directory")
        flags.append("-B" + str(Path(adapter).resolve()) + "/")
        for tool, pin in cxx["binutils"].items():
            path = subprocess.check_output([compiler, *flags, "-print-prog-name=" + tool], text=True).strip()
            if app_sdk.digest(Path(path)) != pin:
                raise ValueError("C++ Binutils mismatch: " + tool)
    if arch in ("mips", "mips64"):
        flags.append("-Wa,-KPIC")
    return {**driver, "compiler": compiler, "abi_flags": flags, "cxx": cxx}


def command(driver: dict, args: list[str], mode: str) -> list[str]:
    cxx = driver["cxx"]
    base = [driver["compiler"], *driver["abi_flags"]]
    if mode in ("query", "partial"):
        return [*base, *args]
    dynamic = "-dynamic" in args
    if dynamic and "-static" in args:
        raise ValueError("choose either -static or -dynamic")
    # musl supplies pthreads in libc. Bare-metal GCC lacks the -pthread spec.
    args = ["-D_REENTRANT" if a == "-pthread" else a for a in args if a != "-dynamic"]
    include = Path(driver["include"])
    headers = include / "c++" / cxx["version"]
    base += [*driver.get("prefix_maps", []), *driver["defines"], "-std=c++20", "-D_GNU_SOURCE",
             "-nostdinc", "-nostdinc++", "-isystem", str(headers), "-isystem", str(headers / cxx["host"]),
             "-isystem", str(include), "-isystem", driver["compiler_include"]]
    if mode == "compile":
        return [*base, *args]

    # Use the same linker layout and frame registration as the shared musl
    # probe. The static C script does not describe every target's unwind tables.
    arch = driver["arch"]
    lib = Path(driver["lib"])
    crt = lib / "cxx" if arch in app_sdk.CXX_CRT else lib
    address = hex(int(driver["user_base"], 16) + 0x400000)
    link = ["-nostdlib", "-no-pie", "-Wl,--build-id=none", "-Wl,-Ttext-segment=" + address,
            "-Wl,-z,max-page-size=4096", "-Wl,-z,noexecstack", "-L" + str(lib)]
    if arch == "arm32":
        link += driver["ldflags"]
    if dynamic:
        link += ["-Wl,--dynamic-linker=" + cxx["loader"], "-Wl,-z,now,-z,relro,-z,text",
                 "-Wl,--hash-style=sysv" if arch in ("mips", "mips64") else "-Wl,--hash-style=both"]
        if arch == "ppc":
            link += ["-mshlib", "-Wl,--secure-plt"]
    else:
        link.append("-static")
        if arch in ("aarch64", "arm32"):
            link += ["-Xlinker", "-T", "-Xlinker", str(lib / "cxx/arm.ld")]
    libraries = ["libstdc++.a", "libsupc++.a", *cxx["runtimes"]]
    if dynamic and cxx["shared"]:
        libraries = ["cxx/" + name for name in cxx["shared"]] + cxx["runtimes"]
    if arch not in ("mips", "mips64"):
        libraries.append("libgcc.a")
    else:
        libraries.append("cxx/support.o")
    if arch in ("rv32", "ppc"):
        libraries.append("libapp-atomic.a")
    libc = lib / "cxx/libc.so" if dynamic else crt / "libc.a"
    # A caller's explicit source language applies only to the user's inputs.
    if any(a.startswith("-x") for a in args):
        args += ["-x", "none"]
    return [*base, *link, str(crt / "crt1.o"), str(crt / "crti.o"), str(lib / "crtbegin.o"),
            *([str(lib / "cxx/ppc_eabi.o")] if arch == "ppc" else []),
            "-Wl,--start-group", *args, *(str(lib / name) for name in libraries), str(libc),
            "-Wl,--end-group", str(lib / "crtend.o"), str(crt / "crtn.o")]


def mark_linux(path: Path, driver: dict) -> None:
    # The Linux MIPS linker emits ABI version 0. The distribution requires 1
    # for both o32 and n64, as in the shared musl executables.
    if driver["arch"] in ("mips", "mips64"):
        with path.open("r+b") as elf:
            header = elf.read(20)
            if header[:4] == b"\x7fELF" and header[8:9] == b"\0" and header[18:] == b"\0\x08":
                elf.seek(8)
                elf.write(b"\x01")
    musl_cc.mark_linux(path, driver)


def drive(driver: dict, args: list[str]) -> int:
    driver = bind(driver, driver["cxx"])
    mode, sources, output = musl_cc.classify(args)
    if mode == "query" and len(args) == 1:
        name = args[0].removeprefix("-print-file-name=")
        if args[0] != name and name in ("libstdc++.a", "libsupc++.a", "crtbegin.o", "crtend.o"):
            print(Path(driver["lib"]) / name)
            return 0
    argv = command(driver, args, mode)
    log = os.getenv("OK_APP_COMMANDS")
    if log and sources:
        with Path(log).open("a") as stream:
            for index in sources:
                print(json.dumps(dict(directory=str(Path.cwd()), file=args[index], arguments=argv)), file=stream)
    status = musl_cc.run(argv)
    if not status and mode == "link":
        mark_linux(Path(output or "a.out"), driver)
    return status
