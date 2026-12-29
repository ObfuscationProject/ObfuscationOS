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
import threading
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "scripts")]

import build_vim  # noqa: E402
import build_neovim as nvim  # noqa: E402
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

        def driver(*args):
            return {"arch": "x86_64", "mode": "release", "elf_abi_version": 0,
                    "prefix_maps": [f"-ffile-prefix-map={args[-1]}=/usr/src/build"]}

        init = store.Build.__init__

        def hosted(builder, out, profile, prefix, cc, log):
            log.env["PATH"] = os.environ["PATH"]
            init(builder, out, profile, "", ["gcc", "-no-pie", *profile["prefix_maps"]], log)

        for mock in (patch.object(ports, "load", return_value=self.ports),
                     patch.object(store, "admit_musl_build", return_value=self.sysroot),
                     patch.object(ports, "fallback_toolchain", return_value=tools),
                     patch.object(ports, "driver_profile", side_effect=driver),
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
                item.mode = 0o755 if Path(member).name == "configure" else 0o644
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
        self.assertEqual(set(store.RECIPES) | {"pace"}, set(guest.CHECKS))
        for name in ports.order(self.ports, list(store.RECIPES)):
            if name == "musl":
                continue
            port = self.ports[name]
            self.assertEqual(port["build"]["builder"], "tools/build_python.py" if name == "zlib" else "tools/build_store.py")
            if name in store.RECIPES:
                self.assertIn("musl", port["depends"])
            self.assertTrue(port["url"].startswith("https://"))
            self.assertRegex(port["sha256"], "^[0-9a-f]{64}$")

    def test_store_architectures(self):
        supported = {"i386", "x86_64", "arm32", "aarch64"}
        for arch in okpkg.ARCHES:
            for name, recipe in store.RECIPES.items():
                self.assertEqual(arch in recipe.offered, name != "tcc" or arch in supported, (arch, name))
            if arch not in supported:
                self.args.name, self.args.arch = "tcc", arch
                with self.assertRaisesRegex(ValueError, "not offered"):
                    store.build(self.args)
        self.assertFalse(self.out.exists())
        for name in ("libevent-2.1.12-stable", "tmux-3.5a"):
            source = self.work / name
            source.mkdir()
            builder = Mock(profile={"arch": "loongarch64"}, flags=[], linux_target="loongarch64-linux-musl")
            builder.log.env = {"SOURCE_DATE_EPOCH": "1"}
            store.configure(builder, source)
            self.assertIn("ac_cv_host=loongarch64-unknown-linux-musl", builder.log.run.call_args.args[0])

    def test_compiler_configuration(self):
        (self.work / "VERSION").write_text("0.9.27")
        runtime = self.work / "libgcc.a"
        runtime.write_bytes(b"compiler support")
        for arch in store.TCC_RUNTIME:
            inventory = ["sysroot/usr/include/stdio.h", *("sysroot/usr/lib/" + name for name in store.TCC_MUSL)]
            builder = Mock(out=self.work, prefix="tool-", musl_files=inventory,
                           profile={"arch": arch, "user_base": "0x10000000", "include": self.work, "lib": self.work},
                           compiler_runtime={"path": str(runtime), "sha256": ports.digest(runtime)})
            files = store.tcc(builder, self.work)
            flags = builder.compile.call_args_list[0].args[1]
            self.assertIn("-DSTORE_BASE=0x10000000", flags)
            self.assertIn("lib/libc.a", files)
            self.assertIn("lib/crt1.o", files)
            self.assertIn("include/stdio.h", files)
            self.assertEqual("lib/libgcc.a" in files, arch == "arm32")
            if arch == "arm32":
                self.assertIn("-DTCC_TARGET_ARM", flags)
                self.assertIn("-DTCC_ARM_EABI", flags)
                self.assertNotIn("-DTCC_ARM_HARDFLOAT", flags)
                builder.compiler_runtime["sha256"] = "0" * 64
                with self.assertRaisesRegex(ValueError, "runtime mismatch"):
                    store.tcc(builder, self.work)

            inventory.remove("sysroot/usr/lib/libm.a")
            with self.assertRaisesRegex(ValueError, "musl development files"):
                store.tcc(builder, self.work)

    def test_unavailable_package_is_not_admitted(self):
        tree = self.work / "tree"
        (tree / "bin").mkdir(parents=True)
        (tree / "bin/tcc").write_bytes(b"compiler")
        (tree / "bin/tcc").chmod(0o755)
        version = self.ports["tcc"]["version"]
        blob = okpkg.pack("tcc", version, "mips", "store", tree, ["bin/tcc"], "test")
        package = self.work / okpkg.package_filename("tcc", version)
        package.write_bytes(blob)
        with self.assertRaisesRegex(ValueError, "not offered"):
            package_seed.recipe(package.name, self.ports, blob)
        with self.assertRaises(ValueError):
            guest.admit(package, "mips")

    def test_all_reports_unavailable_compiler(self):
        self.args.arch, self.args.track, self.args.name = "rv32", None, "all"
        with patch.dict(store.RECIPES, {"tcc": store.RECIPES["tcc"]}, clear=True), patch.object(okpkg, "index_text"):
            report = store.build_all(self.args)
        self.assertEqual(report["not_offered"], ["tcc"])
        self.assertEqual(report["packages"], {})

    def test_parallel_recipes_keep_order_and_propagate_failure(self):
        options = [argparse.Namespace(name=n, out=self.out / n) for n in ("lua", "git")]
        ready = threading.Barrier(2, timeout=10)

        def recipe(item):
            item.out.mkdir(parents=True)
            ready.wait()
            return item.name

        with patch.object(store, "build", side_effect=recipe):
            self.assertEqual(list(store.build_recipes(options, 2, {})), [(o, o.name) for o in options])
        with patch.object(store, "build", side_effect=ValueError("broken recipe")) as build:
            with self.assertRaisesRegex(ValueError, "broken recipe"):
                list(store.build_recipes(options, 2, {}))
            self.assertEqual(sum(call.args[0].name == "lua" for call in build.call_args_list), 1)

    def test_store_peer_inventory(self):
        peer = self.work / "programs/store-peer"
        peer.parent.mkdir()
        peer.write_bytes(b"original")
        (self.work / "manifest.json").write_text(json.dumps({
            "architecture": "mips", "store_peer_sha256": ports.digest(peer)}))
        self.assertEqual(guest.store_peer(self.work, "mips"), peer)
        with self.assertRaises(ValueError):
            guest.store_peer(self.work, "x86_64")
        peer.write_bytes(b"changed")
        with self.assertRaises(ValueError):
            guest.store_peer(self.work, "mips")

    def test_terminal_programs(self):
        for name in ("tmux", "htop", "less"):
            self.assertIn(store.WLTERM, store.RECIPES[name].inputs)
            self.args.out = self.out = self.work / name
            self.ncurses(store.prefix(name) + "/share/terminfo")
            self.archive("libevent", {"LICENSE": "BSD", "configure": r"""#!/bin/sh
set -eu
echo "$*" | grep -q -- --disable-openssl
mkdir -p include/event2 .libs
printf 'include/event2/event-config.h:\n\ttouch $@\nlibevent_core.la:\n\ttest -f include/event2/event-config.h\n\tar rcs .libs/libevent_core.a\n' > Makefile
"""})
            self.archive(name, {"COPYING": "copy", "AUTHORS": "authors", "LICENSE": "license",
                                "configure": r"""#!/bin/sh
set -eu
name=@NAME@
echo "$*" | grep -q -- '--host=x86_64-linux-musl'
echo "CC=$CC" > Makefile
echo "CFLAGS=$CPPFLAGS" >> Makefile
echo "LDFLAGS=$LDFLAGS" >> Makefile
if test "$name" = htop; then
    echo "$*" | grep -q -- '--sysconfdir=/var/pkg/store/htop/cur/files/etc'
    echo 'AM_LDFLAGS=-rdynamic' >> Makefile
    printf '#include <linux/capability.h>\n_Static_assert(sizeof(struct __user_cap_data_struct)>=24,"capget");\n' > main.c
fi
if test "$name" = tmux; then test -f "$LIBEVENT_CORE_LIBS"; fi
if test "$name" != less; then echo '#include <ncurses.h>' >> main.c; fi
echo 'int main(void){return 0;}' >> main.c
printf '%s:\n\t$(CC) $(CFLAGS) $(AM_LDFLAGS) $(LDFLAGS) main.c -lncursesw -o $@\n' "$name" >> Makefile
""".replace("@NAME@", name)})
            files = self.checked()
            self.assertIn("share/terminfo/t/tmux-256color", files)
            self.assertIn("share/terminfo/w/wlterm-256color", files)
            if name == "htop":
                self.assertIn(b"hide_userland_threads=1", files["etc/htoprc"]["data"])
            if name == "tmux":
                self.assertIn(b"Copyright", files["share/licenses/tmux/NOTICES"]["data"])

    def test_make_and_tree(self):
        self.archive("make", {"COPYING": "copy", "AUTHORS": "authors", "configure.ac": "", "Makefile.in": "",
                              "configure": r"""#!/bin/sh
set -eu
test ! configure.ac -nt Makefile.in
echo "$*" | grep -q -- '--disable-load'
mkdir lib
printf 'all:\n\ttouch ready\n' > lib/Makefile
echo "CC=$CC" > Makefile
echo 'int main(void){return 0;}' > main.c
printf 'make: lib/ready\n\t$(CC) -static main.c -o make\n' >> Makefile
"""})
        self.assertIn("bin/make", self.checked())
        self.out = self.args.out = self.work / "tree-out"
        self.archive("tree", {"LICENSE": "GPL", "main.c": "int main(void){return 0;}",
                              "Makefile": "tree:\n\t$(CC) $(LDFLAGS) main.c -o tree\n"})
        self.assertIn("bin/tree", self.checked())

    def test_http_programs(self):
        self.tls_sources(http=True)
        self.archive("zlib", {"LICENSE": "zlib", "configure": r"""#!/bin/sh
test "$1" = --static || exit 1
printf 'libz.a:\n\tar rcs $@\n' > Makefile
"""})
        self.archive("curl", {"COPYING": "curl", "configure": r"""#!/bin/sh
set -eu
echo "$*" | grep -q -- --with-mbedtls
echo "$*" | grep -q -- "--with-ca-bundle=/var/pkg/store/$(basename "$HOME")/cur/files/share/cacert.pem"
mkdir -p lib/.libs src
printf 'libcurl.la:\n\tar rcs .libs/libcurl.a\n' > lib/Makefile
echo 'int main(void){return 0;}' > src/main.c
echo "CC=$CC" > src/Makefile
printf 'curl: ../lib/.libs/libcurl.a\n\t$(CC) -static main.c -o $@\n' >> src/Makefile
"""})
        self.out = self.args.out = self.work / "curl"
        self.assertEqual(self.checked()["share/cacert.pem"]["data"], b"model roots")
        self.archive("git", {"COPYING": "git", "sha1dc/LICENSE.txt": "sha1", "reftable/LICENSE": "reftable",
                             "templates/description": "repo", "main.c": "int main(void){return 0;}",
                             "Makefile": "git git-remote-http:\n"
                                         "\ttest $(HOST_CPU) = x86_64\n"
                                         "\ttest $(NO_REGEX)$(NO_PERL)$(NO_PYTHON)$(NO_TCLTK) = 1111\n"
                                         "\t$(CC) $(LDFLAGS) main.c $(CURL_LDFLAGS) -o $@\n"})
        self.out = self.args.out = self.work / "git"
        files = self.checked()
        self.assertEqual(files["libexec/git-remote-http"]["mode"], 0o755)
        self.assertEqual(files["libexec/git-remote-https"]["target"], "git-remote-http")
        self.assertEqual(files["libexec/git-upload-pack"]["target"], "../bin/git")
        self.assertEqual(files["share/cacert.pem"]["data"], b"model roots")

    @unittest.skipUnless(os.getenv("STORE_ARCHIVES"), "set STORE_ARCHIVES to the pinned command-line archives")
    def test_command_archives(self):
        archives = Path(os.environ["STORE_ARCHIVES"])
        pins = {name: digest for digest, name in
                (line.split() for line in (archives / "SHA256SUMS").read_text().splitlines() if line.strip())}
        for name in ports.order(self.ports, ["git", "curl", "tmux", "less", "make", "tree", "htop", "tcc"]):
            if name != "musl":
                port = self.ports[name]
                self.assertEqual(pins[port["archive"]], port["sha256"])
                self.assertEqual(ports.digest(archives / port["archive"]), port["sha256"])
        port = self.ports["tcc"]
        self.out.mkdir()
        source = store.unpack(port, archives, self.out)
        for path in port["build"]["patches"]:
            subprocess.run(["patch", "-s", "-p1", "--batch", "--fuzz=0", "-i", store.TCC_PORT / path],
                           cwd=source, check=True)
        # The AArch64 runtime uses a TinyCC intrinsic unavailable to the bootstrap GCC.
        subprocess.run(["gcc", "-std=gnu11", "-Werror=implicit-function-declaration", "-fsyntax-only",
                        source / "lib/lib-arm64.c"], check=True)

    @unittest.skipUnless(os.getenv("STORE_TCC"), "set STORE_TCC to the x86_64 package for the execution check")
    def test_tcc_program(self):
        info = guest.admit(Path(os.environ["STORE_TCC"]), "x86_64")
        for entry in info["entries"]:
            if entry["kind"] == "file":
                path = self.out / entry["path"]
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(entry["data"])
                path.chmod(entry["mode"])
        cc = [self.out / "bin/tcc", "-B" + str(self.out / "lib")]
        source = self.work / "hello.c"
        source.write_text('#include <stdio.h>\nint main(int n,char **v){ printf("%s=%d\\n",v[1],6*7); return n!=2; }')
        linked = self.work / "linked"
        subprocess.run([*cc, source, "-o", linked], check=True)
        store.inspect_static_elf(linked.read_bytes(), "x86_64")
        for command in ([linked], [*cc, "-run", source]):
            result = subprocess.run([*command, "answer"], capture_output=True, timeout=10, check=True)
            self.assertEqual(result.stdout, b"answer=42\n")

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

    def test_neovim_recipe(self):
        port = self.ports["neovim"]
        self.assertEqual(port["version"], "0.13.0")
        self.assertEqual(port["sha256"], "1f2ca24d1286b611400d6db83edf46d98d67c0a52fa67d17929d5af3436e55e3")
        self.assertEqual(self.ports["lua51"]["version"], "5.1.5")
        names = set(ports.order(self.ports, ["neovim"]))
        self.assertEqual(names, {"musl", "neovim", "libuv", "lua-compat-5.3", "lua51", "luv", "utf8proc",
                                 "tree-sitter", *("tree-sitter-" + lang.split("_")[0] for lang in nvim.PARSERS)})
        patches = sorted(nvim.PORT.glob("patches/*.patch"))
        self.assertEqual([str(p.relative_to(nvim.PORT)) for p in patches], port["build"]["patches"])
        self.assertEqual({key.split("/")[0] for key in nvim.NOTICES}, names - {"musl"})
        self.assertEqual(len(nvim.PARSERS), 8)

    def test_neovim_nested_dependencies_checked_before_generators(self):
        self.args.name = "neovim"
        nested = self.work / "nvim"
        nested.mkdir()
        (nested / self.ports["libuv"]["archive"]).write_bytes(b"untrusted")
        with self.assertRaisesRegex(ValueError, "libuv archive checksum"):
            store.build(self.args)
        self.assertEqual(json.loads((self.out / "manifest.json").read_text())["commands"], [])

    def test_neovim_tui_requires_server_and_saved_file(self):
        console = Mock()
        console.serial = bytearray()
        console.run.return_value = "\n".join(guest.NEOVIM_RESULTS)

        def wait(predicate):
            data = console.process.stdin.write.call_args.args[0]
            console.serial.extend(data)
            self.assertFalse(predicate())
            console.serial.extend(guest.PROMPT)
            self.assertTrue(predicate())

        console.wait_for.side_effect = wait
        with self.assertRaisesRegex(RuntimeError, "exited before editing"):
            guest.neovim(console, False)
        console.process.stdin.write.assert_called_once()
        console.run.return_value = "cat /var/nvim.txt\r\noksh> "
        with self.assertRaisesRegex(RuntimeError, "missing result"):
            guest.neovim(console, True)

    def test_neovim_target_configuration(self):
        (self.work / "src/gen").mkdir(parents=True)
        (self.work / "CMakeLists.txt").write_text('set(NVIM_VERSION_PRERELEASE "")\nset(NVIM_API_LEVEL 15)\n')
        (self.work / "src/gen/nvim_version.lua.in").write_text('return ${NVIM_API_LEVEL}')
        nvim.configure(self.out, self.work, "release")
        self.assertEqual((self.out / "nvim_version.lua").read_text(), "return 15")
        auto = self.out / "include/auto"
        self.assertIn("/var/pkg/store/neovim/cur/files/share/nvim/runtime", (auto / "pathdef.h").read_text())
        for arch, (width, endian) in store.musl_cc.ELF_IDENTITY.items():
            with self.subTest(arch=arch):
                macros = subprocess.check_output([
                    "gcc", "-E", "-dM", "-x", "c", "-U__SIZEOF_POINTER__", f"-D__SIZEOF_POINTER__={4 * width}",
                    "-U__BYTE_ORDER__", "-D__BYTE_ORDER__=" + ("__ORDER_BIG_ENDIAN__" if endian == 2 else
                                                               "__ORDER_LITTLE_ENDIAN__"), auto / "config.h"], text=True)
                self.assertIn(f"#define ARCH_{32 * width}", macros)
                self.assertEqual("#define ORDER_BIG_ENDIAN" in macros, endian == 2)

    @unittest.skipUnless(os.environ.get("NEOVIM_ARCHIVES"), "set NEOVIM_ARCHIVES for the hosted editor build")
    def test_neovim_editor(self):
        import pty
        import select
        import time

        self.args.archives = Path(os.environ["NEOVIM_ARCHIVES"]).resolve()
        self.args.name = "neovim"

        # Use the host C library to execute the same source and generator lists.
        def link(builder, name, objects):
            target = builder.out / name
            builder.log.run([*builder.cc, *objects, "-lm", "-ldl", "-pthread", "-o", target], builder.out)
            return target

        profile = {"mode": "release", "arch": "x86_64", "prefix_maps": [f"-ffile-prefix-map={self.out}=/src"]}
        with patch.object(store.Build, "program", link), patch.object(ports, "driver_profile", return_value=profile):
            manifest = store.build(self.args)
        deps = self.out / "source/neovim-0.13.0/cmake.deps/deps.txt"
        pins = dict(line.split() for line in deps.read_text().splitlines() if "_SHA256 " in line or "_URL " in line)
        for name, digest in manifest["archives"].items():
            if name in ("musl", "neovim"):
                continue
            key = next(key for key, value in pins.items() if value == self.ports[name]["url"])
            self.assertEqual(pins[key.removesuffix("_URL") + "_SHA256"], digest, name)
        path = self.out / manifest["package"]["file"]
        info = guest.admit(path, "x86_64")
        self.assertLess(path.stat().st_size, okpkg.PAYLOAD_MAX)
        self.assertFalse(any(row["path"].endswith(".so") for row in info["entries"]))
        self.assertEqual(manifest["package"]["producer"]["ports"], manifest["archives"])
        okpkg.check_producer(path.name, path.read_bytes(), manifest["package"]["producer"])
        tree = self.out / "tree"
        exe = tree / "bin/nvim"
        env = dict(PATH="/bin", TERM="vt100", HOME=str(self.work), LANG="C.UTF-8", TMPDIR=str(self.work),
                   XDG_RUNTIME_DIR=str(self.work))
        result = subprocess.run([exe, "--headless", "--clean", "-i", "NONE", "-l", guest.NEOVIM_SCRIPT, tree],
                                cwd=self.work, env=env, capture_output=True, text=True, timeout=110)
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        for marker in guest.NEOVIM_RESULTS:
            self.assertIn(marker, output.splitlines())
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        target = self.work / "edit.txt"
        with subprocess.Popen([exe, *guest.NEOVIM_ARGS, target], stdin=slave, stdout=slave, stderr=slave,
                              cwd=self.work, env=env) as editor:
            try:
                deadline = time.monotonic() + 20
                screen = bytearray()
                sent = False
                while editor.poll() is None and time.monotonic() < deadline:
                    if select.select([master], [], [], 0.1)[0]:
                        screen.extend(os.read(master, 8192))
                        if not sent and b"NVIMREADY" in screen:
                            os.write(master, guest.NEOVIM_KEYS)
                            sent = True
                self.assertEqual(editor.poll(), 0, screen[-1000:])
                self.assertIn(b"written", screen)
                self.assertNotIn(b"E1568:", screen)
                self.assertEqual(target.read_text(), "saved-by-nvim\n")
            finally:
                if editor.poll() is None:
                    editor.kill()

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

    def ncurses(self, terminfo):
        self.archive("ncurses", {"configure": r"""#!/bin/sh
set -eu
mkdir include
printf 'all:\n\t@true\n' > include/Makefile
case "$*" in
    *--host=*)
        mkdir ncurses lib
        touch include/curses.h
        echo "$*" | grep -q -- '--with-default-terminfo-dir=@TERMINFO@'
        printf 'all:\n\tar rcs ../lib/libncursesw.a\n' > ncurses/Makefile ;;
    *)
        mkdir progs
        printf 'tic:\n\tln -s ../compiler tic\n' > progs/Makefile
        cat > compiler <<'SH'
#!/bin/sh
set -eu
if [ "$1" = -x ]; then
    test "$2" = -o
    grep -q '^wlterm-256color|' "$4"
    mkdir -p "$3/w"
    printf '\032\001' > "$3/w/wlterm-256color"
    exit 0
fi
case "$4" in
    vt100,xterm,xterm-256color|vt100,xterm,xterm-256color,screen,screen-256color,tmux,tmux-256color) ;;
    *) exit 1 ;;
esac
for term in $(echo "$4" | tr , " "); do
    dir=$2/$(echo "$term" | cut -c1)
    mkdir -p "$dir"
    printf '\032\001' > "$dir/$term"
done
SH
        chmod +x compiler ;;
esac
""".replace("@TERMINFO@", terminfo), "misc/terminfo.src": "", "COPYING": "X11"})

    def nano_sources(self):
        self.ncurses("/var/pkg/store/nano/cur/files/share/terminfo")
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
        for term in ("vt100", "xterm", "xterm-256color", "wlterm-256color"):
            self.assertIn(f"share/terminfo/{term[0]}/{term}", files)

    def test_system_vim(self):
        self.ncurses("/usr/share/terminfo")
        self.args.jobs = 1
        self.ports["vim"]["build"]["patches"] = []
        runtime = {f"runtime/{name}": name for name in build_vim.runtime_files()}
        runtime["runtime/doc/tags"] = "intro\thelp.txt\t/*intro*\nother\tomitted.txt\t/*other*\n"
        runtime["runtime/plugin/netrwPlugin.vim"] = "excluded"
        self.archive("vim", {**runtime, "LICENSE": "VIM LICENSE", "src/configure": r"""#!/bin/sh
set -eu
for opt in --host=x86_64-linux-musl --with-tlib=ncursesw --with-features=normal --enable-multibyte \
           --disable-gui --without-x --without-wayland --disable-channel --disable-terminal --disable-netbeans \
           --disable-luainterp --disable-perlinterp --disable-pythoninterp --disable-python3interp; do
    echo "$*" | grep -q -- "$opt"
done
echo "int main(void){return 0;}" > main.c
echo "CC=$CC" > Makefile
printf 'vim:\n\ttest "$(VIMRUNTIMEDIR)" = /usr/share/vim\n\t$(CC) -static main.c -o vim\n' >> Makefile
"""})
        manifest = build_vim.build(self.args)
        self.assertNotIn("package", manifest)
        self.assertNotIn("vim", store.RECIPES)
        pin = ports.digest(self.out / "manifest.json")
        self.assertEqual(build_vim.admit(self.out, pin, "x86_64", "release"), manifest)
        stage = self.out / "stage"
        self.assertEqual(manifest["bytes"], sum(p.stat().st_size for p in stage.rglob("*") if p.is_file()))
        self.assertEqual((stage / "usr/share/vim/doc/tags").read_text(), "intro\thelp.txt\t/*intro*\n")
        self.assertTrue((stage / "usr/share/vim/colors/lists/default.vim").is_file())
        self.assertTrue((stage / "usr/share/vim/syntax/dtd.vim").is_file())
        self.assertFalse((stage / "usr/share/vim/plugin/netrwPlugin.vim").exists())
        self.assertEqual((stage / "usr/share/licenses/vim/LICENSE").read_text(), "VIM LICENSE")
        self.assertEqual((stage / "usr/share/licenses/ncurses/COPYING").read_text(), "X11")
        self.assertIn("ports/vim/patches/0001-console-policy.patch", manifest["sources"])
        self.assertEqual(manifest["archives"].keys(), {"musl", "vim", "ncurses"})
        for language in ("c", "cpp", "python", "sh", "lua", "markdown", "json", "yaml", "toml", "cmake", "make",
                         "diff", "git", "vim", "rust", "go", "javascript", "html", "css", "conf"):
            for kind in ("syntax", "ftplugin", "indent"):
                if kind != "indent" or language not in ("markdown", "toml", "diff", "git", "conf"):
                    self.assertTrue((stage / f"usr/share/vim/{kind}/{language}.vim").is_file(), (kind, language))
        for lang in ("en", "zh"):
            self.assertTrue((stage / f"usr/share/vim/tutor/{lang}/vim-01-beginner.tutor").is_file())
        (stage / "bin/vim").unlink()
        (stage / "bin/vim").symlink_to("/bin/false")
        with self.assertRaisesRegex(ValueError, "symlink"):
            build_vim.admit(self.out, pin, "x86_64", "release")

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

    def tls_sources(self, http=False):
        macro = "MBEDTLS_NO_UDBL_DIVISION" if http else "MBEDTLS_NO_PLATFORM_ENTROPY"
        port = self.ports["cacert"]
        bundle = self.work / port["archive"]
        bundle.write_bytes(b"model roots")
        port["sha256"] = ports.digest(bundle)
        self.archive("mbedtls", {
            "library/Makefile": "static:\n\t$(CC) $(CFLAGS) -c test.c -o test.o\n"
                                "\tfor lib in mbedtls mbedx509 mbedcrypto; do $(AR) $(ARFLAGS) lib$$lib.a test.o; done\n",
            "library/test.c": f"#include MBEDTLS_USER_CONFIG_FILE\n#ifndef {macro}\n#error config\n#endif",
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
        names = ("sqlite", "lua", "nano", "mbedtls")
        recipes = patch.dict(store.RECIPES, {name: store.RECIPES[name] for name in names}, clear=True)
        recipes.start()
        self.addCleanup(recipes.stop)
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
