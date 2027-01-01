#!/usr/bin/env python3
"""Build the optional GNU/Linux runtime and separate guest probes from a local pin."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys

import oap
from musl_source import digest, validate_build_path

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ports/glibc/port.json"
LIB = "/var/pkg/store/glibc/cur/files/lib"
LIBRARIES = ("libc.so.6", "libm.so.6", "libpthread.so.0", "libdl.so.2",
             "librt.so.1", "libresolv.so.2", "libutil.so.1", "libanl.so.1",
             "libnss_files.so.2", "libnss_dns.so.2")
NOTICES = ("COPYING.LESSERv2", "COPYINGv2", "COPYINGv3", "LICENSES", "README")
EPOCH = "1784851200"


@dataclass(frozen=True)
class Profile:
    triple: str
    loader: str
    machine: str
    emulator: str = ""
    static_base: str = "0x40400000"

    @property
    def prefix(self):
        return self.triple + "-" if self.emulator else ""

    @property
    def libraries(self):
        if self.machine in ("AArch64", "Advanced Micro Devices X86-64"):
            return LIBRARIES + ("libmvec.so.1",)
        return LIBRARIES


PROFILES = {
    "x86_64": Profile("x86_64-linux-gnu", "/lib64/ld-linux-x86-64.so.2", "Advanced Micro Devices X86-64"),
    "aarch64": Profile("aarch64-linux-gnu", "/lib/ld-linux-aarch64.so.1", "AArch64", "qemu-aarch64", "0x10400000"),
    "i386": Profile("i686-linux-gnu", "/lib/ld-linux.so.2", "Intel 80386", "qemu-i386"),
    "rv64": Profile("riscv64-linux-gnu", "/lib/ld-linux-riscv64-lp64d.so.1", "RISC-V", "qemu-riscv64"),
}


def environment(out, profile, cross_root):
    env = {k: os.environ[k] for k in ("PATH", "HOME") if k in os.environ}
    flags = ""
    if cross_root:
        if not profile.emulator:
            raise ValueError("cross root only applies to cross builds")
        validate_build_path(cross_root)
        env["PATH"] = str(cross_root / "usr/bin") + os.pathsep + env["PATH"]
        env["LD_LIBRARY_PATH"] = str(cross_root / "usr/lib/x86_64-linux-gnu")
        flags = " --sysroot=" + str(cross_root)
    env.update(LC_ALL="C", TZ="UTC", SOURCE_DATE_EPOCH=EPOCH, PYTHONDONTWRITEBYTECODE="1",
               TMPDIR=str(out / "tmp"), CC=profile.prefix + "gcc-13" + flags, CXX=profile.prefix + "g++-13" + flags,
               CFLAGS=f"-O2 -ffile-prefix-map={out}=/usr/src/glibc")
    return env


def query(env, *command):
    return subprocess.check_output(command, env=env, text=True).strip()


def producer(env, profile, headers):
    cc = env["CC"].split()
    cxx = env["CXX"].split()
    for compiler in (cc, cxx):
        if (query(env, *compiler, "-dumpmachine") != profile.triple or
                query(env, *compiler, "-dumpversion") != "13"):
            raise ValueError(f"expected the {profile.triple} GCC 13 producer")
    tools = {}
    names = [cc[0], cxx[0], "make", "gawk", "bison", "python3"]
    names.extend(profile.prefix + name for name in ("ld", "as", "ar", "strip", "readelf"))
    if profile.emulator:
        names.extend(["gcc", profile.emulator])
    for name in names:
        path = Path(shutil.which(name, path=env["PATH"]) or name).resolve(strict=True)
        tools[name] = dict(path=str(path), sha256=digest(path),
                           version=query(env, name, "--version").splitlines()[0])
    for name in ("cc1", "cc1plus", "collect2"):
        path = Path(query(env, *cc, "-print-prog-name=" + name)).resolve(strict=True)
        tools[name] = dict(path=str(path), sha256=digest(path))
    for name in ("libgcc.a", "libgcc_eh.a", "libgcc_s.so.1", "crtbeginS.o", "crtendS.o", "crtbeginT.o", "crtend.o",
                 "libstdc++.a"):
        path = Path(query(env, *cc, "-print-file-name=" + name))
        if not path.is_absolute() or not path.is_file():
            raise ValueError(f"missing {profile.triple} compiler input: {name}")
        path = path.resolve()
        tools[name] = dict(path=str(path), sha256=digest(path))
    tools["linux-headers"] = dict(path=str(headers), version=(headers / "linux/version.h").read_text())
    if not profile.emulator and shutil.which("dpkg-query"):
        tools["packages"] = query(env, "dpkg-query", "-W", "linux-libc-dev:amd64", "binutils",
                                  "gcc-13", "g++-13", "libstdc++-13-dev:amd64").splitlines()
    return tools


def inventory(stage):
    files = {}
    for path in sorted(stage.rglob("*")):
        name = path.relative_to(stage).as_posix()
        oap.check_path(name)
        mode = path.lstat().st_mode
        if not (stat.S_ISREG(mode) or stat.S_ISDIR(mode)):
            raise ValueError(f"unexpected runtime entry: {name}")
        files[name] = dict(mode=stat.S_IMODE(mode), sha256=digest(path) if stat.S_ISREG(mode) else None)
    return files


def runtime(out, port, run, env, profile):
    stage = out / "package"
    lib = stage / "lib"
    notices = stage / "share/licenses/glibc"
    for directory in (lib, notices):
        directory.mkdir(parents=True)
    source = out / ("glibc-" + port["version"])
    sysroot = out / "sysroot"
    for name in NOTICES:
        shutil.copyfile(source / name, notices / name)

    # Never walk DESTDIR for package contents. It also contains developer tools,
    # archives, linker scripts and symlinks relative to the guest namespace.
    loader = sysroot / profile.loader[1:]
    libraries = sysroot / LIB[1:]
    for src in (loader, *(libraries / name for name in profile.libraries)):
        if src.is_symlink() or not src.is_file():
            raise ValueError(f"expected installed regular file {src}")
        dst = lib / src.name
        run("strip-" + src.name, [profile.prefix + "strip", "--strip-unneeded", "-o", dst, src])
        dst.chmod(0o755)
        elf = query(env, profile.prefix + "readelf", "-W", "-hld", dst)
        needed = set(re.findall(r"\(NEEDED\).*?\[(.*?)\]", elf))
        elf_class = "ELF32" if profile.machine == "Intel 80386" else "ELF64"
        if (elf_class not in elf or "little endian" not in elf or profile.machine not in elf
                or (profile.machine == "RISC-V" and "double-float ABI" not in elf)
                or not re.search(r"Type:\s+DYN", elf) or f"Library soname: [{src.name}]" not in elf
                or re.search(r"TEXTREL|RPATH|RUNPATH|RWE", elf)
                or not needed <= {*profile.libraries, loader.name}):
            raise ValueError("unexpected runtime ELF or dependency: " + src.name)
    locale = lib / "locale/C.utf8"
    locale.parent.mkdir()
    emulator = [profile.emulator] if profile.emulator else []
    run("localedef", [*emulator, loader, "--library-path", libraries, sysroot / "usr/bin/localedef",
                      "--no-archive", "-i", source / "localedata/locales/C",
                      "-f", source / "localedata/charmaps/UTF-8", locale],
        extra={"I18NPATH": str(source / "localedata"), "GCONV_PATH": str(libraries / "gconv")})

    return inventory(stage)


def package(stage, build, out, arch, version):
    name = oap.package_filename("glibc", version)
    blob = oap.pack("glibc", version, arch, "store", stage, [], "GNU C Library for Linux ABI programs")
    record = oap.producer_record(blob, [ROOT, build, out])
    oap.check_producer(name, blob, record)
    oap.admit_bytes("package", blob)
    (out / "packages").mkdir()
    (out / "packages" / name).write_bytes(blob)
    return dict(filename=name, producer=record)


def build(args):
    port = json.loads(PORT.read_text())
    if args.arch not in PROFILES:
        raise ValueError(f"no glibc producer for {args.arch}")
    profile = PROFILES[args.arch]
    if digest(args.archive) != port["sha256"]:
        raise ValueError("glibc archive SHA-256 mismatch")
    out = args.out.resolve()
    validate_build_path(out)
    if args.out.is_symlink():
        raise ValueError("output must be a new directory")
    out.mkdir(parents=True)
    (out / "tmp").mkdir()
    builddir = out / "build"
    builddir.mkdir()
    cross_root = args.cross_root.resolve() if args.cross_root else None
    env = environment(out, profile, cross_root)
    headers = Path("/usr/include")
    if profile.emulator:
        headers = (cross_root or Path("/")) / "usr" / profile.triple / "include"
    cross = (["--build=x86_64-linux-gnu", "--host=" + profile.triple, "--with-headers=" + str(headers)]
             if profile.emulator else [])
    if args.arch == "i386":
        # Ubuntu GCC defaults to CET even on i686, where glibc rejects it.
        cross.append("--disable-cet")
        env["CFLAGS"] += " -fcf-protection=none"
    record = dict(schema=2, architecture=args.arch, version=port["version"], port_sha256=digest(PORT),
                  recipe_sha256=digest(Path(__file__)), status="building", archive_sha256=port["sha256"],
                  loader=profile.loader, libdir=LIB, environment=env, commands=[])

    def run(label, command, extra=None):
        argv = list(map(str, command))
        log = out / (label + ".log")
        with log.open("wb") as stream:
            rc = subprocess.run(argv, cwd=builddir, env=env | (extra or {}), stdout=stream,
                                stderr=subprocess.STDOUT).returncode
        record["commands"].append(dict(argv=argv, environment=extra or {}, log=log.name, returncode=rc))
        if rc:
            raise ValueError(f"{label} failed ({rc}), see {log}")

    try:
        record["tools"] = producer(env, profile, headers)
        archive = out / port["archive"]
        shutil.copyfile(args.archive, archive)
        if digest(archive) != port["sha256"]:
            raise ValueError("archive changed during copy")
        run("extract", ["tar", "--no-same-owner", "-xf", archive, "-C", out])
        run("configure", ["../glibc-" + port["version"] + "/configure", "--prefix=/usr", "--libdir=" + LIB,
                          "--disable-werror", "libc_cv_slibdir=" + LIB,
                          "libc_cv_rtlddir=" + str(Path(profile.loader).parent), *cross])
        make = ["make", "-j" + str(args.jobs)]
        run("build", make)
        # Concurrent install submakes can race when converting the same .dt files.
        run("install", ["make", "-j1", "install", "DESTDIR=" + str(out / "sysroot")])
        record["runtime"] = runtime(out, port, run, env, profile)
        from build_glibc_tests import build_tests
        record["tests"] = build_tests(out, env, run, record["tools"], args.arch)
        if producer(env, profile, headers) != record["tools"] or digest(PORT) != record["port_sha256"]:
            raise ValueError("producer or descriptor changed during build")
        record["status"] = "staged"
    except Exception as error:
        record.update(status="failed", failure=str(error))
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cross-root", type=Path, help="Unpacked Ubuntu cross packages including usr/bin")
    parser.add_argument("--jobs", type=int, choices=range(1, 5), default=2)
    args = parser.parse_args()
    os.umask(0o022)
    try:
        build(args)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"glibc: {error}")
    print("glibc build manifest:", args.out / "manifest.json")


if __name__ == "__main__":
    main()
