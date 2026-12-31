#!/usr/bin/env python3
"""Offline PACE build for one ObfuscationOS profile. See docs/PACE.md."""
from __future__ import annotations

import argparse
import base64
import io
import json
import shutil
import subprocess
import tarfile
from pathlib import Path

import build_libstdcxx
import oap
import package_seed
import ports
from build_python import ARCH_CFLAGS, RUNTIME, RUNTIME_ARCHES, Log, new_directory
from build_shared_musl_tests import EXEC_BASE, SOURCES, admit_shared, mark_linux
from static_elf import inspect_static_elf

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ports/pace"
# Mirrors xmake/targets.lua. The HTTP/1 library also owns gateway services.
MODULES = {
    "runtime": "base64 cancellation file_watch io_context io_context_cancellation io_context_io io_context_timers "
               "poller poller_iocp poller_obfuscation poller_uring remote runtime signal sync version",
    "net": "address local net original_destination proxy_protocol relay udp udp_route",
    "http": "authorization body datagram field_compression path_pattern router",
    "dns": "cache configuration connect custom resolver tcp_pipeline wire",
    "http1": "app forward_proxy http1 url ../gateway/app ../gateway/edge ../gateway/observe "
             "../gateway/services ../gateway/upstream",
    "http_client": "client upgrade",
    "websocket": "websocket",
    "crypto": "certificates ciphers ed25519 hashes hpke key_exchange mldsa modp provider",
    "tls": "certificate_compression client_hello config ech fingerprint handshake handshake12 record "
           "server_hello session ticket tls",
    "http2": "hpack http2 native",
    "proxy": "auth chain client connect_ip connect_udp dns gss gss_posix gss_windows protocol quic server "
             "server_request socks4 stream ../http2/url ../http3/url",
    "dns_encrypted": "dot doh doq",
    "quic": "native_engine core/ack_frequency core/ecn core/endpoint core/frame_handlers core/handshake "
            "core/migration core/multipath core/packets core/pmtud core/qlog core/recovery core/streams "
            "transport/handles transport/paths transport/qlog_destinations transport/socket transport/streams "
            "transport/workers native/congestion native/frames native/load_balancer native/parameters "
            "native/protection native/wire",
    "http3": "http3 native qpack",
}
FEATURES = "HTTP1 HTTP_CLIENT WEBSOCKET DNS CRYPTO TLS HTTP2 PROXY DNS_ENCRYPTED DOH DOQ QUIC HTTP3"
QUEUE_HEADERS = ("event_queue.h", "syscall.h")
PLATFORM = ["-D__OBFUSCATIONOS__=1", "-D__unix__=1", "-U__linux__", "-U__linux", "-Ulinux", "-D_GNU_SOURCE"]


def unpack(port, directories, out):
    name = port["archive"]
    source = next((d / name for d in directories if (d / name).is_file()), None)
    if source is None:
        raise ValueError(f"missing offline archive {name}")
    path = out / name
    shutil.copyfile(source, path)
    if port["name"] == "cacert":
        if ports.digest(path) != port["sha256"]:
            raise ValueError("wrong cacert digest")
        return path
    top = ports.admit_archive(path, {**port, "name": port.get("source_name", port["name"])})
    ports.extract(path, out / "source")
    return out / "source" / top


def apply_series(source, port, log):
    for patch in port["build"]["patches"]:
        log.run(["patch", "--batch", "--forward", "--fuzz=0", "-p1", "-i", PORT / patch], source)


