"""Hosted recipe and package checks using small, local source archives (scope=model)."""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "scripts")]

import build_store as store  # noqa: E402
import build_release as release  # noqa: E402
import okpkg  # noqa: E402
import package_seed  # noqa: E402
import ports  # noqa: E402
import test_store_package as guest  # noqa: E402


class StoreTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.out = self.work / "out"
        self.ports = ports.load()
        self.args = argparse.Namespace(out=self.out, archives=self.work, name="sqlite", arch="x86_64",
                                       mode="release", musl_build=self.work, toolchain=self.work,
                                       ppc_clang=None, softfp_build=None, softfp_manifest_sha256=None)
        (self.work / "manifest.json").write_text("{}")
        notice = self.work / "sysroot/usr/share/licenses/musl/COPYRIGHT"
        notice.parent.mkdir(parents=True)
        notice.write_text("musl")
        self.archive("musl", {"COPYRIGHT": "musl"})
        self.args.name = "sqlite"
        self.sysroot = {"mode": "release", "tool_sha256": {"gcc": "compiler"},
                        "archive_sha256": self.ports["musl"]["sha256"]}
        tools = {"linux_target": "x86_64-linux-musl", "bindir": "/usr/bin", "triple": "x86_64-linux-gnu",
                 "tool_sha256": {"gcc": "compiler"}}
        profile = {"arch": "x86_64", "mode": "release", "elf_abi_version": 0,
                   "prefix_maps": [f"-ffile-prefix-map={self.out}=/usr/src/build"]}
        init = store.Build.__init__

        def hosted(builder, out, profile, prefix, cc, log):
            log.env["PATH"] = os.environ["PATH"]
            init(builder, out, profile, "", ["gcc", "-no-pie", *profile["prefix_maps"]], log)

        for mock in (patch.object(ports, "load", return_value=self.ports),
                     patch.object(store, "admit_musl_build", return_value=self.sysroot),
                     patch.object(ports, "fallback_toolchain", return_value=tools),
                     patch.object(ports, "driver_profile", return_value=profile),
                     patch.object(store.Build, "__init__", hosted)):
            mock.start()
            self.addCleanup(mock.stop)

    def archive(self, name, members):
        self.args.name = name
        port = self.ports[name]
        path = self.work / port["archive"]
        with tarfile.open(path, "w:gz") as tar:
            for member, source in members.items():
                item = tarfile.TarInfo(path.name.split(".tar.")[0] + "/" + member)
                item.mode = 0o755 if member == "configure" else 0o644
                item.size = len(source.encode())
                tar.addfile(item, io.BytesIO(source.encode()))
        port["sha256"] = ports.digest(path)
        return path

    def checked(self):
        manifest = store.build(self.args)
        self.assertEqual(manifest, json.loads((self.out / "manifest.json").read_text()))
        self.assertEqual(manifest["status"], "built-not-executed")
        self.assertFalse(manifest["executed"])
        path = self.out / manifest["package"]["file"]
        self.assertEqual(ports.digest(path), manifest["package"]["sha256"])
        producer = manifest["package"]["producer"]
        self.assertEqual(producer["ports"], manifest["archives"])
        self.assertEqual(producer["recipe_sha256"], ports.digest(ROOT / "tools/build_store.py"))
        self.assertEqual(set(producer["build_roots"]), {str(self.out), str(self.work)})
        okpkg.check_producer(path.name, path.read_bytes(), producer)
        notices = release.licences(self.work, {name: self.ports[name] for name in producer["ports"]})
        release.package_notices({"packages": {path.name: producer}}, notices)
        secret = bytes(range(32))
        okpkg.write_index(path.parent, self.args.arch, 1, secret)
        rows = okpkg.verify_repo(path.parent, okpkg.public_key(secret))
        self.assertEqual([row["name"] for row in rows], [self.args.name])
        with self.assertRaises(ValueError):
            guest.admit(path, "ppc")
        info = guest.admit(path, self.args.arch)
        entries = {e["path"]: e for e in info["entries"]}
        self.assertEqual(entries["share/licenses/musl/COPYRIGHT"]["data"], b"musl")
        for export in info["exports"]:
            self.assertEqual(entries[export]["mode"], 0o755)
            self.assertEqual(manifest["elf"][export[4:]]["type"], "ET_EXEC")
        return entries

    def test_profiles_and_pins(self):
        self.assertEqual(set(store.ARCH_TRIPLES), set(okpkg.ARCHES))
        self.assertEqual(set(store.RECIPES), set(guest.CHECKS))
        for name in ports.order(self.ports, list(store.RECIPES)):
            if name == "musl":
                continue
            port = self.ports[name]
            self.assertEqual(port["build"]["builder"], "tools/build_store.py")
            if name in store.RECIPES:
                self.assertIn("musl", port["depends"])
            self.assertTrue(port["url"].startswith("https://"))
            self.assertRegex(port["sha256"], "^[0-9a-f]{64}$")

    def test_guest_requires_output_beyond_the_echo(self):
        console = Mock()
        console.run.return_value = "print(42)\r\n42\noksh> "
        guest.result_lines(console, "print(42)", "42")
        console.run.return_value = "print(42)\r\noksh> "
        with self.assertRaises(RuntimeError):
            guest.result_lines(console, "print(42)", "42")

    def test_guest_verify_matches_one_record(self):
        passed = "OK_PKG_VERIFY name=lua version=5.4.9 checked=8 result=ok"
        guest.verify_record(passed + "\r\n", "lua", "5.4.9")
        mixed = passed.replace("result=ok", "result=fail") + "\n" + passed.replace("name=lua", "name=other")
        with self.assertRaises(RuntimeError):
            guest.verify_record(mixed, "lua", "5.4.9")

    def sqlite_sources(self):
        self.archive("sqlite", {
            "sqlite3.h": "/* The author disclaims copyright */\n/* file:/home/fred/data.db */\nint answer(void);",
            "sqlite3ext.h": "extension",
            "sqlite3.c": "#ifndef SQLITE_OMIT_LOAD_EXTENSION\n#error loader\n#endif\nint answer(void){return 42;}",
            "shell.c": '#include "sqlite3.h"\nint main(void){return answer()!=42;}'})

    def test_sqlite(self):
        self.sqlite_sources()
        files = self.checked()
        self.assertTrue(files["lib/libsqlite3.a"]["data"].startswith(b"!<arch>"))
        self.assertEqual(files["include/sqlite3ext.h"]["data"], b"extension")
        self.assertIn(b"file:/var/db/data.db", files["include/sqlite3.h"]["data"])
        self.assertIn(b"disclaims copyright", files["share/licenses/sqlite/NOTICE"]["data"])
        subprocess.run([self.out / "tree/bin/sqlite3"], check=True)

    def test_sqlite_rejects_wrong_musl_pin_and_truncated_notice(self):
        self.sqlite_sources()
        self.sysroot["archive_sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "builder archives"):
            store.build(self.args)
        with self.assertRaisesRegex(ValueError, "public domain notice"):
            store.sqlite_notice(b"/* disclaims copyright")

    def lua_sources(self):
        main = '#include "lua.h"\nint main(void){return answer()!=42;}'
        self.archive("lua", {
            "src/lua.c": main, "src/luac.c": main, "src/lua.h": "int answer(void);",
            "src/lapi.c": "#if !defined(LUA_USE_POSIX) || defined(LUA_USE_LINUX)\n#error flags\n#endif\n"
                          "int answer(void){return 42;}",
            "src/lauxlib.h": "", "src/lualib.h": "", "src/luaconf.h": "", "src/lua.hpp": "",
            "doc/readme.html": "MIT"})

    def test_lua(self):
        self.lua_sources()
        files = self.checked()
        self.assertEqual(files["share/licenses/lua/readme.html"]["data"], b"MIT")
        library = self.out / "tree/lib/liblua.a"
        self.assertEqual(subprocess.check_output(["ar", "t", library]), b"lapi.o\n")
        for program in ("lua", "luac"):
            subprocess.run([self.out / "tree/bin" / program], check=True)

    def test_package_notice_must_match_even_with_a_new_hash(self):
        self.lua_sources()
        item = store.build(self.args)["package"]
        package = self.out / item["file"]
        # Change the packaged readme and refresh the envelope hash only.
        tree = self.out / "tree"
        readme = tree / "share/licenses/lua/readme.html"
        for data in (b"unrelated", b""):
            readme.write_bytes(data)
            blob = okpkg.pack("lua", self.ports["lua"]["version"], self.args.arch, "store", tree,
                              item["exports"], store.RECIPES["lua"].summary)
            updated = {**item["producer"], "sha256": hashlib.sha256(blob).hexdigest()}
            with self.subTest(data=data), self.assertRaises(ValueError):
                okpkg.check_producer(package.name, blob, updated)

    def nano_sources(self):
        self.archive("ncurses", {"configure": r"""#!/bin/sh
set -eu
mkdir include
printf 'all:\n\t@true\n' > include/Makefile
case "$*" in
    *--host=*)
        mkdir ncurses lib
        echo "$*" | grep -q -- '--with-default-terminfo-dir=/var/pkg/store/nano/cur/files/share/terminfo'
        printf 'all:\n\tar rcs ../lib/libncursesw.a\n' > ncurses/Makefile ;;
    *)
        mkdir progs
        printf 'tic:\n\tln -s ../compiler tic\n' > progs/Makefile
        cat > compiler <<'SH'
#!/bin/sh
set -eu
test "$4" = vt100,xterm,xterm-256color
for term in vt100 xterm xterm-256color; do
    dir=$2/$(echo "$term" | cut -c1)
    mkdir -p "$dir"
    printf '\032\001' > "$dir/$term"
done
SH
        chmod +x compiler ;;
esac
""", "misc/terminfo.src": "", "COPYING": "X11"})
        self.archive("nano", {"configure": r"""#!/bin/sh
set -eu
echo "$*" | grep -q -- '--disable-maintainer-mode'
mkdir lib src
printf 'all:\n\t@touch ready\n' > lib/Makefile
printf '#ifdef __linux__\n#error Linux VT headers unavailable\n#endif\nint main(void){return 0;}\n' > src/main.c
echo "CC=$CC" > src/Makefile
printf 'all: ../lib/ready\n\ttest -f "$(LIBS)"\n\t$(CC) $(CPPFLAGS) -static main.c $(LIBS) -o nano\n' >> src/Makefile
""", "COPYING": "GPL", "AUTHORS": "authors"})

    def test_nano(self):
        self.nano_sources()
        files = self.checked()
        self.assertEqual(files["share/licenses/nano/COPYING"]["data"], b"GPL")
        self.assertEqual(files["share/licenses/ncurses/COPYING"]["data"], b"X11")
        for term in ("vt100", "xterm", "xterm-256color"):
            self.assertIn(f"share/terminfo/{term[0]}/{term}", files)

    def test_entropy_requires_complete_trusted_read(self):
        header = self.work / "mbedtls/entropy.h"
        header.parent.mkdir()
        header.write_text("#define MBEDTLS_ERR_ENTROPY_SOURCE_FAILED -1\n")
        main = ROOT / "tests/store/entropy.c"
        exe = self.work / "poll"
        subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", "-Dgetrandom=model_random", "-I", self.work,
                        store.TLS_DIR / "store_entropy.c", main, "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=5)

    def test_bad_bundle_before_compilation(self):
        port = self.ports["cacert"]
        (self.work / port["archive"]).write_bytes(b"other roots")
        self.archive("mbedtls", {})
        with self.assertRaisesRegex(ValueError, "CA bundle checksum"):
            store.build(self.args)
        self.assertFalse((self.out / "cc").exists())

    def tls_sources(self):
        port = self.ports["cacert"]
        bundle = self.work / port["archive"]
        bundle.write_bytes(b"model roots")
        port["sha256"] = ports.digest(bundle)
        self.archive("mbedtls", {
            "library/Makefile": "static:\n\t$(CC) $(CFLAGS) -c test.c -o test.o\n"
                                "\tfor lib in mbedtls mbedx509 mbedcrypto; do $(AR) $(ARFLAGS) lib$$lib.a test.o; done\n",
            "library/test.c": "#include MBEDTLS_USER_CONFIG_FILE\n#ifndef MBEDTLS_NO_PLATFORM_ENTROPY\n#error config\n#endif",
            "include/mbedtls/ctr_drbg.h": "", "include/mbedtls/net_sockets.h": "", "include/mbedtls/x509_crt.h": "",
            "include/mbedtls/entropy.h": "#include MBEDTLS_USER_CONFIG_FILE\n#define MBEDTLS_ERR_ENTROPY_SOURCE_FAILED -1",
            "include/mbedtls/ssl.h": (ROOT / "tests/store/tls_model.h").read_text(),
            "include/psa/crypto.h": "", "LICENSE": "Apache", "3rdparty/component/LICENSE": "component"})

    def test_https_fetch(self):
        self.tls_sources()
        bundle = self.work / self.ports["cacert"]["archive"]
        files = self.checked()
        self.assertEqual(files["share/cacert.pem"]["data"], bundle.read_bytes())
        self.assertEqual(files["share/licenses/mbedtls/LICENSE"]["data"], b"Apache")
        self.assertIn("share/licenses/component/LICENSE", files)
        with tarfile.open(self.out / "tree/include/headers.tar") as headers:
            self.assertIn("store_config.h", headers.getnames())
            self.assertIn("psa/crypto.h", headers.getnames())
        for name in ("mbedtls", "mbedx509", "mbedcrypto"):
            self.assertIn(f"lib/lib{name}.a", files)
        fetch = self.out / "tree/bin/https-fetch"
        output = self.work / "body"
        url = "https://store.example/pkg"
        request = "GET /pkg HTTP/1.1\r\nHost: store.example:443\r\nConnection: close\r\n\r\n"
        good = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nbody"
        eof = "HTTP/1.1 200 OK\r\n\r\nbody"

        def run(*args, code=0, **env):
            result = subprocess.run([fetch, *args], capture_output=True, env={"REQUEST": request, "REPLY": good, **env})
            self.assertEqual(result.returncode, code, result.stderr)

        run("--check")
        run("--check", BAD_CA="1", code=1)
        for bad in ("http://store.example", "https://user@store.example", "https://127.0.0.1/",
                    "https://store.example/a\r\nb", "https://store.example:0/"):
            run(bad, output, code=2)
        run(url, output)
        self.assertEqual(output.read_bytes(), b"body")
        run("https://store.example:8443/pkg", output, REQUEST=request.replace(":443", ":8443"),
            REPLY="HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nok\r\n0\r\n\r\n")
        self.assertEqual(output.read_bytes(), b"ok")
        for failure in ({"BAD_CA": "1"}, {"UNTRUSTED": "1"}, {"HANDSHAKE_FAIL": "1"}, {"REPLY": good[:-1]},
                        {"REPLY": good.replace("200", "404")}, {"REPLY": eof}):
            run(url, output, code=1, **failure)
            self.assertEqual(output.read_bytes(), b"ok")
            self.assertFalse(list(self.work.glob("body.*")))
        run(url, output, REPLY=eof, NOTIFY="1")
        self.assertEqual(output.read_bytes(), b"body")

    def test_signed_store_and_release_sources(self):
        self.sqlite_sources()
        self.lua_sources()
        self.nano_sources()
        self.tls_sources()
        self.args.name, self.args.track, self.args.minimum_abi = "all", "test", "test-1"
        report = store.build_all(self.args)
        self.assertEqual(report, json.loads((self.out / "report.json").read_bytes()))
        self.assertEqual(report["status"], "built-not-executed")
        self.assertEqual(set(report["packages"]), set(store.RECIPES))
        self.assertNotIn("build_roots", json.dumps(report))
        repo = self.out / "packages"
        path = self.out / "catalogue.json"
        catalogue = json.loads(path.read_bytes())
        packages = catalogue["packages"]
        public = okpkg.keygen(self.work / "key")
        policy = self.work / "keys.json"
        policy.write_text(json.dumps({"primary": [hashlib.sha256(public).hexdigest()], "rotation": []}))
        okpkg.unsigned_index(repo, self.args.arch, 9)
        key = self.work / "key/signing.key"
        for filename, item in packages.items():
            blob = (repo / filename).read_bytes()
            info = okpkg.parse(blob)
            name = info["name"]
            self.assertEqual(item["license"], self.ports[name]["license"])
            self.assertEqual(set(item["ports"]), set(ports.order(self.ports, [name])))
            self.assertEqual(item["sha256"], report["packages"][name]["sha256"])
            for field in ("recipe", "recipe_sha256", "license", "ports", "notices", "build_roots", "sha256"):
                with self.subTest(name=name, missing=field), patch.dict(item), self.assertRaises(ValueError):
                    del item[field]
                    okpkg.check_producer(filename, blob, item)
            for field in ("recipe", "recipe_sha256", "license"):
                with self.subTest(name=name, wrong=field), patch.dict(item, {field: "wrong"}), self.assertRaises(ValueError):
                    okpkg.check_producer(filename, blob, item)
            for field in ("notices", "ports"):
                for entry in item[field]:
                    with self.subTest(name=name, wrong=entry), patch.dict(item[field], {entry: "0" * 64}), \
                            self.assertRaises(ValueError):
                        okpkg.check_producer(filename, blob, item)
            self.assertIn("musl/COPYRIGHT", item["notices"])
        sqlite = okpkg.package_filename("sqlite", self.ports["sqlite"]["version"])
        with patch.dict(packages), self.assertRaises(ValueError):
            del packages[sqlite]
            path.write_text(json.dumps(catalogue))
            okpkg.sign_index(repo, key, path)
        self.assertFalse((repo / "INDEX.sig").exists())
        path.write_text(json.dumps(catalogue))
        okpkg.sign_index(repo, key, path)
        with patch.object(package_seed, "KEYS", policy):
            seed = package_seed.stage(repo, self.work / "stage", [public.hex()], self.args.arch, path)
            with patch.dict(packages[sqlite]["notices"], {"sqlite/NOTICE": "0" * 64}), self.assertRaises(ValueError):
                package_seed.inspect(repo, [public.hex()], self.args.arch, catalogue)
        sources = seed["sources"]
        self.assertNotIn("build_roots", json.dumps(sources))
        self.assertIn("apps/https-fetch/main.c", sources["inputs"])
        self.assertEqual(set(sources["ports"]), {"musl", "sqlite", "lua", "nano", "ncurses", "mbedtls", "cacert"})
        self.assertLessEqual(set(sources["ports"]), set(release.pins(sources["ports"], backend="native")))
        pins = {name: self.ports[name] for name in sources["ports"]}
        notices = release.licences(self.work, pins)
        combined = release.package_notices(sources["catalogue"], notices)
        self.assertEqual(set(combined), {f"packages/{filename}.txt" for filename in packages})
        for name in ("sqlite/NOTICE", "lua/readme.html", "nano/AUTHORS", "nano/COPYING", "ncurses/COPYING",
                     "mbedtls/LICENSE", "cacert/NOTICE", "https-fetch/LICENSE", "musl/COPYRIGHT"):
            with self.subTest(name=name), patch.dict(notices, {name: b"wrong"}), self.assertRaises(SystemExit):
                release.package_notices(sources["catalogue"], notices)
        with patch.object(release, "git_archive", return_value=b"export"):
            members = release.source_files({"kernel": "a" * 40, "os": "b" * 40}, ROOT, self.work, pins)
        for pin in pins.values():
            self.assertEqual(release.sha(members["ports/" + pin["archive"]]), pin["sha256"])
        (self.work / pins["cacert"]["archive"]).write_bytes(b"changed")
        with self.assertRaisesRegex(SystemExit, "source pin"):
            release.licences(self.work, pins)

    def test_all_reports_failure_without_catalogue(self):
        self.args.track, self.args.minimum_abi = "test", "test-1"
        with self.assertRaises(FileNotFoundError):
            store.build_all(self.args)
        report = json.loads((self.out / "report.json").read_bytes())
        self.assertEqual(report["status"], "build-failed")
        self.assertIn("failure", report)
        self.assertFalse((self.out / "catalogue.json").exists())

    def test_bad_archive_records_failure_before_compiling(self):
        self.archive("sqlite", {}).write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "checksum"):
            store.build(self.args)
        manifest = json.loads((self.out / "manifest.json").read_text())
        self.assertEqual((manifest["status"], manifest["commands"]), ("build-failed", []))
        self.assertFalse((self.out / "packages").exists())

    def test_unsafe_archive(self):
        self.archive("sqlite", {"../outside": ""})
        with self.assertRaisesRegex(ValueError, "unsafe"):
            store.build(self.args)

    def test_mismatches(self):
        for key, value in (("mode", "debug"), ("tool_sha256", {"gcc": "wrong"})):
            with patch.dict(self.sysroot, {key: value}), self.assertRaisesRegex(ValueError, "mismatch"):
                store.build(self.args)
        self.args.softfp_build = self.work
        with self.assertRaisesRegex(ValueError, "soft-fp"):
            store.build(self.args)
        self.args.softfp_build = None
        self.args.arch = "mips64"
        with self.assertRaisesRegex(ValueError, "soft-fp"):
            store.build(self.args)
        self.args.arch = "ppc"
        with self.assertRaisesRegex(ValueError, "ppc-clang"):
            store.build(self.args)
        self.assertFalse(self.out.exists())


if __name__ == "__main__":
    unittest.main()
