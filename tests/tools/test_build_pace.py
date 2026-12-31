"""Hosted PACE port and package checks. PACE_ARCHIVES enables the pinned-source tests."""
import argparse
import base64
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "scripts")]

import build_pace as pace  # noqa: E402
import oap  # noqa: E402
import package_seed  # noqa: E402
import ports  # noqa: E402
import test_store_package as guest  # noqa: E402


class PaceTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.ports = {p.parent.name: json.loads(p.read_bytes()) for p in (ROOT / "ports").glob("*/port.json")}
        self.port = self.ports["pace"]
        self.pins = {name: self.ports[name]["sha256"] for name in ports.order(self.ports, ["pace"])}

    def test_inventory(self):
        self.assertEqual(ports.validate({name: self.ports[name] for name in self.pins}), [])
        self.assertEqual(set(self.pins), set("pace musl libstdcxx zlib openssl cacert doctest tomlplusplus".split()))
        self.assertEqual(self.port["version"], "1.3.11")
        self.assertEqual(self.pins["pace"], "fbc738b4c51326af98248eafe018873362a056768ac2af0ed4e6ddd4f70389cd")
        self.assertEqual(self.port["build"]["patches"],
                         sorted(str(p.relative_to(pace.PORT)) for p in (pace.PORT / "patches").glob("*.patch")))
        self.assertEqual(set(oap.ARCHES), ports.PROFILES)
        self.assertIn("-D__OBFUSCATIONOS__=1", pace.PLATFORM)
        self.assertIn("-U__linux__", pace.PLATFORM)

    def test_i386_libstdcxx_types(self):
        shim = pace.build_libstdcxx.i386_headers(self.work / "headers")
        musl = self.work / "musl/bits"
        musl.mkdir(parents=True)
        (musl / "alltypes.h").write_text("""
#if defined(__NEED_size_t) && !defined(__DEFINED_size_t)
typedef unsigned int size_t;
#endif
#if defined(__NEED_ptrdiff_t) && !defined(__DEFINED_ptrdiff_t)
typedef int ptrdiff_t;
#endif
""")
        source = """
#define __NEED_size_t
#include <bits/alltypes.h>
#define __NEED_ptrdiff_t
#include <bits/alltypes.h>
static_assert(__is_same(size_t, __SIZE_TYPE__));
static_assert(__is_same(ptrdiff_t, __PTRDIFF_TYPE__));
"""
        args = ["g++", "-nostdinc", "-fsyntax-only", "-x", "c++", "-U__SIZE_TYPE__", "-D__SIZE_TYPE__=unsigned long",
                "-U__PTRDIFF_TYPE__", "-D__PTRDIFF_TYPE__=long"]
        for include, success in (([], False), (["-I", shim], True)):
            run = subprocess.run([*args, *include, "-I", musl.parent, "-"], input=source, text=True, capture_output=True)
            self.assertEqual(run.returncode == 0, success, run.stderr)

    def test_missing_or_wrong_archive(self):
        for port in (self.port, self.ports["cacert"]):
            with self.assertRaisesRegex(ValueError, "missing offline"):
                pace.unpack(port, [self.work], self.work)
            directory = self.work / port["name"]
            directory.mkdir()
            (directory / port["archive"]).write_bytes(b"wrong")
            with self.assertRaisesRegex(ValueError, "checksum|digest"):
                pace.unpack(port, [directory], self.work)

    def test_reject_different_libstdcxx(self):
        args = argparse.Namespace(arch="mips", mode="release", shared_build=self.work,
                                  libstdcxx_build=self.work, shared_manifest_sha256="a", libstdcxx_manifest_sha256="b")
        for mode, pin in (("debug", self.pins["libstdcxx"]), ("release", "0" * 64)):
            with patch.object(pace, "admit_shared"), patch.object(pace.build_libstdcxx, "admit",
                                                                  return_value={"mode": mode, "archive_sha256": pin}):
                with self.assertRaisesRegex(ValueError, "mode or port pin"):
                    pace.Build(args, self.work, self.ports, None)

    def test_package_and_catalogue(self):
        out = self.work
        sdk = out / "sdk"
        sdk.mkdir()
        (out / "paced").write_bytes(b"program")
        sample = out / "apps/paced"
        (sample / "public").mkdir(parents=True)
        (sample / "static.toml").write_text("example")
        (sample / "public/index.html").write_text("index")
        ca = out / "roots"
        ca.write_bytes(b"CA")
        sources = {"pace": out, "cacert": ca}
        roots = [Path("/opt/build") / name for name in ("musl", "libstdcxx", "toolchain")]
        profile = {"prefix_maps": [f"-ffile-prefix-map={root}=/build/{i}" for i, root in enumerate(roots)]}
        with patch.object(ports, "load", return_value=self.ports):
            for root in roots:
                with self.subTest(root=root):
                    trial = out / root.name
                    trial.mkdir()
                    (trial / "paced").write_bytes(b"program")
                    (sdk / "pace.flags").write_text(f"-I{root}/include")
                    with self.assertRaisesRegex(ValueError, "build directory path"):
                        pace.package(trial, sdk, sources, dict.fromkeys(package_seed.PACE_NOTICES, ca),
                                     "mips", self.port["version"], profile, self.pins, [out])
            (sdk / "pace.flags").write_text("test")
            record = pace.package(out, sdk, sources, dict.fromkeys(package_seed.PACE_NOTICES, ca),
                                  "mips", self.port["version"], profile, self.pins, [out])
            path = out / record["file"]
            entries = {e["path"]: e for e in guest.admit(path, "mips")["entries"]}
            self.assertEqual(entries["bin/pace-get"]["target"], "paced")
            self.assertEqual(entries["ssl/cert.pem"]["data"], b"CA")
            self.assertFalse(any(key.endswith("-key.pem") for key in entries))
            data = base64.b64decode(entries["share/pace/sdk.tar.xz.b64"]["data"], validate=True)
            with tarfile.open(fileobj=io.BytesIO(data)) as tar:
                self.assertEqual(tar.extractfile("pace.flags").read(), b"test")
            os.utime(sdk / "pace.flags", (10000, 10000))
            pace.write_sdk(sdk, out / "two.xz")
            self.assertEqual(data, (out / "two.xz").read_bytes())
            (sdk / "pace.flags").write_text(str(out))
            with self.assertRaisesRegex(ValueError, "build directory path"):
                pace.write_sdk(sdk, out / "leak.xz", [out])
            secret = bytes(range(32))
            public = oap.public_key(secret)
            oap.write_index(path.parent, "mips", 1, secret)
            policy = out / "keys.json"
            policy.write_text(json.dumps({"primary": [hashlib.sha256(public).hexdigest()], "rotation": []}))
            item = dict(record["producer"])
            with patch.object(package_seed, "KEYS", policy):
                seed = package_seed.inspect(path.parent, [public.hex()], "mips",
                                            {"track": "dev", "minimum_abi": "1", "packages": {path.name: item}})
                self.assertEqual(seed["sources"]["ports"], sorted(self.pins))
                with patch.dict(item["notices"], {"pace/LICENSE": "0" * 64}):
                    with self.assertRaisesRegex(ValueError, "producer differs from package recipe"):
                        package_seed.inspect(path.parent, [public.hex()], "mips",
                                             {"track": "dev", "minimum_abi": "1", "packages": {path.name: item}})
            item.pop("build_roots")
            catalogue = {"packages": {path.name: item}, "track": "dev", "minimum_abi": "1"}
            inventory = package_seed.source_inventory(catalogue)
            self.assertIn("ports/pace/" + self.port["build"]["patches"][0], inventory["inputs"])
            item["notices"].pop("openssl/LICENSE.txt")
            with self.assertRaisesRegex(ValueError, "notice"):
                package_seed.source_inventory(catalogue)
        checks = {}
        for name in ("pace-tests", "certs/ca.pem", "certs/localhost.pem", "certs/localhost-key.pem"):
            fixture = out / "checks" / name
            fixture.parent.mkdir(parents=True, exist_ok=True)
            fixture.write_bytes(b"test")
            checks[name] = ports.digest(fixture)
        (out / "manifest.json").write_text(json.dumps({"checks": checks, "package": record}))
        self.assertEqual(len(guest.pace_files(path)), 4)
        fixture.write_bytes(b"altered")
        with self.assertRaisesRegex(ValueError, "changed PACE fixture"):
            guest.pace_files(path)

    def test_no_empty_guest_selection(self):
        g = Mock()
        g.run.return_value = "configuration OK\nHello from /PACE\n[doctest] Status: SUCCESS!\n"
        with self.assertRaisesRegex(RuntimeError, "one passing PACE case"):
            guest.pace(g, False)

    @unittest.skipUnless(os.environ.get("PACE_ARCHIVES"), "set PACE_ARCHIVES to colon-separated offline directories")
    def test_series(self):
        directories = [Path(path) for path in os.environ["PACE_ARCHIVES"].split(os.pathsep)]
        source = pace.unpack(self.port, directories, self.work)
        self.assertEqual(self.credit(source), 1)
        windows = self.preprocess(source / "src/net/net.cpp", "_WIN32")
        pace.apply_series(source, self.port, pace.Log(self.work / "patch.log", [], ports.clean_env()))
        self.assertEqual(self.credit(source), 0)
        self.assertEqual(self.preprocess(source / "src/net/net.cpp", "_WIN32"), windows)
        for platform in ("__linux__", "__APPLE__", "__FreeBSD__", "_WIN32"):
            for file in ("include/pace/runtime/io_backend.hpp", "src/runtime/poller.cpp"):
                with self.subTest(platform=platform, file=file):
                    selected = self.preprocess(source / file, platform)
                    self.assertNotIn("obfuscation", selected)
        if sys.platform == "linux":
            self.client_output(source)
            self.queue_model(source)
        selected = [(source / "src" / module / (name + ".cpp")).resolve()
                    for module, names in pace.MODULES.items() for name in names.split()]
        expected = [path for module in [*pace.MODULES, "gateway"] for path in (source / "src" / module).rglob("*.cpp")
                    if path.name != "poller_native.cpp"]  # epoll, kqueue and WSAPoll
        self.assertCountEqual(selected, expected)
        header = source / "include/pace/runtime/requirements.hpp"
        result = subprocess.run(["g++", "-std=c++20", "-E", "-D__OBFUSCATIONOS__", "-D__linux__", header],
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        self.assertIn(b"Select only one PACE platform", result.stderr)
        for name in ("openssl", "tomlplusplus", "doctest", "zlib", "cacert"):
            pace.unpack(self.ports[name], directories, self.work)

    def preprocess(self, path, platform):
        # Select the platform branches without requiring foreign system headers.
        code = "\n".join(line for line in path.read_text().splitlines()
                         if not line.startswith(("#include", "#pragma once")))
        return subprocess.check_output(["g++", "-E", "-P", "-x", "c++", "-U__linux__", "-D" + platform, "-"],
                                       input=code, text=True)

    def client_output(self, source):
        # Exercise the client's buffered write without needing a listener.
        text = (source / "examples/tutorial_http_client.cpp").read_text()
        output = text[text.index("    std::cout << response.body"):text.index("    client.close();")]
        program = self.work / "output"
        code = """#include <iostream>
#include <stdexcept>
int main() try
{
    struct { const char* body = "body"; } response;
""" + output + "} catch (const std::exception&) { return 1; }"
        subprocess.run(["g++", "-std=c++20", "-x", "c++", "-", "-o", program], input=code, text=True, check=True)
        self.assertEqual(subprocess.check_output([program]), b"body")
        with open("/dev/full", "wb") as full:
            self.assertEqual(subprocess.run([program], stdout=full).returncode, 1)
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, "wb") as pipe:
            self.assertEqual(subprocess.run([program], stdout=pipe, restore_signals=False).returncode, 1)

    def queue_model(self, source):
        sdk = os.environ.get("OK_TEST_KERNEL_SDK")
        if not sdk:
            print("no OK_TEST_KERNEL_SDK: event queue model skipped")
            return
        runtime = "cancellation io_context io_context_cancellation io_context_io io_context_timers remote " \
                  "poller poller_iocp poller_uring"
        files = [source / "src/runtime" / (name + ".cpp") for name in runtime.split()]
        headers = self.work / "kernel/ok/uapi"
        headers.mkdir(parents=True)
        for name in pace.QUEUE_HEADERS:
            (headers / name).write_bytes((Path(sdk) / "include/ok/uapi" / name).read_bytes())
        program = self.work / "queue-model"
        subprocess.run(["g++", "-std=c++20", "-pthread", *pace.PLATFORM, "-I", source / "include", "-I", source / "src",
                        "-I", self.work / "kernel", "-I", ROOT / "lib", *files, ROOT / "tests/pace/queue_model.cpp",
                        "-o", program], check=True)
        subprocess.run([program], check=True, timeout=10)

    def credit(self, source):
        # Execute the actual slice selection with ILP32 narrowing on a 64-bit host.
        text = (source / "src/quic/core/streams.cpp").read_text()
        body = text[text.index("    const auto room = std::min<std::uint64_t>"):
                    text.index("    const bool finished = fin && head.size()")]
        probe = self.work / "credit.cpp"
        probe.write_text("""#include <algorithm>
#include <span>
#include <cstdint>
#include <limits>
int main()
{
    using U = std::uint64_t;
    constexpr U large = U(1) << 32;
    struct { U send_limit = large, total = 0, acknowledged = 0; } s;
    struct Config { U connection_window = large, stream_window = large; } config;
    struct Owner { Config* config; } owner{&config};
    struct { Owner* owner; struct { U max_data = large; } remote; U total_sent = 0, buffered_send = 0; } c{&owner};
    char buf[9];
    std::span<char> first(buf), second(buf);
""" + body.replace("std::size_t", "std::uint32_t") + "return head.size() + tail.size() == 18 ? 0 : 1; }")
        subprocess.run(["g++", "-std=c++20", probe, "-o", self.work / "credit"], check=True)
        return subprocess.run([self.work / "credit"]).returncode


if __name__ == "__main__":
    unittest.main()