class Build:
    def __init__(self, args, out, descriptors, log):
        self.arch, self.out, self.log = args.arch, out, log
        shared, cxx = args.shared_build.resolve(), args.libstdcxx_build.resolve()
        musl = admit_shared(shared, args.shared_manifest_sha256, args.arch, args.mode)
        std = build_libstdcxx.admit(cxx, args.libstdcxx_manifest_sha256, args.arch, args.shared_manifest_sha256)
        if (std["mode"] != args.mode or std["archive_sha256"] != descriptors["libstdcxx"]["sha256"]
                or musl["source_inspection"]["archive_sha256"] != descriptors["musl"]["sha256"]):
            raise ValueError("runtime mode or port pin mismatch")
        self.cc = Path(std["compiler"]["path"])
        if (musl["tools"]["gcc"] != std["compiler"] or ports.digest(self.cc) != std["compiler"]["sha256"]):
            raise ValueError("inconsistent compiler")
        self.cxx = self.tool("g++")
        self.abi = std["flags"]
        self.usr = shared / "sysroot/usr"
        for file in ("libc.a", "crt1.o"):
            if ports.digest(self.usr / "lib" / file) != musl["files"]["sysroot/usr/lib/" + file]:
                raise ValueError(f"changed static musl input {file}")
        runtime = std["runtime"]
        self.libraries = [cxx / std["library_dir"] / "libstdc++.a", *runtime["link_libraries"], self.usr / "lib/libc.a"]
        for path in map(Path, runtime["link_libraries"]):
            if path.is_relative_to(cxx) and ports.digest(path) != std["files"][str(path.relative_to(cxx))]:
                raise ValueError("unwinder differs from manifest")
        self.roots = [ROOT, out, shared, cxx, self.cc.parent.parent]
        self.maps = [f"-ffile-prefix-map={path}=/build/{i}" for i, path in reversed(list(enumerate(self.roots)))]
        self.common = [*self.abi, *ARCH_CFLAGS.get(args.arch, "").split(), "-Os", "-ffunction-sections",
                       "-fdata-sections", *self.maps, *PLATFORM, "-nostdinc"]
        self.c_headers = ["-isystem", self.usr / "include", "-isystem", runtime["include"]]
        headers = cxx / "stage/usr/include/c++" / std["version"]
        self.cxx_headers = ["-std=c++20", "-nostdinc++", "-isystem", headers, "-isystem", headers / std["host"]]
        self.sdk = out / "sdk"
        self.lib = self.sdk / "lib"
        self.lib.mkdir(parents=True)
        self.include = self.sdk / "include"
        self.include.mkdir()
        self.defines = ["-DPACE_HAS_" + feature for feature in FEATURES.split()]
        # The queue's records come from the kernel SDK, its calls from lib/eq.
        self.queue = ["-isystem", self.kernel_headers(args.kernel_sdk), "-I", ROOT / "lib"]

    def kernel_headers(self, sdk):
        target = self.out / "kernel/ok/uapi"
        target.mkdir(parents=True)
        for name in QUEUE_HEADERS:
            shutil.copyfile(sdk / "include/ok/uapi" / name, target / name)
        return self.out / "kernel"

    def tool(self, name):
        return self.cc.with_name(self.cc.name[:-3] + name)

    def compile(self, source, obj, extra=()):
        cpp = source.suffix == ".cpp"
        flags = self.cxx_headers if cpp else ["-std=gnu11"]
        self.log.run([self.cxx if cpp else self.cc, *self.common, *flags, *self.c_headers,
                      "-I", self.include, *extra, "-c", source, "-o", obj], self.out)
        return obj

    def archive(self, name, objects):
        self.log.run([self.tool("ar"), "rcsD", self.lib / ("lib" + name + ".a"), *objects], self.out)

    def vendor(self, pace):
        vendor = pace / "src/crypto/vendor"
        flags = ["-DBLAKE3_NO_" + cpu for cpu in ("SSE2", "SSE41", "AVX2", "AVX512")]
        flags.append("-DBLAKE3_USE_NEON=0")
        names = ("blake3/blake3", "blake3/blake3_dispatch", "blake3/blake3_portable", "bearssl/modpow")
        return [self.compile(vendor / (n + ".c"), self.out / (Path(n).name + ".o"), flags) for n in names]

    def headers(self, pace):
        public = self.include / "pace"
        public.mkdir()
        for name in [*MODULES, "gateway", "version", "pace"]:
            header = pace / "include/pace" / (name + ".hpp")
            if header.is_file():
                shutil.copyfile(header, public / header.name)
            if header.with_suffix("").is_dir():
                shutil.copytree(header.with_suffix(""), public / name)
        (self.sdk / "pace.flags").write_text("\n".join(["-std=c++20", *PLATFORM, *self.defines]) + "\n")

    def library(self, pace):
        self.headers(pace)
        for module, names in MODULES.items():
            objects = self.vendor(pace) if module == "crypto" else []
            private = {
                "crypto": ['-DPACE_CA_BUNDLE="/var/pkg/store/pace/cur/files/ssl/cert.pem"'],
                "tls": ["-DPACE_TLS_ZLIB", "-DPACE_TLS_CERTIFICATE_CODECS=1"],
                "dns_encrypted": ["-DPACE_DOH_HTTP2"],
            }.get(module, [])
            for name in names.split():
                source = (pace / "src" / module / (name + ".cpp")).resolve()
                obj = self.out / ("_".join(source.relative_to(pace / "src").with_suffix(".o").parts))
                queue = self.queue if name == "poller_obfuscation" else []
                objects.append(self.compile(source, obj, [*self.defines, *private, *queue, "-I", pace / "src"]))
            if module == "runtime" and self.arch in RUNTIME_ARCHES:
                objects.append(self.compile(RUNTIME, self.out / "atomic.o"))
            self.archive("pace_" + module, objects)

    def link(self, objects, target):
        crt = []
        for suffix in ("begin", "end"):
            crt.append(self.compile(SOURCES / "cxx_crt.c", self.out / ("crt" + suffix + ".o"),
                                    ["-DCXX_CRT_" + suffix.upper(), "-fno-asynchronous-unwind-tables",
                                     "-fno-unwind-tables", "-fno-exceptions"]))
        if self.arch == "ppc":
            objects = [*objects, self.compile(SOURCES / "ppc_eabi.c", self.out / "ppc_eabi.o")]
        lib = self.usr / "lib"
        self.log.run([self.cxx, *self.abi, "-nostdlib", "-static", "-no-pie", "-Wl,--gc-sections,--build-id=none",
                      "-Wl,-z,max-page-size=4096", "-Wl,-z,noexecstack", "-s",
                      "-Wl,-Ttext-segment=" + hex(EXEC_BASE.get(self.arch, 0x40400000)),
                      lib / "crt1.o", lib / "crti.o", crt[0], *objects, "-Wl,-u,getentropy", "-Wl,--start-group",
                      *sorted(self.lib.glob("*.a")), *self.libraries, "-Wl,--end-group", crt[1],
                      lib / "crtn.o", "-o", target], self.out)
        mark_linux(target, self.arch)
        return inspect_static_elf(target.read_bytes(), self.arch)

    def openssl(self, source, jobs):
        import shlex
        from static_elf import ELF_PROFILES
        # Keep host paths out of buildinf.h and let Configure see a single driver.
        driver = source / "obfuscation-cc"
        # musl implements POSIX strerror_r, even with GNU extensions.
        flags = [self.cc, *self.common, "-U_GNU_SOURCE", "-D_BSD_SOURCE", "-D_XOPEN_SOURCE=700", *self.c_headers]
        driver.write_text("#!/bin/sh\nexec " + shlex.join(map(str, flags)) + ' "$@"\n')
        driver.chmod(0o755)
        width = 32 if ELF_PROFILES[self.arch][0] == 1 else 64
        self.log.run(["perl", "Configure", "--config=" + str(ROOT / "ports/openssl/obfuscation.conf"),
                      f"obfuscation{width}", "no-shared", "no-engine", "no-dso", "no-module", "no-tests",
                      "no-apps", "no-asm", "no-async", "threads", "--with-rand-seed=getrandom",
                      "--prefix=/usr", "--openssldir=/var/pkg/store/pace/cur/files/ssl", "CC=./obfuscation-cc",
                      "AR=" + str(self.tool("ar")), "RANLIB=" + str(self.tool("ranlib"))], source)
        self.log.run(["make", f"-j{jobs}", "build_libs"], source)
        for name in ("libssl.a", "libcrypto.a"):
            shutil.copyfile(source / name, self.lib / name)
        headers = self.include / "openssl"
        headers.mkdir()
        for path in (source / "include/openssl").glob("*.h"):
            shutil.copyfile(path, headers / path.name)

    def zlib(self, source):
        names = "adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil"
        for name in ("zlib.h", "zconf.h"):
            shutil.copyfile(source / name, self.include / name)
        self.archive("z", [self.compile(source / (n + ".c"), self.out / (n + ".o"), ["-DHAVE_UNISTD_H"])
                           for n in names.split()])

    def programs(self, sources):
        pace = sources["pace"]
        flags = [*self.defines, "-I", sources["tomlplusplus"] / "include", "-DPACED_INCLUDE_CLIENT"]
        objects = [self.compile(pace / "apps/paced" / (name + ".cpp"), self.out / (name + ".o"), flags)
                   for name in ("main", "observe")]
        objects.append(self.compile(pace / "examples/tutorial_http_client.cpp", self.out / "get.o",
                                    [*self.defines, "-Dmain=pace_get"]))
        return self.link(objects, self.out / "paced")

    def checks(self, sources):
        pace = sources["pace"]
        directory = self.out / "checks"
        (directory / "certs").mkdir(parents=True)
        for name in ("localhost.pem", "localhost-key.pem", "ca.pem"):
            shutil.copyfile(pace / "tests/certs" / name, directory / "certs" / name)
        flags = [*self.defines, "-I", pace / "src", "-I", pace / "tests", "-I", sources["doctest"],
                 '-DPACE_TEST_ROOT="/srv/pace"', '-DPACE_TEST_RESOURCE_PROFILE="throughput"', "-DPACE_CORE_ONLY_TESTS"]
        cases = ["support/main", "runtime/runtime_tests", "net/address_tests", "net/udp_tests", "net/network_tests"]
        files = [pace / "tests" / (case + ".cpp") for case in cases] + [ROOT / "tests/pace/guest.cpp"]
        objects = [self.compile(path, self.out / ("test_" + path.stem + ".o"), flags) for path in files]
        self.link(objects, directory / "pace-tests")
        model = self.compile(ROOT / "tests/pace/queue_model.cpp", self.out / "model.o",
                             [*self.defines, *self.queue, "-I", pace / "src"])
        self.link([model], directory / "queue-model")
        return {str(p.relative_to(directory)): ports.digest(p) for p in sorted(directory.rglob("*")) if p.is_file()}


