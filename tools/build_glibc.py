#!/usr/bin/env python3
"""Build the optional GNU/Linux runtime and separate guest probes from a local pin."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

import oap
from musl_source import digest, validate_build_path

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ports/glibc/port.json"
LIB = "/var/pkg/store/glibc/cur/files/lib"
LOADER = "/lib64/ld-linux-x86-64.so.2"
LIBRARIES = ("libc.so.6", "libm.so.6", "libmvec.so.1", "libpthread.so.0", "libdl.so.2",
             "librt.so.1", "libresolv.so.2", "libutil.so.1", "libanl.so.1",
             "libnss_files.so.2", "libnss_dns.so.2")
NOTICES = ("COPYING.LESSERv2", "COPYINGv2", "COPYINGv3", "LICENSES", "README")
EPOCH = "1784851200"


def environment(out):
    env = {k: os.environ[k] for k in ("PATH", "HOME") if k in os.environ}
    env.update(LC_ALL="C", TZ="UTC", SOURCE_DATE_EPOCH=EPOCH, PYTHONDONTWRITEBYTECODE="1",
               TMPDIR=str(out / "tmp"), CC="gcc-13", CXX="g++-13",
               CFLAGS=f"-O2 -ffile-prefix-map={out}=/usr/src/glibc")
    return env


def query(env, *command):
    return subprocess.check_output(command, env=env, text=True).strip()


def producer(env):
    cc = env["CC"]
    if (query(env, cc, "-dumpmachine") != "x86_64-linux-gnu" or
            query(env, cc, "-dumpversion") != "13"):
        raise ValueError("expected the x86_64-linux-gnu GCC 13 producer")
    tools = {}
    for name in (cc, env["CXX"], "ld", "as", "ar", "strip", "readelf", "make", "gawk", "bison", "python3"):
        path = Path(shutil.which(name) or name).resolve(strict=True)
        tools[name] = dict(path=str(path), sha256=digest(path),
                           version=query(env, name, "--version").splitlines()[0])
    for name in ("cc1", "cc1plus", "collect2"):
        path = Path(query(env, cc, "-print-prog-name=" + name)).resolve(strict=True)
        tools[name] = dict(path=str(path), sha256=digest(path))
    for name in ("libgcc.a", "libgcc_eh.a", "libgcc_s.so.1", "crtbeginS.o", "crtendS.o", "crtbeginT.o", "crtend.o"):
        path = Path(query(env, cc, "-print-file-name=" + name)).resolve(strict=True)
        tools[name] = dict(path=str(path), sha256=digest(path))
    tools["linux-headers"] = dict(version=Path("/usr/include/linux/version.h").read_text())
    if shutil.which("dpkg-query"):
        tools["packages"] = query(env, "dpkg-query", "-W", "linux-libc-dev:amd64", "binutils",
                                  "gcc-13", "g++-13", "libstdc++-13-dev:amd64").splitlines()
    return tools


def runtime(out, port, run, env):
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
    loader = sysroot / LOADER[1:]
    libraries = sysroot / LIB[1:]
    for src in (loader, *(libraries / name for name in LIBRARIES)):
        if src.is_symlink() or not src.is_file():
            raise ValueError(f"expected installed regular file {src}")
        dst = lib / src.name
        run("strip-" + src.name, ["strip", "--strip-unneeded", "-o", dst, src])
        dst.chmod(0o755)
        elf = query(env, "readelf", "-W", "-hld", dst)
        needed = set(re.findall(r"\(NEEDED\).*?\[(.*?)\]", elf))
        if ("ELF64" not in elf or "Advanced Micro Devices X86-64" not in elf
                or not re.search(r"Type:\s+DYN", elf) or f"Library soname: [{src.name}]" not in elf
                or re.search(r"TEXTREL|RPATH|RUNPATH|RWE", elf)
                or not needed <= {*LIBRARIES, loader.name}):
            raise ValueError("unexpected runtime ELF or dependency: " + src.name)
    locale = lib / "locale/C.utf8"
    locale.parent.mkdir()
    run("localedef", [loader, "--library-path", libraries, sysroot / "usr/bin/localedef",
                      "--no-archive", "-i", source / "localedata/locales/C",
                      "-f", source / "localedata/charmaps/UTF-8", locale],
        extra={"I18NPATH": str(source / "localedata"), "GCONV_PATH": str(libraries / "gconv")})

    name = oap.package_filename(port["name"], port["version"])
    blob = oap.pack(port["name"], port["version"], "x86_64", "store", stage, [],
                    "GNU C Library for Linux ABI programs")
    record = oap.producer_record(blob, [ROOT, out])
    oap.check_producer(name, blob, record)
    oap.admit_bytes("package", blob)
    (out / "packages").mkdir()
    (out / "packages" / name).write_bytes(blob)
    return dict(filename=name, producer=record)


def build(args):
    port = json.loads(PORT.read_text())
    if args.arch != "x86_64" or args.arch not in port["profiles"]:
        raise ValueError("only x86_64 has a glibc producer")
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
    env = environment(out)
    record = dict(schema=1, architecture=args.arch, version=port["version"], port_sha256=digest(PORT),
                  recipe_sha256=digest(Path(__file__)), status="building", archive_sha256=port["sha256"],
                  loader=LOADER, libdir=LIB, environment=env, commands=[])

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
        record["tools"] = producer(env)
        archive = out / port["archive"]
        shutil.copyfile(args.archive, archive)
        if digest(archive) != port["sha256"]:
            raise ValueError("archive changed during copy")
        run("extract", ["tar", "--no-same-owner", "-xf", archive, "-C", out])
        run("configure", ["../glibc-" + port["version"] + "/configure", "--prefix=/usr", "--libdir=" + LIB,
                          "--disable-werror", "libc_cv_slibdir=" + LIB, "libc_cv_rtlddir=/lib64"])
        make = ["make", "-j" + str(args.jobs)]
        run("build", make)
        # Concurrent install submakes can race when converting the same .dt files.
        run("install", ["make", "-j1", "install", "DESTDIR=" + str(out / "sysroot")])
        record["package"] = runtime(out, port, run, env)
        from build_glibc_tests import build_tests
        record["tests"] = build_tests(out, env, run, record["tools"])
        if producer(env) != record["tools"] or digest(PORT) != record["port_sha256"]:
            raise ValueError("producer or descriptor changed during build")
        record["status"] = "built"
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
    parser.add_argument("--jobs", type=int, choices=range(1, 5), default=4)
    args = parser.parse_args()
    os.umask(0o022)
    try:
        build(args)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"glibc: {error}")
    print("glibc build manifest:", args.out / "manifest.json")


if __name__ == "__main__":
    main()