def recipe_files():
    return {ROOT / name for name in (
        "tools/build_pace.py", "tools/build_libstdcxx.py", "tools/build_python.py", "tools/build_shared_musl_tests.py",
        "tools/release_paths.py", "tools/static_elf.py", "tools/ports.py", "tools/package_seed.py", "tools/oap.py",
        "tests/musl/shared/cxx_crt.c", "tests/musl/shared/ppc_eabi.c", "ports/cacert/NOTICE",
        "ports/python/runtime.c", "ports/libstdcxx/i386-alltypes.h", "ports/openssl/obfuscation.conf",
        "lib/eq/eq.h", "tests/pace/guest.cpp", "tests/pace/fairness.hpp", "tests/pace/queue_model.cpp")}


def write_sdk(sdk, path, roots=()):
    from release_paths import check_paths
    # The public headers alone exceed the store's entry limit.
    with tarfile.open(path, "w:xz", format=tarfile.GNU_FORMAT) as archive:
        for file in sorted(sdk.rglob("*")):
            if file.is_symlink():
                raise ValueError("unexpected SDK symlink")
            if file.is_file():
                info = tarfile.TarInfo(file.relative_to(sdk).as_posix())
                data = file.read_bytes()
                try:
                    check_paths(info.name, data, roots)
                except SystemExit as error:
                    raise ValueError(str(error)) from error
                info.size = len(data)
                archive.addfile(info, io.BytesIO(data))


def notices(sources, usr, gcc):
    files = {"pace/LICENSE.txt": sources["pace"] / "src/crypto/vendor/bearssl/LICENSE.txt",
             "pace/LICENSE-CC0": sources["pace"] / "src/crypto/vendor/blake3/LICENSE-CC0",
             "pace/content_hash.hpp": sources["pace"] / "src/gateway/content_hash.hpp",
             "cacert/NOTICE": ROOT / "ports/cacert/NOTICE", "musl/COPYRIGHT": usr / "share/licenses/musl/COPYRIGHT",
             "libstdcxx/COPYING3": gcc / "COPYING3", "libstdcxx/COPYING.RUNTIME": gcc / "COPYING.RUNTIME",
             "ObfuscationOS/LICENSE": ROOT / "LICENSE"}
    for name in package_seed.PACE_NOTICES:
        if name not in files:
            port, leaf = name.split("/")
            files[name] = sources[port] / leaf
    return files


def package(out, sdk, sources, licenses, arch, version, profile, archives, directories):
    tree = out / "tree"
    sample = sources["pace"] / "apps/paced"
    files = {"bin/paced": out / "paced", "ssl/cert.pem": sources["cacert"],
             "share/pace/static.toml": sample / "static.toml", "share/pace/public/index.html": sample / "public/index.html",
             **{"share/licenses/" + key: path for key, path in licenses.items()}}
    for name, source in files.items():
        path = tree / name
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, path)
        path.chmod(0o755 if name == "bin/paced" else 0o644)
    (tree / "bin/pace-get").symlink_to("paced")
    # A compressed byte stream can contain accidental drive paths in OAP's text audit.
    archive = out / "sdk.tar.xz"
    write_sdk(sdk, archive, [out, *directories, *package_seed.profile_roots(profile)])
    encoded = tree / "share/pace/sdk.tar.xz.b64"
    encoded.write_bytes(base64.b64encode(archive.read_bytes()))
    encoded.chmod(0o644)
    for directory in tree.rglob("*"):
        if directory.is_dir():
            directory.chmod(0o755)
    exports = ["bin/pace-get", "bin/paced"]
    blob = oap.pack("pace", version, arch, "store", tree, exports, "PACE gateway, HTTP client and C++20 libraries")
    oap.admit_bytes("package", blob)
    path = out / "packages" / oap.package_filename("pace", version)
    path.parent.mkdir()
    path.write_bytes(blob)
    record = package_seed.producer(path, profile, archives, *directories)
    oap.check_producer(path.name, blob, record)
    return {"file": path.relative_to(out).as_posix(), "sha256": ports.digest(path), "bytes": len(blob),
            "exports": exports, "producer": record}


def build_package(args):
    descriptors = ports.load()
    archives = {name: descriptors[name]["sha256"] for name in ports.order(descriptors, ["pace"])}
    port = descriptors["pace"]
    out = new_directory(args.out)
    commands = []
    env = ports.clean_env()
    for name in ("CXX", "CXXFLAGS", "AR", "RANLIB", "LD", "OPENSSL_LOCAL_CONFIG_DIR"):
        env.pop(name, None)
    log = Log(out / "build.log", commands, env)
    manifest = {"schema_version": 1, "name": "pace-package", "version": port["version"], "architecture": args.arch,
                "mode": args.mode, "archives": archives, "inputs": ports.source_hashes(recipe_files(), archives),
                "shared_manifest_sha256": args.shared_manifest_sha256, "libstdcxx_manifest_sha256": args.libstdcxx_manifest_sha256,
                "backend": "obfuscation", "commands": commands, "executed": False, "status": "building"}
    try:
        build = Build(args, out, descriptors, log)
        manifest["compiler"] = {"path": str(build.cxx), "sha256": ports.digest(build.cxx)}
        manifest["abi_flags"] = build.abi
        manifest["kernel_headers"] = {name: ports.digest(out / "kernel/ok/uapi" / name) for name in QUEUE_HEADERS}
        sources = {name: unpack(descriptors[name], args.archives, out) for name in archives
                   if name not in ("musl", "libstdcxx")}
        apply_series(sources["pace"], port, log)
        build.zlib(sources["zlib"])
        build.openssl(sources["openssl"], args.jobs)
        build.library(sources["pace"])
        manifest["elf"] = build.programs(sources)
        manifest["checks"] = build.checks(sources)
        gcc = args.libstdcxx_build / "work/source" / ("gcc-" + descriptors["libstdcxx"]["version"])
        manifest["package"] = package(out, build.sdk, sources, notices(sources, build.usr, gcc), args.arch,
                                      port["version"], {"prefix_maps": build.maps}, archives, args.archives)
        manifest["sdk_sha256"] = ports.digest(out / "sdk.tar.xz")
        manifest["status"] = "built-not-executed"
    except (ValueError, OSError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        manifest["status"], manifest["failure"] = "build-failed", str(exc)
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=oap.ARCHES, required=True)
    parser.add_argument("--mode", choices=("debug", "release"), required=True)
    parser.add_argument("--archives", type=Path, action="append", required=True)
    for option in ("shared", "libstdcxx"):
        parser.add_argument("--" + option + "-build", type=Path, required=True)
        parser.add_argument("--" + option + "-manifest-sha256", required=True)
    parser.add_argument("--kernel-sdk", type=Path, required=True, help="exported SDK with the event queue's header")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--jobs", choices=range(1, 33), metavar="N", type=int, default=1)
    result = build_package(parser.parse_args())["package"]
    print(f"{result['file']} ({result['bytes']} bytes)")


if __name__ == "__main__":
    main()
