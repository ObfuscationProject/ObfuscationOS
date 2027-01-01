"""Hosted SDK contract checks. Link model objects, never run a target image."""
from __future__ import annotations

import argparse
import errno
import fcntl
import hashlib
import io
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tests/tools"), str(ROOT / "scripts")]
import app_build
import app_sdk
import build_desktop
import export_app_sdk as producer
import kernel_sdk
import musl_cc
import musl_source
import oap
import ports
import sdk_contract
import sdk_cross
import sdk_cxx
import sdk_guest
import sdk_port
import sdk_project
import sdk_reference
import stage_rootfs
from static_elf import ELF_PROFILES
from test_managed_init_elf import static_elf


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data.encode() if isinstance(data, str) else data)
    return app_sdk.digest(path)


class GameTests(unittest.TestCase):
    def test_hosted_rules(self):
        games = ROOT / "examples/games"
        with tempfile.TemporaryDirectory() as tmp:
            test = Path(tmp) / "games"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "tests.c",
                            "mines.c", "pairs.c", "klondike.c", "-o", test], cwd=games, check=True)
            subprocess.run([test], check=True)


class ProfileTests(unittest.TestCase):
    def test_image_bundle_and_relative_emulator(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archive = root / "image.tar"
            source = root / "source"
            with tarfile.open(archive, "w") as stream:
                for name in ("kernel.bin", "disk.img"):
                    write(source, name)
                    stream.add(source, arcname=name)
            args = argparse.Namespace(arch="x86_64", image=str(archive), image_sha256="wrong",
                                      qemu="./local-qemu", kernel=None, rootfs=None, probe=None, gdb=None)
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                sdk_guest.image(args, root, False)
            args.image_sha256 = app_sdk.digest(archive)
            kernel, disk = sdk_guest.image(args, root, False)
            self.assertEqual((kernel.read_text(), disk.read_text()), ("kernel.bin", "disk.img"))
            arm = root / "arm"
            arm.mkdir()
            args.arch = "arm32"
            self.assertEqual(sdk_guest.image(args, arm, False)[0].name, "kernel.bin")
            args.arch = "x86_64"
            command = sdk_guest.machine(args, kernel, disk, False)
            self.assertEqual(command[0], str(Path.cwd() / "local-qemu"))

    def test_matrix_dispatch(self):
        profiles = runpy.run_path(ROOT / "bin/oksdk")["profiles"]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            options = argparse.Namespace(arch="all", mode="debug", command="build", out=root / "out",
                                         profiles=root / "profiles.json")
            data = {arch: dict(sdk=arch, toolchain=triple, sha256=arch) for arch, triple in app_sdk.TRIPLES.items()}
            data["ppc"]["ppc_clang"] = "clang"
            write(options.profiles, app_sdk.encoded(data))
            result = profiles(options)
            self.assertEqual([row.arch for row in result], list(oap.ARCHES))
            self.assertEqual(len({row.out for row in result}), 10)
            self.assertEqual(result[-1].ppc_clang, root / "clang")
            del data["rv32"]
            write(options.profiles, app_sdk.encoded(data))
            with self.assertRaisesRegex(ValueError, "rv32"):
                profiles(options)

    def test_repository_template(self):
        template = ROOT / "sdk/templates/repository"
        workflow = (template / ".github/workflows/build.yml").read_text()
        choices = re.search(r"options: \[(.*)\]", workflow)[1].split(", ")
        self.assertCountEqual(choices, [*app_sdk.TRIPLES, "all"])
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            cli = directory / "bin/oksdk"
            write(cli, '#!/bin/sh\nprintf "%s\\n" "$@"\n')
            cli.chmod(0o755)
            for arch in [None, *choices]:
                args = [template / "build.sh"] + ([arch] if arch else [])
                command = subprocess.check_output(args, text=True, env=dict(OK_APP_SDK=tmp, OK_APP_TARGET_RELEASE="1"))
                self.assertEqual(command.splitlines(), ["package", "--arch", arch or "x86_64", "--archives", "archives"])

    def test_cross_and_guest_profiles(self):
        ledger = json.loads((ROOT / "docs/plans/contracts/ledger.json").read_bytes())
        targets = {row["id"]: row["linux_target"] for row in ledger["architectures"]}
        self.assertEqual(set(app_sdk.TRIPLES), set(oap.ARCHES))
        for arch in app_sdk.TRIPLES:
            with self.subTest(arch=arch), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "bin").mkdir()
                sdk_cross.generate(root, dict(arch=arch, interface=1, driver=dict(defines=app_sdk.DEFINES),
                                               toolchain=dict(linux_target=targets[arch])))
                self.assertEqual(set(app_sdk.inventory(root)), set(app_sdk.CROSS_FILES))
                meson = (root / "cross/meson.ini").read_text()
                endian = "big" if ELF_PROFILES[arch][1] == 2 else "little"
                self.assertIn(f"endian = '{endian}'", meson)
                self.assertIn("ok-cc", (root / "cross/toolchain.cmake").read_text())
                for file in app_sdk.CROSS_FILES:
                    self.assertNotIn(tmp, (root / file).read_text())
                for file in ("cross/xmake.lua", "cross/pkgconfig/okgui.pc"):
                    data = (root / file).read_text()
                    for name in ("OK_GUI_SERVER_FRAME", "harfbuzz", "freetype"):
                        self.assertIn(name, data)
                args = argparse.Namespace(qemu=None, arch=arch, display="none", gdb=2345)
                command = sdk_guest.machine(args, root / "kernel.bin", root / "disk.img", True)
                self.assertEqual(command[0], sdk_guest.qemu_name(arch))
                self.assertIn("tcp:127.0.0.1:2345", command)
                self.assertIn("virtio-gpu", " ".join(command))
                self.assertIn("-S", command)

    def test_guest_requires_install_status_and_output(self):
        project = dict(name="hello", version="1.0", exports=["hello"], launcher="hello")
        boot = "OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered writer=durable"
        done = "OK_PKG op=install name=hello version=1.0 from=- serial=1"
        for install, command, success in ((done, "result\nxyz", True), (done, "result\nxyz-failed", False),
                (done, "xyz", False), ("", "result\nxyz", False), (done.replace("1.0", "1.1"), "result\nxyz", False)):
            console = sdk_guest.Console(Mock(), 1)
            console.read = Mock(side_effect=[boot, install + "\nxyz\noksh> ", command + "\noksh> "])
            with patch.object(sdk_guest.secrets, "token_hex", return_value="xyz"):
                def run():
                    sdk_guest.exercise(console, project, [dict(args=["a b"], expect="result", window=True)], False)
                if success:
                    run()
                    sent = console.read.call_args_list
                    self.assertIn(b"-K /srv/oksdk", sent[1].kwargs["pending"])
                    self.assertIn(b"window-probe --app /usr/pkg/bin/hello 'a b'", sent[2].kwargs["pending"])
                else:
                    self.assertRaises(RuntimeError, run)
        console.read = Mock(return_value="hello && echo 'xyz' || echo 'xyz-failed'\noksh> ")
        with patch.object(sdk_guest.secrets, "token_hex", return_value="xyz"), self.assertRaises(RuntimeError):
            console.command(["hello"])

    def test_guest_disk_diagnostics(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "repo").mkdir()
            with patch.object(subprocess, "run") as run:
                for config, message in (("service console simple /bin/getty - 0 0", "login image"),
                                        ("service console simple /bin/oksh -", "missing /bin/pkg")):
                    write(work / "services.conf", config)
                    with self.assertRaisesRegex(ValueError, message):
                        sdk_guest.stage(work, work / "disk.img", "x86_64", False, bytes(32))
                self.assertEqual(run.call_count, 2)

    def test_missing_cpp_frontend(self):
        with patch.object(subprocess, "check_output", return_value="/missing/cc1plus"):
            with self.assertRaisesRegex(ValueError, "cc1plus"):
                app_build.check_cxx_frontend({"compiler": "gcc", "frontend": None})

    def test_guest_arguments(self):
        arguments = runpy.run_path(ROOT / "bin/oksdk")["arguments"]
        with patch.object(sys, "argv", ["oksdk", "run", "--arg=--mode", "--arg=batch"]):
            self.assertEqual(arguments().arg, ["--mode", "batch"])
        with patch.object(sys, "argv", ["oksdk", "test", "--arg=batch"]), patch.object(sys, "stderr", io.StringIO()) as err:
            with self.assertRaises(SystemExit):
                arguments()
            self.assertIn("unrecognized arguments: --arg=batch", err.getvalue())

    def test_guest_mixed_tests(self):
        project = dict(name="demo", version="1", exports=["demo"], launcher="demo",
                       tests=[dict(args=["--batch"]), dict(args=["--graphics"], window=True)])
        args = argparse.Namespace(command="test", arch="x86_64", gdb=None, timeout=1)
        console = Mock()
        console.read.return_value = "OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered writer=durable"
        console.command.return_value = ["OK_PKG op=install name=demo version=1 from=- serial=1"]
        with (patch.object(sdk_guest, "image", return_value=("kernel", "disk")) as image,
              patch.object(sdk_guest, "stage"), patch.object(sdk_guest, "machine"),
              patch.object(subprocess, "Popen"), patch.object(sdk_guest, "Console", return_value=console)):
            sdk_guest.boot(args, project, ROOT)
            image.assert_called_once_with(args, ROOT, True)
            program = "/usr/pkg/bin/demo"
            probe = ["/srv/oksdk/window-probe", "--app", program]
            self.assertEqual([call.args for call in console.command.call_args_list[1:]],
                             [([program, "--batch"], False), ([*probe, "--graphics"], False)])
            args.command, args.arg = "run", ["interactive"]
            sdk_guest.boot(args, project, ROOT)
            console.command.assert_called_with([*probe, "interactive"], True)
            args.command = "test"
            del project["launcher"]
            with self.assertRaisesRegex(ValueError, "launcher"):
                sdk_guest.boot(args, project, ROOT)

    def test_guest_backpressure(self):
        def pipe():
            reader, writer = os.pipe()
            self.addCleanup(os.close, reader)
            self.addCleanup(os.close, writer)
            return reader, writer

        _, sink = pipe()
        output, _ = pipe()
        source, feed = pipe()
        os.set_blocking(sink, False)
        with self.assertRaises(BlockingIOError):
            while True:
                os.write(sink, b"x" * 4096)
        os.write(feed, b"input")
        process = Mock()
        process.stdout.fileno.return_value = output
        process.stdin.fileno.return_value = sink
        process.stdin.write.side_effect = AssertionError("blocking write on a full pipe")
        with patch.object(sys, "stdin") as stdin:
            stdin.buffer.fileno.return_value = source
            with self.assertRaisesRegex(RuntimeError, "timed out"):
                sdk_guest.Console(process, 0.05).read(interactive=True)
        os.set_blocking(source, False)
        with self.assertRaises(BlockingIOError):
            os.read(source, 1)

    def test_guest_completion_record(self):
        process = Mock()
        process.stdin.fileno.return_value = 42

        def ready(inputs, outputs, errors, timeout):
            return ([], outputs, []) if outputs else (inputs, [], [])

        for status in (b"xyz", b"xyz-failed"):
            sent = bytearray()

            def short_write(fd, data):
                sent.extend(data[:4])
                return min(4, len(data))

            chunks = [b"demo && echo 'xyz' || echo 'xyz-failed'\r\noksh> ", b"still running\n",
                      status, b"\r\nok", b"sh> "]
            with (patch.object(sdk_guest.secrets, "token_hex", return_value="xyz"),
                  patch.object(sys, "stdout"), patch("select.select", side_effect=ready),
                  patch("os.set_blocking") as blocking, patch("os.write", side_effect=short_write),
                  patch("os.read", side_effect=chunks) as read):
                console = sdk_guest.Console(process, 1)
                if status == b"xyz":
                    self.assertIn("oksh> still running", console.command(["demo"]))
                else:
                    with self.assertRaisesRegex(RuntimeError, "guest command failed"):
                        console.command(["demo"])
                self.assertEqual(read.call_count, len(chunks))
                blocking.assert_called_once_with(42, False)
                self.assertEqual(sent, b"demo && echo 'xyz' || echo 'xyz-failed'\n")

    @unittest.skipUnless(all(shutil.which(t) for t in ("mke2fs", "debugfs", "resize2fs")), "needs ext4 tools")
    def test_guest_stages_private_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            work = root / "work"
            (work / "repo").mkdir(parents=True)
            (root / "fs/srv").mkdir(parents=True)
            write(root / "fs/bin/pkg", "package manager")
            disk = root / "rootfs.img"
            subprocess.run(["mke2fs", "-q", "-t", "ext4", "-d", root / "fs", disk, "8M"], check=True)
            digest = app_sdk.digest(disk)
            write(root / "loader.bin", "model")
            write(root / "stage/bin/demo", "program")
            (root / "stage/bin/demo").chmod(0o755)
            package = oap.pack("demo", "1", "x86_64", "store", root / "stage", ["bin/demo"])
            write(work / "repo" / oap.package_filename("demo", "1"), package)
            args = argparse.Namespace(image=None, kernel=root / "loader.bin", rootfs=disk, arch="x86_64",
                                      probe=root / "probe")
            write(args.probe, static_elf("x86_64"))
            _, copy = sdk_guest.image(args, work, True)
            sdk_guest.stage(work, copy, args.arch, True)
            self.assertEqual(app_sdk.digest(disk), digest)
            # Read debugfs dumps with the key rules in apps/pkg/pkg.c.
            _, key_id, signature = (work / "check-INDEX.sig").read_text("ascii").split()
            raw = (work / f"check-{key_id}.pub").read_bytes()
            self.assertIsNotNone(re.fullmatch(rb"[0-9a-f]{64}\n?", raw))
            public = bytes.fromhex(raw[:64].decode("ascii"))
            self.assertEqual(oap.key_id(public), key_id)
            self.assertTrue(oap.verify(public, (work / "check-INDEX").read_bytes(), bytes.fromhex(signature)))
            self.assertEqual(len(oap.verify_repo(work / "repo", public)), 1)
            self.assertEqual((work / "check-window-probe").read_bytes(), args.probe.read_bytes())
            args.image, args.kernel, args.rootfs, args.probe = "https://example.invalid/sdk", None, None, None
            args.image_sha256 = None
            with self.assertRaisesRegex(ValueError, "image-sha256"):
                sdk_guest.image(args, work, False)

    def test_driver_profiles(self):
        self.assertEqual(app_sdk.TRIPLES, kernel_sdk.ARCH_TRIPLES)
        for arch in app_sdk.TRIPLES:
            front = None
            if arch == "ppc":
                front = dict(flags=musl_source.PPC_CLANG_FLAGS, path="/build/clang",
                             sha256=musl_source.PPC_CLANG_SHA256, target=musl_source.PPC_CLANG_TARGET, version="18")
            with self.subTest(arch=arch), patch("subprocess.check_output", return_value="/tools/include"):
                ldflags = ["-Wl,--oformat=elf64-bigmips"] if arch == "mips64" else []
                manifest = dict(cflags=musl_source.FLAGS[arch] + ["-g", "-O2"], mode="debug", ldflags=ldflags)
                profile = ports.driver_profile(arch, Path("/musl"), manifest, dict(bindir="/tc/bin", compiler="/tc/gcc"),
                                               front, [], Path("/build"))
                flags = producer.driver_settings(profile, front)
                self.assertEqual(flags["abi_flags"], app_sdk.ABI_FLAGS[arch])
                self.assertEqual(flags["ldflags"], app_sdk.LDFLAGS.get(arch, []))
                self.assertEqual(flags["defines"], app_sdk.DEFINES)
                self.assertNotIn(b"/build", app_sdk.encoded(flags))
                self.assertEqual(flags["elf_abi_version"], int(arch in ("mips", "mips64")))
                self.assertEqual("-fno-short-enums" in flags["abi_flags"], arch == "arm32")
                self.assertIn("-DOK_GUI_SERVER_FRAME", flags["defines"])
                self.assertEqual(bool(flags["frontend"]), arch == "ppc")
                if front:
                    self.assertEqual(flags["frontend"]["flags"], musl_source.PPC_CLANG_FLAGS)
                    self.assertEqual(flags["frontend"]["flags"], app_sdk.PPC_FLAGS)
                required = app_sdk.required_files(arch, None)
                self.assertEqual(app_sdk.USR + "lib/" + app_sdk.SOFTFP in required, arch == "mips64")
                self.assertEqual(app_sdk.USR + "lib/libapp-atomic.a" in required, arch in ("mips", "ppc", "rv32"))

    def test_cross_tool_and_ppc_frontend_refusal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools = {name: write(root / "bin" / ("powerpc-eabi-" + name), name) for name in app_sdk.TOOLS}
            clang = root / "clang"
            frontend = {"sha256": write(clang, "clang"), "flags": musl_source.PPC_CLANG_FLAGS,
                        "target": musl_source.PPC_CLANG_TARGET}
            for tool in (root / "bin").iterdir():
                tool.chmod(0o755)
            sdk = dict(arch="ppc", mode="release", driver=dict(abi_flags=musl_source.FLAGS["ppc"], frontend=frontend),
                       toolchain=dict(triple="powerpc-eabi", version="14", sha256=tools))
            (root / "include").mkdir()
            replies = ["powerpc-eabi", "14", str(root / "include"), frontend["target"]]
            with patch("subprocess.check_output", side_effect=replies + ["nof", str(root)]), self.assertRaisesRegex(ValueError, "Clang"):
                app_build.profile(root, sdk, root, clang, root)
            clang.chmod(0o755)
            with patch("subprocess.check_output", side_effect=replies + ["nof", str(root)]):
                driver = app_build.profile(root, sdk, root, clang, root)
                self.assertEqual(driver["frontend"]["path"], str(clang))
            with patch("subprocess.check_output", side_effect=replies + ["."]), self.assertRaisesRegex(ValueError, "multilib"):
                app_build.profile(root, sdk, root, clang, root)
            clang.write_text("changed")
            with patch("subprocess.check_output", side_effect=replies), self.assertRaisesRegex(ValueError, "Clang"):
                app_build.profile(root, sdk, root, clang, root)
            (root / "bin/powerpc-eabi-gcc").write_text("changed")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                app_build.profile(root, sdk, root, clang, root)

    def test_appkit_symbols(self):
        expected = (ROOT / "sdk/appkit.symbols").read_text().splitlines()
        header = (ROOT / "lib/gui/appkit.h").read_text()
        self.assertIn("#define AK_VERSION 1", header)
        self.assertEqual(sorted(re.findall(r"\b(ak_\w+)\s*\(", header)), expected)
        self.assertNotRegex(header, r"struct ak_(app|view)\s*\{")
        reference = (ROOT / "docs/APPKIT.md").read_text()
        for name in expected:
            self.assertIn("`" + name + "`", reference)
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            sources = [*build_desktop.APPKIT, ROOT / "lib/gui/widget.c"]
            subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Werror", "-c", *sources],
                           cwd=work, check=True)
            symbols = subprocess.check_output(["nm", "-g", "--defined-only", *work.glob("*.o")], text=True)
            self.assertEqual(sorted(re.findall(r" T (ak_\w+)$", symbols, re.M)), expected)

    def ppc_commands(self, tool, *args):
        driver = dict(arch="ppc", compiler="powerpc-eabi-gcc", abi_flags=app_sdk.ABI_FLAGS["ppc"],
                      frontend=dict(path="clang", include="/builtin", flags=app_sdk.PPC_FLAGS),
                      defines=[], include="/usr/sdk/include", lib="/lib", user_base="0x40000000",
                      linker_script="static.ld", ldflags=[], supplements=["/lib/atomic.a"],
                      compiler_include="/gcc/include", cxx=dict(version="14", host="powerpc-linux-muslsf",
                          gxx_sha256="pin", binutils={}, loader="/lib/ld-musl-powerpc-sf.so.1",
                          shared=[], runtimes=["support.a"]))
        with (patch.dict(os.environ, OK_APP_COMMANDS=""), patch.object(sdk_cross, "bind", return_value=driver),
              patch.object(app_sdk, "digest", return_value="pin"), patch.object(musl_cc, "mark_linux"),
              patch.object(musl_cc, "run", return_value=0) as run):
            self.assertEqual(sdk_cross.invoke(ROOT, tool, [*args, "-o", "model-output"]), 0)
            return [call.args[0] for call in run.call_args_list]

    def test_ppc_cxx_dispatch(self):
        for suffix in (".C", ".cp", ".c++", ".CPP", ".cc", ".cpp", ".cxx"):
            with self.subTest(suffix=suffix):
                source = "hello" + suffix
                compile, = self.ppc_commands("c++", "-include", "config.h", "-c", source)
                self.assertEqual(compile[0], "powerpc-eabi-g++")
                for flag in ("-std=c++20", "-msecure-plt", "-fuse-cxa-atexit", "-c", "/usr/sdk/include", source):
                    self.assertIn(flag, compile)
                self.assertNotIn("-nostdlib", compile)
                self.assertLess(compile.index("/usr/sdk/include/c++/14"), compile.index("/usr/sdk/include"))
        compile, = self.ppc_commands("cc", "-c", "example.c")
        self.assertEqual(compile[0], "clang")

    def test_cxx_wrapper_startup(self):
        link, = self.ppc_commands("c++", "app.o", "libpair.a")
        order = ["/lib/cxx/crti.o", "/lib/crtbegin.o", "/lib/cxx/ppc_eabi.o", "-Wl,--start-group",
                 "app.o", "libpair.a", "/lib/libstdc++.a", "/lib/libsupc++.a", "/lib/support.a",
                 "/lib/libgcc.a", "/lib/libapp-atomic.a", "/lib/cxx/libc.a"]
        self.assertEqual([part for part in link if part in order], order)
        self.assertEqual(link[-3:], ["-Wl,--end-group", "/lib/crtend.o", "/lib/cxx/crtn.o"])
        dynamic, = self.ppc_commands("c++", "-dynamic", "main.cpp")
        self.assertIn("-Wl,--dynamic-linker=/lib/ld-musl-powerpc-sf.so.1", dynamic)
        self.assertIn("-mshlib", dynamic)
        self.assertIn("/lib/cxx/libc.so", dynamic)
        self.assertNotIn("-static", dynamic)
        with self.assertRaisesRegex(ValueError, "either"):
            self.ppc_commands("c++", "-dynamic", "-static", "main.cpp")
        link, = self.ppc_commands("cc", "app.o")
        self.assertNotIn("/lib/crtbegin.o", link)
        self.assertNotIn("/lib/crtend.o", link)

    def test_hosted_profiles(self):
        from build_libstdcxx import HOSTS
        for arch in app_sdk.TRIPLES:
            with self.subTest(arch=arch):
                cxx = dict(version="14.2.0", host=HOSTS[arch], loader="/lib/ld-musl-model.so.1",
                           runtimes=["cxx/runtime-0.a"], shared=[])
                driver = dict(compiler="g++", arch=arch, cxx=cxx, abi_flags=app_sdk.ABI_FLAGS[arch],
                              defines=app_sdk.DEFINES, include="/sdk/include", lib="/sdk/lib",
                              compiler_include="/compiler/include", user_base="0x40000000", ldflags=[])
                files = app_sdk.required_files(arch, cxx)
                target = f"c++/14.2.0/{HOSTS[arch]}"
                shim = app_sdk.USR + "include/" + target + "/bits/alltypes.h"
                self.assertEqual(shim in files, arch == "i386")
                cmd = sdk_cxx.command(driver, ["-pthread", "main.cpp"], "link")
                self.assertIn("-D_REENTRANT", cmd)
                self.assertNotIn("-pthread", cmd)
                self.assertLess(cmd.index("/sdk/include/" + target), cmd.index("/sdk/include"))
                self.assertEqual("/sdk/lib/libgcc.a" in cmd, arch not in ("mips", "mips64"))
                self.assertEqual("/sdk/lib/cxx/support.o" in cmd, arch in ("mips", "mips64"))
                self.assertEqual("/sdk/lib/cxx/arm.ld" in cmd, arch in ("arm32", "aarch64"))
                self.assertIn("/sdk/lib/cxx/runtime-0.a", cmd)
                cxx["shared"] = list(app_sdk.CXX_SHARED)
                dynamic = sdk_cxx.command(driver, ["-dynamic", "main.o"], "link")
                self.assertNotIn("/sdk/lib/libstdc++.a", dynamic)
                for name in app_sdk.CXX_SHARED:
                    self.assertIn("/sdk/lib/cxx/" + name, dynamic)
                    self.assertNotIn("/sdk/lib/cxx/" + name, cmd)

    def test_cxx_binutils_pin(self):
        driver = dict(compiler="cross-gcc", arch="mips", abi_flags=app_sdk.ABI_FLAGS["mips"])
        cxx = dict(binutils={"ld": "expected"}, gxx_sha256="gxx")
        with (patch.dict(os.environ, OK_APP_CXX_BINUTILS="/other"), patch.object(
                subprocess, "check_output", return_value="/other/ld"), patch.object(
                app_sdk, "digest", side_effect=["gxx", "different"]), self.assertRaisesRegex(ValueError, "Binutils")):
            sdk_cxx.bind(driver, cxx)

    def test_mips_cxx_personality(self):
        with tempfile.TemporaryDirectory() as tmp:
            for arch in ("mips", "mips64"):
                path = Path(tmp) / arch
                data = bytearray(static_elf(arch))
                data[7:9] = b"\0\0"
                path.write_bytes(data)
                sdk_cxx.mark_linux(path, dict(arch=arch, elf_abi_version=1))
                self.assertEqual(path.read_bytes()[7:9], b"\x03\x01")

    def test_archive_source_time(self):
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, TZ="EST5"):
            root = Path(tmp)
            archive = root / "sample.tar"
            write(root / "main.c", "const char stamp[] = __TIMESTAMP__;\n")
            with tarfile.open(archive, "w") as stream:
                stream.add(root / "main.c", arcname="sample-1/main.c")
            port = dict(name="sample", version="1", archive=archive.name, sha256=app_sdk.digest(archive))
            work = root / "work"
            work.mkdir()
            app_build.clean_environment()
            source = sdk_port.unpack(port, root, work) / "main.c"
            sdk = dict(toolchain=dict(linux_target="x86_64-linux-musl"), arch="x86_64", mode="debug", cxx=None)
            env = sdk_port.Builder(root, sdk, {}, work).env
            self.assertEqual(source.stat().st_mtime, int(env["SOURCE_DATE_EPOCH"]))
            self.assertEqual(env["TZ"], "UTC0")
            stamp = subprocess.check_output(["cc", "-E", "-P", source], env=env)
            self.assertIn(b"Feb 17 00:00:00 2024", stamp)

    def test_upstream_names_and_raw_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            work = root / "out"
            work.mkdir()
            bundle = root / "roots.pem"
            port = dict(name="cacert", version="2026-12-03", kind="file", archive=bundle.name,
                        sha256=write(bundle, "pinned bytes"))
            self.assertEqual(sdk_port.unpack(port, root, work).read_bytes(), bundle.read_bytes())
            bundle.write_text("changed")
            (work / "raw").mkdir()
            with self.assertRaisesRegex(ValueError, "checksum"):
                sdk_port.unpack(port, root, work / "raw")
            archive = root / "sqlite.tar"
            with tarfile.open(archive, "w") as stream:
                stream.add(bundle, arcname="sqlite-autoconf-3500400/test")
            port = dict(name="sqlite", version="3.50.4", archive=archive.name, sha256=app_sdk.digest(archive))
            with self.assertRaisesRegex(ValueError, "source directory"):
                sdk_port.unpack(dict(port, source_dir="../outside"), root, work)
            source = sdk_port.unpack(dict(port, source_dir="sqlite-autoconf-3500400"), root, work)
            self.assertEqual((source / "test").read_bytes(), bundle.read_bytes())

    def test_recipe_links_and_local_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            write(root / "README.md", "text")
            (root / "README").symlink_to("README.md")
            archive = root / "sample.tar"
            with tarfile.open(archive, "w") as stream:
                for name in ("README.md", "README"):
                    stream.add(root / name, arcname="sample-1/" + name)
            port = dict(name="sample", version="1", archive=archive.name, sha256=app_sdk.digest(archive))
            for skip, error in (([], "archive member"), (["sample-1/README", "sample-1/other"], "no such symlink")):
                work = root / f"refused{len(skip)}"
                work.mkdir()
                with self.assertRaisesRegex(ValueError, error):
                    sdk_port.unpack(dict(port, skip_symlinks=skip), root, work)
            work = root / "work"
            work.mkdir()
            tree = sdk_port.unpack(dict(port, skip_symlinks=["sample-1/README"]), root, work)
            self.assertEqual([path.name for path in tree.iterdir()], ["README.md"])

            sdk = dict(toolchain=dict(linux_target="x86_64-linux-musl"), arch="x86_64", mode="debug", cxx=None)
            builder = sdk_port.Builder(root, sdk, {}, work)
            write(root / app_sdk.USR / "share/licenses/musl/COPYRIGHT", "notice")
            project = dict(name="demo", version="1", exports=["demo"], system="recipe", summary="sample")
            files = {"bin/demo": root / "README.md", "libexec/helper": root / "README.md", "libexec/again": "helper"}
            previous = Path.cwd()
            try:
                os.chdir(root)
                self.assertEqual(builder.local("README.md"), (root / "README.md").resolve())
                self.assertEqual(builder.inputs, {"README.md": app_sdk.digest(root / "README.md")})
                for name in ("README", "missing", str(root / "README.md")):
                    with self.assertRaisesRegex(ValueError, "local file"):
                        builder.local(name)
                blob = sdk_project.pack(root, project, "x86_64", files, root / "stage")
                with self.assertRaisesRegex(ValueError, "stay inside"):
                    sdk_project.pack(root, project, "x86_64", {**files, "libexec/out": "../../x"}, root / "outside")
            finally:
                os.chdir(previous)
            entries = {entry["path"]: entry for entry in oap.parse(blob)["entries"]}
            self.assertEqual(entries["libexec/helper"]["mode"], 0o755)
            self.assertEqual(entries["libexec/again"]["target"], "helper")

    def test_asset_enumeration_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            write(root / app_sdk.USR / "share/licenses/musl/COPYRIGHT", "notice")
            write(root / "demo", "program")
            project = dict(name="demo", version="1", exports=["demo"], system="recipe", summary="sample")
            scandir = os.scandir

            def unreadable(path):
                if Path(path) == Path("assets/share"):
                    raise PermissionError("cannot read assets/share")
                return scandir(path)

            def pack(directory):
                return sdk_project.pack(root, project, "x86_64", {"bin/demo": root / "demo"}, root / directory)

            previous = Path.cwd()
            try:
                os.chdir(root)
                pack("absent")
                write(root / "assets/share/data", "asset")
                with patch("os.scandir", side_effect=unreadable), self.assertRaisesRegex(PermissionError, "assets/share"):
                    pack("unreadable")
                self.assertIn("share/data", [entry["path"] for entry in oap.parse(pack("complete"))["entries"]])
            finally:
                os.chdir(previous)

    def test_publication_rollback(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "out"
            out.mkdir()
            name = oap.package_filename("demo", "1")
            stage = root / "stage"
            package = out / "repo" / name
            record = out / "records" / (name + ".json")

            def publish(text):
                program = stage / "bin/demo"
                write(program, text)
                program.chmod(0o755)
                blob = oap.pack("demo", "1", "x86_64", "store", stage, ["bin/demo"])
                products = {program: out / "bin/demo"}
                for target in ("symbols/demo.debug", "compile_commands.json"):
                    write(root / target, text)
                    products[root / target] = out / target
                app_build.publish(out, name, blob, oap.producer_record(blob, [root]), products)

            publish("old")
            replace = Path.replace

            def fail_last(source, target):
                if target == package:
                    self.assertEqual((out / "bin/demo").read_text(), "new")
                    raise OSError(errno.ENOSPC, "no space")
                return replace(source, target)

            for missing in (False, True):
                if missing:
                    (out / "compile_commands.json").unlink()
                original = app_sdk.inventory(out)
                with patch.object(Path, "replace", fail_last), self.assertRaisesRegex(OSError, "no space"):
                    publish("new")
                self.assertEqual(app_sdk.inventory(out), original)
                oap.index_text(out / "repo", "x86_64", 1, {name: json.loads(record.read_bytes())})

    def test_compare_aggregates_and_frontend(self):
        with tempfile.TemporaryDirectory() as tmp:
            old, new = Path(tmp) / "old", Path(tmp) / "new"
            frontend = dict(target=musl_source.PPC_CLANG_TARGET, flags=app_sdk.PPC_FLAGS, sha256="a" * 64)
            header = "typedef struct { int x; } Position;\ntypedef struct { int w, h; } Size;\n"

            def export(root, source, front):
                surface = dict(headers=["types.h"], files=[], symbols={}, launcher={}, package={})
                write(root / "interface.json", app_sdk.encoded(surface))
                write(root / sdk_contract.INCLUDE / "types.h", source)
                driver = dict(frontend=front, abi_flags=app_sdk.ABI_FLAGS["ppc"], elf_abi_version=0,
                              user_base="0x40000000", ldflags=[], defines=app_sdk.DEFINES)
                manifest = dict(arch="ppc", mode="debug", backend="native", interface=1, package_format=oap.FORMAT,
                                driver=driver, kernel_sdk=dict(window_version=1), files=app_sdk.inventory(root))
                write(root / "manifest.json", app_sdk.encoded(manifest))

            export(old, header, frontend)
            export(new, header + "int added(void);\n", dict(frontend, sha256="b" * 64))
            self.assertEqual(sdk_contract.compare(old, new), [])
            export(new, "typedef struct { int x; } Size;\ntypedef struct { int w, h; } Position;\n", frontend)
            changes = sdk_contract.compare(old, new)
            for alias in ("Position", "Size"):
                self.assertTrue(any("types.h" in msg and alias in msg for msg in changes))
            flags = [flag for flag in app_sdk.PPC_FLAGS if flag != "-msoft-float"]
            for front, field in ((None, ""), (dict(frontend, flags=flags), ".flags"),
                                 (dict(frontend, target="other"), ".target")):
                export(new, header, front)
                self.assertEqual(sdk_contract.compare(old, new), ["driver.frontend" + field])

    def test_c_headers_link_from_cxx(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            for source in ("gui/find.c", "gui/widget.c", "image/png_encode.c", "audio/client.c"):
                subprocess.run(["cc", "-std=c11", "-ffunction-sections", "-c", ROOT / "lib" / source], cwd=work,
                               check=True)
            write(work / "caller.cpp", """
#include <audio/audio.h>
#include <gui/find.h>
#include <gui/appkit.hpp>
#include <image/image.h>
#include <image/png_encode.h>
int main() {
    static_assert(AK_VERSION == 1);
    audio_drop(nullptr);
    ak_rect cell{};
    if (ak_cell({0, 0, 50, 50}, 2, 1, 8, 0, 0, &cell)) return 1;
    gui_find bar{};
    gui_find_clear(&bar);
    return png_encode(nullptr, 0, 0, 0, nullptr, nullptr);
}
""")
            subprocess.run(["g++", "-std=c++20", "-I", ROOT / "lib", "caller.cpp", "find.o", "widget.o", "png_encode.o", "client.o",
                            "-Wl,--gc-sections", "-o", "caller"], cwd=work, check=True)

    def test_program_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "program"
            for arch, (bits, order, _) in ELF_PROFILES.items():
                endian = "<" if order == 1 else ">"
                small = bits == 1
                data = static_elf(arch)
                section = struct.Struct(endian + ("10I" if small else "IIQQQQIIQQ"))
                data.extend(bytes(section.size * 2) + b"\0.shstrtab\0")
                struct.pack_into(endian + ("I" if small else "Q"), data, 32 if small else 40, 256)
                struct.pack_into(endian + "HHH", data, 46 if small else 58, section.size, 2, 1)
                section.pack_into(data, 256 + section.size, 1, 3, 0, 0, 256 + 2 * section.size, 11, 0, 0, 1, 0)
                path.write_bytes(data)
                with self.subTest(arch=arch):
                    self.assertFalse(app_build.check(path, arch)["executed"])
                for offset, change in ((7, b"\0"), (8, b"\x02"), (18, b"\0\0"),
                                       (52 if small else 64, struct.pack(endian + "I", 3)),
                                       (260, struct.pack(endian + "I", 2)), (len(data) - 10, b".debug_x")):
                    bad = bytearray(data)
                    bad[offset:offset + len(change)] = change
                    path.write_bytes(bad)
                    with self.subTest(arch=arch, offset=offset), self.assertRaises(ValueError):
                        app_build.check(path, arch)
                path.write_bytes(data[:-1])
                with self.assertRaises(ValueError):
                    app_build.check(path, arch)

    @unittest.skipUnless(os.getenv("OK_TEST_KERNEL_SDK"), "requires a Kernel SDK")
    def test_program_only_headers(self):
        root = Path(os.environ["OK_TEST_KERNEL_SDK"])
        kernel = json.loads((root / "manifest.json").read_bytes())
        with tempfile.TemporaryDirectory() as work:
            include = Path(work)
            producer.program_headers(root, kernel, include)
            source = """
#include <ok/uapi/window.h>
#include <ok/uapi/input.h>
#if defined(OK_SEAT_IOC_ACQUIRE) || defined(OK_WINDOW_ROLE_MANAGER) || defined(OK_WINDOW_IOC_GET_SCENE)
#error unexpected privileged operation
#endif
#if defined(OK_WINDOW_BUFFER_SERVICE) || defined(OK_WINDOW_KIND_LAYER)
#error service-only resources
#endif
_Static_assert(sizeof(struct ok_window_event) == 56, "event");
_Static_assert(OK_WINDOW_ROLE_PROGRAM == 2 && OK_INPUT_BTN_LEFT == 0x110, "program");
_Static_assert(OK_WINDOW_KEY_FORWARD == 1 && OK_WINDOW_KEY_CONSUME == 2 && OK_WINDOW_KEY_DISPATCHED == 3, "key");
"""
            subprocess.run(["cc", "-std=c11", "-fsyntax-only", "-I", include, "-xc", "-"], input=source,
                           text=True, check=True)
            kernel["files"]["include/ok/uapi/window.h"] = "0" * 64
            with self.assertRaisesRegex(ValueError, "changed window"):
                producer.program_headers(root, kernel, include / "again")


def model_archive(path: Path, symbol: str, body="return 1;"):
    source = path.with_suffix(".c")
    obj = path.with_suffix(".o")
    write(source, f"int {symbol}(void) {{ {body} }}\n")
    subprocess.run(["cc", "-g", "-c", source, "-o", obj], cwd=path.parent, check=True)
    subprocess.run(["ar", "rcsD", path, obj], check=True)
    return app_sdk.digest(path)


def model_tools(root: Path, version: str) -> dict:
    # Use the host assembler and linker. Only the target query replies are modelled.
    model_archive(root / "libgcc.a", "model_gcc")
    for tool in ("gcc", "ar", "ranlib", "strip", "nm", "objcopy", "objdump", "readelf", "as", "ld"):
        executable = root / "bin" / ("x86_64-elf-" + tool)
        script = f'exec {tool} "$@"'
        if tool == "gcc":
            script = f'''case "$*" in
-dumpmachine) echo x86_64-elf;;
-dumpfullversion) echo {version};;
*-print-libgcc-file-name) echo "$(dirname "$0")/../libgcc.a";;
*) exec gcc -no-pie -Wl,--build-id=none "$@";;
esac'''
        write(executable, "#!/bin/sh\n" + script + "\n")
        executable.chmod(0o755)
    shutil.copy(root / "bin/x86_64-elf-gcc", root / "bin/x86_64-elf-g++")
    return ports.fallback_toolchain(root, "x86_64")


def model_musl(root: Path, tools: dict) -> str:
    usr = root / app_sdk.USR
    headers = {"errno.h": "#define EINVAL 22\n#define ENOMEM 12\n#define EOVERFLOW 75\n#define EBUSY 16\n",
               "stdio.h": "#include <stddef.h>\nint puts(const char *);\nvoid perror(const char *);\n"
                          "int snprintf(char *, size_t, const char *, ...);\n",
               "stdint.h": "typedef unsigned char uint8_t; typedef unsigned short uint16_t; typedef unsigned uint32_t;"
                           "typedef unsigned long uint64_t; typedef long int64_t; typedef int int32_t;\n#define SIZE_MAX __SIZE_MAX__\n"
                           "#define UINT32_MAX __UINT32_MAX__\n",
               "stdlib.h": "#include <stddef.h>\nvoid *malloc(size_t); void free(void *);\n",
               "string.h": "#include <stddef.h>\nvoid *memcpy(void *, const void *, size_t);\n"
                           "size_t strlen(const char *); int strcmp(const char *, const char *);\n",
               "time.h": "", "unistd.h": ""}
    for name, body in headers.items():
        if name in ("string.h", "stdio.h"):
            body = '#ifdef __cplusplus\nextern "C" {\n#endif\n' + body + '#ifdef __cplusplus\n}\n#endif\n'
        write(usr / "include" / name, body)
    write(usr / "share/licenses/musl/COPYRIGHT", "model")
    lib = usr / "lib"
    lib.mkdir()
    for name, source in (("crt1.o", "extern int main(void); volatile int status = 1; void _start(void) { status = main(); }"),
                         ("crti.o", ""), ("crtn.o", ""),
                         ("stack.o", "void __stack_chk_fail(void) { __builtin_trap(); }"), ("puts.o", """
int puts(const char *s) { return 0; }
int strcmp(const char *a, const char *b) { return 0; }
__SIZE_TYPE__ strlen(const char *s) { return 1; }
""")):
        subprocess.run(["cc", "-c", "-xc", "-o", lib / name, "-"], input=source, text=True, check=True)
    subprocess.run(["ar", "rcsD", lib / "libc.a", lib / "puts.o", lib / "stack.o"], check=True)
    for name in app_sdk.MUSL_COMPAT:
        write(lib / name, b"!<arch>\n")
    runtime = Path(tools["bindir"]).parent / "libgcc.a"
    record = dict(schema_version=1, version=musl_source.VERSION, architecture="x86_64", mode="debug",
                  archive_sha256=musl_source.source_pin()["archive_sha256"], sources=musl_source.musl_inputs(),
                  status="built-not-executed", native_execution=False, compiler_runtime=dict(sha256=app_sdk.digest(runtime)),
                  compiler=dict(version=tools["version"], triple=tools["triple"]), tool_sha256=tools["tool_sha256"],
                  cflags=musl_source.FLAGS["x86_64"] + ["-O2", "-g"], ldflags=[], files=app_sdk.inventory(root))
    return write(root / "manifest.json", app_sdk.encoded(record))


def model_desktop(root: Path, tools: dict, musl: str, sdk: Path, kernel: dict) -> str:
    files, libs = {}, {}
    for program in build_desktop.NATIVE_PROGRAMS:
        name = "stage/bin/" + program
        files[name] = write(root / name, static_elf("x86_64"))
    for name in app_sdk.GUI_LIBS:
        libs["lib/" + name] = write(root / "lib" / name, b"!<arch>\n")
    # Link against the real public types without opening a display on the host.
    obj = root / "gui.o"
    subprocess.run(["cc", "-I", ROOT / "lib", "-c", "-xc", "-", "-o", obj], text=True, check=True, input="""
#include <gui/gui.h>
const char *gui_text(const char *a, const char *b) { return a; }
gui_fontset *gui_open_ui_fonts(const char *s, int n) { return NULL; }
void gui_fontset_close(gui_fontset *f) {}
void gui_fill(gui_canvas *c, int x, int y, int w, int h, uint32_t color) {}
int gui_draw_text(gui_canvas *c, gui_fontset *f, int x, int y, const char *s, size_t n, uint32_t rgb) { return 0; }
gui_window *gui_window_open(const char *t, const char *id, int w, int h, const gui_window_handlers *v, void *p)
{ return NULL; }
int gui_window_run(gui_window *w) { return 0; }
void gui_window_quit(gui_window *w, int status) {}
void gui_window_close(gui_window *w) {}
void private_toolkit_function(void) {}
""")
    archive = root / "lib/libokgui.a"
    subprocess.run(["ar", "rcsD", archive, obj], check=True)
    libs["lib/libokgui.a"] = app_sdk.digest(archive)
    share = ["okgui/pinyin.dat", "licenses/freetype/LICENSE.TXT", "licenses/freetype/FTL.TXT", "licenses/harfbuzz/COPYING"]
    for port, name in build_desktop.FONT_FILES.items():
        share.extend([f"fonts/okgui/{name}", f"licenses/{port}/LICENSE"])
    for item in share:
        name = "stage/share/" + item
        files[name] = write(root / name, item)
    recipes = ports.load()
    apps = dict(**build_desktop.build_inputs(True), schema_version=1, name="desktop-apps", architecture="x86_64",
                mode="debug", status="built-not-executed", personality={"elf_osabi": 3}, backend="native",
                programs=build_desktop.NATIVE_PROGRAMS, files=files, libraries=libs, toolchain=tools, frontend=None,
                compiler_runtime_supplement=None, kernel_sdk_manifest_sha256=app_sdk.digest(sdk / "manifest.json"),
                kernel_sdk_abi=kernel["abi_version"], window_version=kernel_sdk.WINDOW_VERSION,
                window_header_sha256=kernel["files"][build_desktop.WINDOW_HEADER], musl_manifest_sha256=musl,
                ports={p: recipes[p] for p in build_desktop.TEXT_PORTS}, fonts={p: recipes[p] for p in build_desktop.FONT_PORTS})
    return write(root / "manifest.json", app_sdk.encoded(apps))


def host_sdk():
    sdk = os.getenv("OK_TEST_KERNEL_SDK")
    if not sdk:
        return False
    kernel = json.loads((Path(sdk) / "manifest.json").read_bytes())
    return (kernel["arch"], kernel["mode"]) == ("x86_64", "debug")


# A decorator counts each skipped case; a skip in setUpClass would lose them.
@unittest.skipUnless(host_sdk(), "the host linker model uses an x86_64 debug Kernel SDK")
class ExportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sdk = Path(os.environ["OK_TEST_KERNEL_SDK"])
        kernel = json.loads((sdk / "manifest.json").read_bytes())
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.root = root = Path(temp.name).resolve()
        tools = model_tools(root / "tools", kernel["compiler"]["version"])
        musl = model_musl(root / "musl", tools)
        pin = model_desktop(root / "desktop", tools, musl, sdk, kernel)
        cls.args = producer.arguments(["--arch", "x86_64", "--mode", "debug", "--kernel-sdk", str(sdk),
            "--toolchain", str(root / "tools"), "--musl-build", str(root / "musl"),
            "--desktop-build", str(root / "desktop"), "--desktop-manifest-sha256", pin, "--out", str(root / "sdk")])
        cls.pin = producer.export(cls.args)
        cls.sdk = root / "relocated"
        cls.args.out.rename(cls.sdk)
        cls.manifest = app_sdk.admit(cls.sdk, cls.pin, "x86_64", "debug", 1)

    def test_export_and_refusal(self):
        self.assertNotIn(str(self.root), json.dumps(self.manifest))
        self.assertNotIn(str(ROOT), json.dumps(self.manifest))
        self.assertEqual(producer.export(self.args), self.pin)
        with self.assertRaisesRegex(ValueError, "new directory"):
            producer.export(self.args)
        for arch, mode, interface in (("arm32", "debug", 1), ("x86_64", "release", 1),
                                      ("x86_64", "debug", 2), ("x86_64", "debug", True)):
            with self.subTest(arch=arch, mode=mode, interface=interface), self.assertRaises(ValueError):
                app_sdk.admit(self.sdk, self.pin, arch, mode, interface)
        with self.assertRaisesRegex(ValueError, "kernel SDK"):
            app_sdk.admit(self.sdk, self.pin, "x86_64", "debug", 1, "0" * 64)
        other = self.args.out
        for name in ("tools/oap.py", app_sdk.USR + "lib/libc.a", "xmake/app.lua", "manifest.json"):
            item = other / name
            original = item.read_bytes()
            item.write_bytes(original + b"x")
            with self.subTest(name=name), self.assertRaises(ValueError):
                app_sdk.admit(other, self.pin, "x86_64", "debug", 1)
            item.write_bytes(original)
        item = other / "extra"
        item.write_text("unexpected")
        with self.assertRaises(ValueError):
            app_sdk.admit(other, self.pin, "x86_64", "debug", 1)
        item.unlink()
        item = other / "static-exec.ld"
        item.unlink()
        with self.assertRaises(ValueError):
            app_sdk.admit(other, self.pin, "x86_64", "debug", 1)
        item.symlink_to(self.sdk / item.name)
        with self.assertRaises(ValueError):
            app_sdk.admit(other, self.pin, "x86_64", "debug", 1)

    def test_manifest_contract_even_with_new_pin(self):
        root = self.root / "invalid"
        manifest = root / "manifest.json"
        files = dict(self.manifest["files"])
        no_notice = dict(files)
        del no_notice[app_sdk.USR + "share/licenses/freetype/LICENSE.TXT"]
        del files[app_sdk.USR + "lib/crt1.o"]
        for change, reason in (({"schema": True}, "schema"), ({"interface": 1.0}, "interface"),
                               ({"backend": "wayland"}, "backend"), ({"files": files}, "required"),
                               ({"files": no_notice}, "required"),
                               ({"driver": dict(self.manifest["driver"], defines=[])}, "compiler"),
                               ({"driver": dict(self.manifest["driver"], elf_abi_version=1)}, "compiler"),
                               ({"driver": dict(self.manifest["driver"], frontend={})}, "compiler")):
            pin = write(manifest, app_sdk.encoded({**self.manifest, **change}))
            with self.subTest(change=reason), self.assertRaisesRegex(ValueError, reason):
                app_sdk.admit(root, pin, "x86_64", "debug", 1)
        for name, field, value in (("libgcc", "version", "0.1"), ("libgcc", "sha256", "bad"), ("musl", "sha256", "bad")):
            data = json.loads(app_sdk.encoded(self.manifest))
            data["components"][name][field] = value
            pin = write(manifest, app_sdk.encoded(data))
            with self.subTest(name=name), patch.object(app_sdk, "inventory", return_value=data["files"]), \
                    self.assertRaisesRegex(ValueError, name):
                app_sdk.admit(root, pin, "x86_64", "debug", 1)
        arm = dict(self.manifest, arch="arm32", toolchain=dict(self.manifest["toolchain"], triple="arm-none-eabi",
                                                             linux_target="arm-linux-musleabi"),
                   driver=dict(self.manifest["driver"], abi_flags=musl_source.FLAGS["arm32"],
                               user_base="0x10000000", ldflags=["-Wl,--no-enum-size-warning"]))
        with patch.object(app_sdk, "inventory", return_value=arm["files"]):
            pin = write(manifest, app_sdk.encoded(arm))
            with self.assertRaisesRegex(ValueError, "compiler"):
                app_sdk.admit(root, pin, "arm32", "debug", 1)
            arm["driver"]["abi_flags"] = [*musl_source.FLAGS["arm32"], "-fno-short-enums"]
            pin = write(manifest, app_sdk.encoded(arm))
            app_sdk.admit(root, pin, "arm32", "debug", 1)

    def test_export_inventory(self):
        self.assertEqual(len(app_sdk.HOST_FILES), len(set(app_sdk.HOST_FILES)))
        self.assertEqual(self.manifest["target_release"], stage_rootfs.VERSION)
        self.assertTrue(os.access(self.sdk / "sdk/templates/repository/build.sh", os.X_OK))
        required = app_sdk.required_files("x86_64", None)
        for name in ("apps/net/net.c", "lib/netproto/src/http.c", "tools/release_paths.py",
                     "sdk/templates/repository/.github/workflows/build.yml",
                     app_sdk.USR + "share/licenses/gcc/COPYING.RUNTIME", app_sdk.USR + "lib/libm.a"):
            self.assertIn(name, required)
        for name in ("readelf", "objdump", "objcopy"):
            self.assertEqual(self.manifest["toolchain"]["sha256"][name],
                             app_sdk.digest(self.args.toolchain / "bin" / ("x86_64-elf-" + name)))
        with self.assertRaisesRegex(ValueError, "requested 9.0"):
            app_sdk.admit(self.sdk, self.pin, "x86_64", "debug", 1, target_release="9.0")
        contract = json.loads((self.sdk / "interface.json").read_bytes())
        self.assertEqual(set(contract["files"]), app_sdk.required_files("x86_64", None))
        self.assertEqual(self.manifest["package_format"], oap.FORMAT)
        self.assertEqual(contract["package"]["magic"], oap.MAGIC.decode())
        self.assertEqual(contract["package"]["index"], oap.INDEX_MAGIC)
        self.assertEqual(contract["package"]["extension"], oap.EXTENSION)

    def test_export_reference(self):
        self.assertIn("SDK_REFERENCE.md", self.cli(self.root, "reference"))
        copy = self.root / "reference"
        shutil.copytree(self.sdk, copy)
        reference = (copy / sdk_reference.PATH).read_text()
        for name in ("gui_fill", "ak_add", "audio_write", "eq_enter", "EQ_WATCH", "oap_parse_launcher"):
            self.assertIn(name, reference)
        for relative in [*(sdk_reference.INCLUDE + name for name in sdk_reference.GUIDES), sdk_reference.OAP]:
            path = copy / relative
            before = path.read_text()
            path.write_text(before + "int new_declaration(void);\n")
            with self.subTest(header=relative), self.assertRaisesRegex(ValueError, "stale"):
                sdk_reference.check(copy)
            path.write_text(before)
        header = copy / sdk_reference.OAP
        header.write_text(header.read_text().replace("OAP_ICON_SIDE 64u", "OAP_ICON_SIDE 32u"))
        with self.assertRaisesRegex(ValueError, "OAP_ICON_SIDE"):
            sdk_reference.render(copy)

    def test_export_boundary(self):
        files = self.manifest["files"]
        self.assertEqual({name for name in files if name.startswith(app_sdk.USR + "include/ok/")},
                         {app_sdk.USR + "include/ok/uapi/" + name for name in ("window.h", "input.h", "event_queue.h", "syscall.h")})
        self.assertFalse(any("okcrt" in name or "wayland" in name or "signing.key" in name for name in files))
        self.assertIsNone(self.manifest["cxx"])
        with patch.dict(os.environ, OK_APP_SDK=str(self.sdk), OK_APP_ARCH="x86_64", OK_APP_MODE="debug",
                        OK_APP_TOOLCHAIN=str(self.args.toolchain), OK_APP_DRIVER="", OK_APP_SHA256=self.pin):
            result = subprocess.run([self.sdk / "bin/ok-c++", "-c", "hello.cpp"], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.stderr.strip(), self.manifest["cxx_unavailable"])
        self.assertIn("examples/app-sdk/button.c", files)
        for name in ("welcome", "notes", "pictures", "network", "gallery", "drawing", "files", "sound", "worker"):
            self.assertIn(f"examples/app-sdk/{name}.c", files)
        for name in ("gui/appkit.h", "gui/appkit.hpp", "image/image.h"):
            self.assertIn(app_sdk.USR + "include/" + name, files)
        self.assertNotIn(app_sdk.USR + "include/gui/kit_internal.h", files)
        self.assertIn("wlabout", build_desktop.NATIVE_PROGRAMS)
        self.assertIn("apps/gui/entries/about.desktop", build_desktop.source_hashes(True))

    def test_source_checks(self):
        args = argparse.Namespace(**vars(self.args))
        args.out = self.root / "refused"
        with patch.object(kernel_sdk, "validate_sdk", return_value=json.loads((args.kernel_sdk / "manifest.json").read_bytes())):
            args.desktop_manifest_sha256 = "0" * 64
            with self.assertRaisesRegex(ValueError, "pinned"):
                producer.export(args)
            args.desktop_manifest_sha256 = self.args.desktop_manifest_sha256
            desktop = json.loads((args.desktop_build / "manifest.json").read_bytes())
            for key in ("kernel_sdk_manifest_sha256", "musl_manifest_sha256", "window_header_sha256"):
                with self.subTest(key=key), patch.object(build_desktop, "admit", return_value={**desktop, key: "0" * 64}), \
                        self.assertRaisesRegex(ValueError, "identity"):
                    producer.export(args)
            archive = args.desktop_build / "lib/libokgui.a"
            data = archive.read_bytes()
            try:
                archive.write_bytes(b"broken")
                with self.assertRaisesRegex(ValueError, "checksum"):
                    producer.export(args)
            finally:
                archive.write_bytes(data)
        self.assertFalse(args.out.exists())

    def test_path_in_archive_data(self):
        args = argparse.Namespace(**vars(self.args))
        args.out = self.root / "leaked"
        archive = args.desktop_build / "lib/libokgui.a"
        original = archive.read_bytes()
        desktop = json.loads((args.desktop_build / "manifest.json").read_bytes())
        kernel = json.loads((args.kernel_sdk / "manifest.json").read_bytes())
        try:
            desktop["libraries"]["lib/libokgui.a"] = model_archive(
                archive, "path_length", 'extern int puts(const char *); return puts(__FILE__);')
            with patch.object(kernel_sdk, "validate_sdk", return_value=kernel), \
                    patch.object(build_desktop, "admit", return_value=desktop), \
                    self.assertRaisesRegex(ValueError, "libokgui.a contains a build directory"):
                producer.export(args)
        finally:
            archive.write_bytes(original)
        self.assertFalse(args.out.exists())

    def test_optional_cxx(self):
        import build_libstdcxx as cxx
        args = argparse.Namespace(**vars(self.args))
        shared, hosted = self.root / "shared", self.root / "hosted"
        args.libstdcxx_build = hosted
        with self.assertRaisesRegex(ValueError, "requires both"):
            producer.export_cxx(args, self.root, {}, "")
        gcc = self.manifest["toolchain"]["sha256"]["gcc"]
        runtime = args.toolchain / "libgcc.a"
        default = shared / "runtime-inputs/default-libgcc/libgcc.a"
        write(default, runtime.read_bytes())
        support = shared / "runtime.a"
        model_archive(support, "model_support")
        for name in ("lib/libc.so", "lib/Scrt1.o", "lib/crti.o", "lib/crtn.o", "include/dlfcn.h", "include/pthread.h"):
            write(shared / app_sdk.USR / name, "shared only")
        subprocess.run(["cc", "-shared", "-nostdlib", "-Wl,-soname,libc.so", "-xc", "-",
                        "-o", shared / app_sdk.USR / "lib/libc.so"], input="int from_libc(void) { return 1; }",
                       text=True, check=True)
        common = dict(schema=1, architecture="x86_64", mode="debug", status="built-not-executed")
        shared_record = dict(**common, version=musl_source.VERSION, loader_path="/lib/ld-musl-x86_64.so.1",
                             source_inspection=musl_source.source_pin(), cflags=["-m64", "-mno-red-zone"],
                             tools={"gcc": {"sha256": gcc}}, files=app_sdk.inventory(shared),
                             commands=[{"log": "configure.log", "argv": [f"LIBCC={default} {support}"]}])
        args.shared_build = shared
        args.shared_manifest_sha256 = write(shared / "manifest.json", app_sdk.encoded(shared_record))
        libraries = hosted / "stage/usr/lib"
        model_archive(libraries / "libstdc++.a", "model_cxx")
        model_archive(libraries / "libsupc++.a", "model_sup")
        headers = hosted / "stage/usr/include/c++" / cxx.VERSION
        for name in app_sdk.CXX_HEADERS:
            write(headers / name, "#include <bits/c++config.h>\n")
        notices = hosted / "work/source" / cxx.TOP
        write(notices / "COPYING3", (ROOT / "LICENSE").read_text().replace("https:", "http:").replace(
            "licenses/why-not-lgpl", "philosophy/why-not-lgpl"))
        write(notices / "COPYING.RUNTIME", (ROOT / "ports/tcc/COPYING.RUNTIME").read_bytes() + b"\n")
        write(headers / cxx.HOSTS["x86_64"] / "bits/c++config.h", "// model\n")
        record = dict(**common, host=cxx.HOSTS["x86_64"], version=cxx.VERSION, compiler=dict(sha256=gcc),
                      archive_sha256=json.loads(cxx.PORT.read_bytes())["sha256"], library_dir="stage/usr/lib",
                      shared_manifest_sha256=args.shared_manifest_sha256, files=app_sdk.inventory(hosted),
                      runtime=dict(libgcc=str(runtime), libgcc_sha256=app_sdk.digest(runtime),
                                   link_libraries=[str(default), str(support), str(runtime)]))
        args.libstdcxx_manifest_sha256 = write(hosted / "manifest.json", app_sdk.encoded(record))
        args.out = self.root / "cxx"
        kernel = json.loads((args.kernel_sdk / "manifest.json").read_bytes())
        inputs = [runtime, default, support, libraries / "libstdc++.a", libraries / "libsupc++.a"]
        original = {path: app_sdk.digest(path) for path in inputs}
        for path in inputs:
            self.assertIn(os.fsencode(self.root), path.read_bytes())
        with patch.object(kernel_sdk, "validate_sdk", return_value=kernel):
            pin = producer.export(args)
            repeat = argparse.Namespace(**vars(args))
            repeat.out = self.root / "elsewhere/repeat"
            self.assertEqual(producer.export(repeat), pin)
        self.assertEqual({path: app_sdk.digest(path) for path in inputs}, original)
        sdk = app_sdk.admit(args.out, pin, "x86_64", "debug", 1)
        self.assertEqual(sdk["cxx"]["runtimes"], ["cxx/runtime-0.a"])
        contract = json.loads((args.out / "interface.json").read_bytes())
        self.assertEqual(set(contract["files"]), app_sdk.required_files("x86_64", sdk["cxx"]))
        old = json.loads((self.sdk / "interface.json").read_bytes())
        for key in ("headers", "symbols", "private"):
            self.assertEqual(contract[key], old[key])
        for name in (*sdk["files"], "manifest.json"):
            data = (args.out / name).read_bytes()
            self.assertNotIn(os.fsencode(self.root), data, name)
            self.assertEqual(data, (repeat.out / name).read_bytes(), name)
        self.assertNotIn(app_sdk.USR + "lib/libc.so", sdk["files"])
        self.assertIn(app_sdk.USR + "lib/cxx/libc.so", sdk["files"])
        for name, value in self.manifest["files"].items():
            if name.startswith("sysroot/"):
                self.assertEqual(sdk["files"][name], value, name)
        self.assertNotIn(str(shared), json.dumps(sdk))
        driver = app_build.profile(args.out, sdk, args.toolchain, None, self.root)
        source = self.root / "example.C"
        write(source, """#include <vector>
extern "C" int model_gcc(), model_support(), model_cxx();
int main() { return model_gcc() + model_support() + model_cxx(); }
""")
        app_build.build(sdk, driver, [source], False, self.root, self.root / "example")
        obj = self.root / "example.o"
        driver_path = self.root / "driver.json"
        write(driver_path, app_sdk.encoded({**driver, "cxx": sdk["cxx"]}))
        with patch.dict(os.environ, OK_APP_DRIVER=str(driver_path)):
            wrapper = args.out / "bin/ok-c++"
            archive = subprocess.check_output([wrapper, "-print-file-name=libstdc++.a"], text=True)
            self.assertEqual(Path(archive.strip()), args.out / app_sdk.USR / "lib/libstdc++.a")
            subprocess.run([wrapper, "-pthread", "-c", source, "-o", obj], check=True)
            subprocess.run([wrapper, "-static", "-s", obj, "-o", self.root / "wrapped"], check=True)
            app_build.check(self.root / "wrapped", "x86_64")
            write(source, 'extern "C" int from_libc(); int main(){return from_libc();}\n')
            dynamic = self.root / "dynamic"
            subprocess.run([wrapper, "-dynamic", source, "-o", dynamic], check=True)
            from build_shared_musl_tests import elf_check
            elf_check(dynamic.read_bytes(), "x86_64", shared_record["loader_path"], False, 2)
            self.assertEqual(dynamic.read_bytes()[7], 3)
        # Exercise versioned shared libraries even on static-only GCC builds.
        for name, symbol in zip(app_sdk.CXX_SHARED, ("model_cxx", "model_unwind")):
            path = libraries / (name + ".0")
            subprocess.run(["cc", "-shared", "-nostdlib", "-Wl,-soname," + name, "-xc", "-", "-o", path],
                           input=f"int {symbol}(void) {{ return 1; }}", text=True, check=True)
            record["files"][str(path.relative_to(hosted))] = app_sdk.digest(path)
        args.libstdcxx_manifest_sha256 = write(hosted / "manifest.json", app_sdk.encoded(record))
        usr = self.root / "dynamic-sdk/usr"
        write(usr / "lib/libgcc.a", runtime.read_bytes())
        for name in ("crt1.o", "crti.o", "crtn.o"):
            write(usr / "lib" / name, (Path(driver["lib"]) / name).read_bytes())
        profile = producer.export_cxx(args, usr, driver, gcc)
        self.assertEqual(profile["shared"], list(app_sdk.CXX_SHARED))
        write(source, 'extern "C" int model_cxx(), model_unwind(), from_libc();\n'
                      'int main(){return model_cxx() + model_unwind() + from_libc();}\n')
        shared_driver = {**driver, "cxx": profile, "lib": str(usr / "lib")}
        self.assertEqual(sdk_cxx.drive(shared_driver, ["-dynamic", str(source), "-o", str(dynamic)]), 0)
        table = subprocess.check_output(["readelf", "-d", dynamic], text=True)
        for name in (*app_sdk.CXX_SHARED, "libc.so"):
            self.assertIn("[" + name + "]", table)
        for key, value in (("host", "arm-linux-musleabi"), ("loader", "/lib/ld-musl-i386.so.1"),
                           ("runtimes", ["../support.a"]), ("gxx_sha256", "bad")):
            altered = {**sdk, "cxx": {**sdk["cxx"], key: value}}
            pin = write(args.out / "manifest.json", app_sdk.encoded(altered))
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "libstdc"):
                app_sdk.admit(args.out, pin, "x86_64", "debug", 1)
        sdk["components"]["libstdcxx"]["version"] = "0.1"
        pin = write(args.out / "manifest.json", app_sdk.encoded(sdk))
        with self.assertRaisesRegex(ValueError, "libstdc"):
            app_sdk.admit(args.out, pin, "x86_64", "debug", 1)
        (headers / "vector").write_text("changed")
        with self.assertRaisesRegex(ValueError, "checksum"):
            producer.export_cxx(args, self.root / "refused-headers", driver, gcc)
        shared_record["files"][str(default.relative_to(shared))] = write(default, support.read_bytes())
        args.shared_manifest_sha256 = write(shared / "manifest.json", app_sdk.encoded(shared_record))
        record["shared_manifest_sha256"] = args.shared_manifest_sha256
        record["files"] = {name: app_sdk.digest(hosted / name) for name in record["files"]}
        args.libstdcxx_manifest_sha256 = write(hosted / "manifest.json", app_sdk.encoded(record))
        args.out = self.root / "wrong-runtime"
        with patch.object(kernel_sdk, "validate_sdk", return_value=kernel), self.assertRaisesRegex(ValueError, "libgcc"):
            producer.export(args)
        self.assertFalse(args.out.exists())

    def build_app(self, out, source, name="demo", version="1", gui=False):
        args = argparse.Namespace(command="build", out=out, sources=[source], gui=gui, name=name, version=version,
                                  toolchain=self.args.toolchain, ppc_clang=None)
        with patch.dict(os.environ):
            app_build.run(self.sdk, self.manifest, args)

    def test_c_startup(self):
        out = self.root / "ctors"
        source = self.root / "ctor.c"
        write(source, """
static void init(void) {}
void (*entry)(void) __attribute__((section(".ctors"), used)) = init;
int main(void) { return 0; }
""")
        with self.assertRaisesRegex(ValueError, r"\.ctors"):
            self.build_app(out, source)
        self.assertFalse((out / "bin/demo").exists())
        self.assertFalse((out / "repo" / oap.package_filename("demo", "1")).exists())

    def test_gui_c_dialect(self):
        source = self.root / "gui.c"
        write(source, """
#if __STDC_VERSION__ != 201112L || !defined(__STRICT_ANSI__) || _POSIX_C_SOURCE != 200809L
#error expected the desktop C profile
#endif
int main(void) { return 0; }
""")
        self.build_app(self.root / "gui", source, gui=True)

    def test_external_sources(self):
        source = self.root / "external/file.c"
        write(source, '#include <stdio.h>\nint main(void) { return puts(__FILE__); }\n')
        out = self.root / "project/output"
        out.parent.mkdir()
        previous = Path.cwd()
        try:
            os.chdir(out.parent)
            self.build_app(out, source)
        finally:
            os.chdir(previous)
        blob = (out / "repo" / oap.package_filename("demo", "1")).read_bytes()
        self.assertIn(b"/usr/src/source0/file.c", blob)
        record = json.loads((out / "records" / (oap.package_filename("demo", "1") + ".json")).read_bytes())
        self.assertIn(str(source.parent), record["build_roots"])

    def test_publication(self):
        out = self.root / "publish"
        source = self.root / "demo.c"
        write(source, "int main(void) { return 0; }")
        self.build_app(out, source, "demo-2")
        package = out / "repo" / oap.package_filename("demo-2", "1")
        record = out / "records" / (oap.package_filename("demo-2", "1") + ".json")
        program = out / "bin/demo-2"
        original = [path.read_bytes() for path in (package, record, program)]
        write(source, "int main(void) { return 1; }")
        with self.assertRaisesRegex(ValueError, "collision"):
            self.build_app(out, source, "demo", "2-1")
        self.assertFalse((out / "bin/demo").exists())
        self.assertEqual(original, [path.read_bytes() for path in (package, record, program)])

        def check_locked():
            fd = os.open(out / "repo", os.O_RDONLY | os.O_DIRECTORY)
            try:
                with self.assertRaises(BlockingIOError):
                    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            finally:
                os.close(fd)

        replace, index_text = Path.replace, oap.index_text

        def publish(path, target):
            check_locked()
            return replace(path, target)

        def index(*args):
            check_locked()
            return index_text(*args)

        with package.open("rb") as old_package, record.open("rb") as old_record, patch.object(Path, "replace", publish):
            self.build_app(out, source, "demo-2")
            self.assertEqual([old_package.read(), old_record.read()], original[:2])
        self.assertNotEqual(package.read_bytes(), original[0])
        oap.check_producer(package.name, package.read_bytes(), json.loads(record.read_bytes()))
        with patch.object(oap, "index_text", index):
            oap.unsigned_index(out / "repo", "x86_64", 1)
        snapshot = app_sdk.inventory(out)
        write(source, "int main(void) { return 2; }")
        with self.assertRaisesRegex(ValueError, "indexed"):
            self.build_app(out, source, "demo-2")
        self.assertEqual(app_sdk.inventory(out), snapshot)

    def test_launcher(self):
        out = self.root / "launcher"
        source = self.sdk / "examples/app-sdk/hello.c"
        launcher = self.sdk / "examples/app-sdk/sdk-welcome.desktop"
        args = argparse.Namespace(command="build", name="sdk-welcome", version="1", gui=True, sources=[source],
                                  launcher=launcher, out=out, toolchain=self.args.toolchain, ppc_clang=None,
                                  summary="A bilingual welcome window")
        with patch.dict(os.environ):
            app_build.run(self.sdk, self.manifest, args)
            blob = (out / "repo" / oap.package_filename("sdk-welcome", "1")).read_bytes()
            self.assertIn(b"share/applications/sdk-welcome.desktop 0644", blob)
            self.assertIn(launcher.read_bytes(), blob)
            self.assertEqual(oap.parse(blob)["summary"], args.summary)
            args.name = "another"
            with self.assertRaises(ValueError):
                app_build.run(self.sdk, self.manifest, args)
            self.assertFalse((out / "repo" / oap.package_filename("another", "1")).exists())

    def environment(self, project, sdk=None):
        env = dict(os.environ, OK_APP_SDK=str(sdk or self.sdk), OK_APP_ARCH="x86_64", OK_APP_MODE="debug",
                   OK_APP_SHA256=self.pin, OK_APP_TOOLCHAIN=str(self.args.toolchain), HOME=str(project), PYTHONPATH="")
        for name in ("OK_TEST_KERNEL_SDK", "OK_APP_PPC_CLANG", "OK_APP_KERNEL_SHA256", "OK_APP_PROFILES", "OK_APP_DRIVER"):
            env.pop(name, None)
        return env

    def cli(self, directory, *words, success=True):
        env = self.environment(directory)
        result = subprocess.run([self.sdk / "bin/oksdk", *words], env=env, cwd=directory, capture_output=True, text=True)
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        return result.stdout + result.stderr

    def test_tutorial_read_only(self):
        project = self.root / "empty"
        project.mkdir()
        sdk = self.root / "SDK with spaces, relocated"
        shutil.copytree(self.sdk, sdk)
        paths = list(sdk.rglob("*")) + [sdk]
        for path in paths:
            path.chmod(0o555 if path.is_dir() or path.parent == sdk / "bin" else 0o444)
        try:
            script = "\n".join(re.findall(r"```sh\n(.*?)```", (sdk / "docs/SDK_TUTORIAL.md").read_text(), re.S))
            env = self.environment(project, sdk)
            subprocess.run(["sh", "-ec", script], cwd=project, env=env, check=True)
            if shutil.which("pkg-config"):
                env.update(PKG_CONFIG_PATH="", PKG_CONFIG_LIBDIR=str(sdk / "cross/pkgconfig"))
                flags = subprocess.check_output(["pkg-config", "--libs", "--cflags", "okgui", "image"],
                                                env=env, cwd=project, text=True)
                self.assertIn("-lokgui -lharfbuzz -lfreetype", flags)
                self.assertIn("-limage", flags)
            public = oap.read_public(project / "keys/signing.pub")
            snapshot = project / "snapshot"
            snapshot.mkdir()
            greeting = project / "sdk-greeting"
            self.assertEqual(sdk_guest.signed_snapshot(greeting / "build/x86_64/debug", snapshot,
                             json.loads((greeting / "app.json").read_bytes()), self.manifest,
                             project / "keys/signing.pub"), (public, 1))
            self.assertEqual(len(oap.verify_repo(snapshot / "repo", public)), 1)
            names = re.findall(r"^oksdk new (\S+) ", script, re.M)
            self.assertEqual(len(names), 2)
            for name in names:
                out = project / name / "build/x86_64/debug"
                rows = oap.verify_repo(out / "repo", public)
                self.assertEqual([row["name"] for row in rows], [name])
                blob = (out / "repo" / rows[0]["file"]).read_bytes()
                package = oap.parse(blob)
                self.assertEqual(package["exports"], ["bin/" + name])
                self.assertNotIn(name, stage_rootfs.APPS)
                entries = {e["path"]: e.get("data") for e in package["entries"]}
                self.assertIn("NAME_ZH=问候", entries[f"share/applications/{name}.desktop"].decode())
                self.assertIn("share/licenses/musl/COPYRIGHT", entries)
                self.assertEqual(entries["bin/" + name], (out / "bin" / name).read_bytes())
                self.assertNotEqual(entries["bin/" + name], (out / "symbols" / (name + ".debug")).read_bytes())
                command, = json.loads((out / "compile_commands.json").read_bytes())
                self.assertIn(str(sdk / app_sdk.USR / "include"), command["arguments"])
                self.assertIn("-mno-red-zone", command["arguments"])
                self.assertTrue((Path(command["directory"]) / command["file"]).is_file())
            app_sdk.admit(sdk, self.pin, "x86_64", "debug", 1)
        finally:
            for path in reversed(paths):
                if path.is_dir():
                    path.chmod(0o755)

    def test_compare_exports(self):
        candidate = self.root / "candidate"
        shutil.copytree(self.sdk, candidate)
        contract = candidate / "interface.json"
        surface = json.loads(contract.read_bytes())
        self.assertIn("gui_text", surface["symbols"]["libokgui.a"])
        self.assertNotIn("private_toolkit_function", surface["symbols"]["libokgui.a"])
        header = candidate / app_sdk.USR / "include/stdio.h"

        def update():
            write(contract, app_sdk.encoded(surface))
            write(candidate / "manifest.json", app_sdk.encoded(dict(self.manifest, files=app_sdk.inventory(candidate))))

        header.write_text(header.read_text() + "int added(void);\n")
        surface["launcher"]["optional"].append("KEYWORDS")
        update()
        self.assertIn("0 incompatible", self.cli(self.root, "compare", self.sdk, candidate))
        surface["launcher"]["required"].append("NEW")
        surface["package"]["extension"] = ".other"
        surface["symbols"]["libokgui.a"].remove("gui_text")
        header.write_text(header.read_text().replace("int puts(", "long puts("))
        (candidate / "cross/meson.ini").unlink()
        update()
        errors = self.cli(self.root, "compare", self.sdk, candidate, success=False)
        for term in ("launcher.required", "package.extension", "gui_text", "stdio.h", "cross/meson.ini"):
            self.assertIn(term, errors)
        header.write_text("corrupt")
        self.assertIn("inventory", self.cli(self.root, "compare", self.sdk, candidate, success=False))

    def test_project_errors(self):
        self.assertIn("SDK, toolchain", self.cli(self.root, "doctor", "--cxx", "--qemu", "true"))
        self.assertIn("beside app.json", self.cli(self.root, "build", success=False))
        self.assertIn("lowercase", self.cli(self.root, "new", "MyWindow", success=False))
        self.cli(self.root, "new", "mine", "--template", "window")
        project = self.root / "mine"
        self.assertIn("not empty", self.cli(self.root, "new", "mine", success=False))
        self.assertIn("package first", self.cli(project, "repo", "build", "--serial", "1", success=False))
        config = project / "app.json"
        for before, after, message in (("window.c", "bad.c", "missing source"),
                                       ('"sources":', '"files":', "sources array"), ("{", "{?", "line 1")):
            original = config.read_text()
            config.write_text(original.replace(before, after))
            self.assertIn(message, self.cli(project, "lint", success=False))
            config.write_text(original)

    def test_lint_and_doctor(self):
        out = self.cli(self.root, "doctor", "--qemu", "missing-emulator", "--toolchain", self.root, success=False)
        self.assertIn("missing-emulator", out)
        self.assertIn("toolchain", out)
        strip = self.args.toolchain / "bin/x86_64-elf-strip"
        strip.chmod(0o644)
        try:
            self.assertIn("x86_64-elf-strip", self.cli(self.root, "doctor", "--qemu", "true", success=False))
        finally:
            strip.chmod(0o755)
        self.assertIn("SHA-256", self.cli(self.root, "doctor", "--sha256", "bad", success=False))
        self.assertIn("profile", self.cli(self.root, "build", "--arch", "all", success=False))
        self.cli(self.root, "new", "bad.name", success=False)
        self.cli(self.root, "new", "batch")
        config = self.root / "batch/app.json"
        write(config, app_sdk.encoded(dict(json.loads(config.read_bytes()), tests=[dict(args=[], window=True)])))
        self.assertIn("launcher", self.cli(config.parent, "lint", success=False))
        self.cli(self.root, "new", "paint", "--template", "window")
        project = self.root / "paint"
        for name, old, bad in (("app.json", "LicenseRef-Private", "unknown"), ("LICENSE", None, ""),
                ("window.c", "stdio.h", "gui/native.h"), ("window.c", "puts", "private_toolkit_function"),
                ("window.c", "stdio.h", "ok/uapi/seat.h"), ("window.c", "puts", "hb_shape"),
                ("assets/share/applications/paint.desktop", "ICON=app", "ICON=nonexistent"),
                ("assets/share/applications/paint.desktop", "NAME_ZH", "MISSING"),
                ("assets/share/applications/paint.desktop", "bin/paint", "bin/other")):
            path = project / name
            original = path.read_text()
            path.write_text(original.replace(old, bad) if old else bad)
            with self.subTest(name=name, bad=bad):
                self.cli(project, "lint", success=False)
            path.write_text(original)

    def test_console_and_snapshot(self):
        self.cli(self.root, "new", "console")
        project = self.root / "console"
        profiles = dict(x86_64=dict(sdk=str(self.sdk), toolchain=str(self.args.toolchain), sha256=self.pin))
        write(project / "profiles.json", app_sdk.encoded(profiles))
        self.cli(project, "package", "--profiles", "profiles.json")
        out = project / "build/x86_64/debug"
        self.cli(project, "repo", "build", "--serial", "7")
        snapshot = app_sdk.inventory(out)
        write(project / "hello.c", "int main(void) {return 1;}\n")
        self.assertIn("indexed", self.cli(project, "package", success=False))
        self.assertEqual(snapshot, app_sdk.inventory(out))
        self.cli(project, "keygen", "keys")
        package = out / "repo" / oap.package_filename("console", "1.0")
        package.write_bytes(package.read_bytes() + b"changed")
        self.cli(project, "sign", "--key", "keys/signing.key", success=False)
        self.assertFalse((out / "repo/INDEX.sig").exists())

    def test_older_package(self):
        project = self.root / "older"
        self.cli(self.root, "new", project.name)
        # An earlier authenticated export differs by documentation only.
        old = self.root / "old-sdk"
        shutil.copytree(self.sdk, old)
        (old / "docs/STORE.md").write_text("Older documentation.\n")
        pin = write(old / "manifest.json", app_sdk.encoded(dict(self.manifest, files=app_sdk.inventory(old))))
        self.cli(project, "package", "--sdk", old, "--sha256", pin)
        out = project / "build/x86_64/debug"
        name = oap.package_filename(project.name, "1.0")
        package = out / "repo" / name
        record = out / "records" / (name + ".json")
        data = json.loads(record.read_bytes())
        self.assertEqual(data["app_sdk"]["sha256"], pin)
        self.assertEqual(data["project"]["app_json_sha256"], app_sdk.digest(project / "app.json"))
        self.assertNotEqual(pin, self.pin)
        args = ("check-package", package, "--record", record)
        self.assertIn("Accepted", self.cli(project, *args))
        self.assertIn("requested 9.0", self.cli(project, *args, "--target-release", "9.0", success=False))
        for key, value in (("target_release", "0.0"), ("interface", True), ("arch", "ppc"),
                           ("mode", "release"), ("window_version", 0), ("package_format", 2)):
            with self.subTest(key=key):
                changed = dict(data, app_sdk={**data["app_sdk"], key: value})
                write(record, app_sdk.encoded(changed))
                self.assertIn(key.replace("_", " "), self.cli(project, *args, success=False))
        write(record, app_sdk.encoded({k: v for k, v in data.items() if k != "app_sdk"}))
        self.assertIn("Rebuild", self.cli(project, *args, success=False))
        self.assertIn("Rebuild", self.cli(project, "repo", "build", "--serial", "1", success=False))
        self.assertFalse((out / "repo/INDEX").exists())
        write(record, app_sdk.encoded(data))
        self.cli(project, "repo", "build", "--serial", "1")
        incompatible = dict(data, app_sdk={**data["app_sdk"], "target_release": "0.0"})
        write(out / "catalogue.json", app_sdk.encoded({"packages": {name: incompatible}}))
        self.assertIn("target release", self.cli(project, "sign", "--key", "unused", success=False))
        self.assertFalse((out / "repo/INDEX.sig").exists())
        package.write_bytes(package.read_bytes() + b"!")
        self.assertIn("hash differs", self.cli(project, *args, success=False))

    def test_public_header_boundary(self):
        self.cli(self.root, "new", "subset", "--template", "window-cpp")
        project = self.root / "subset"
        source = project / "window.cpp"
        original = source.read_text()
        write(source, original + '\nconst char *label = "private_toolkit_function";\n')
        self.cli(project, "lint")
        write(source, original + '\n#include "nested.h"\n')
        write(project / "nested.h", "#include <unpublished/header.h>\n")
        self.assertIn("unpublished/header.h", self.cli(project, "lint", success=False))

    def test_autoconf_sets_build_machine(self):
        self.cli(self.root, "new", "cross", "--template", "port", "--system", "autoconf")
        project = self.root / "cross"
        src = project / "upstream"
        write(src / "configure", '#!/bin/sh\ntest "$2" = "--build=$(cc -dumpmachine)"\n')
        (src / "configure").chmod(0o755)
        write(src / "Makefile", "all:\n\t$(CC) main.c -o cross\n")
        write(src / "main.c", "int main(void) {return 0;}\n")
        self.cli(project, "build")
        app_build.check(project / "build/x86_64/debug/bin/cross", "x86_64")

    def test_port_systems(self):
        for system in sdk_project.SYSTEMS:
            if system == "cmake" and not shutil.which("cmake"):
                continue
            project = self.root / system
            self.cli(self.root, "new", "sample", "--template", "port", "--system", system, "--dir", project)
            src = project / "upstream"
            write(src / "main.c", "#include <stdio.h>\nint main(void) {return puts(\"hello\");}\n")
            if system == "cmake":
                write(src / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.14)\nproject(sample C)\n"
                      "add_executable(sample main.c)\n")
            else:
                write(src / "Makefile", "all:\n\t$(CC) main.c -o sample\n")
                if system == "autoconf":
                    write(src / "configure", '#!/bin/sh\ntest "$1" = --host=x86_64-linux-musl && test "$CC" = ok-cc\n')
                    (src / "configure").chmod(0o755)
            with self.subTest(system=system):
                self.cli(project, "package")
                out = project / "build/x86_64/debug"
                app_build.check(out / "bin/sample", "x86_64")
                self.assertTrue(json.loads((out / "compile_commands.json").read_bytes()))

    def test_external_store_recipes(self):
        import build_store
        from test_build_store import StoreTests

        fixture = StoreTests()
        fixture.work = self.root / "archives"
        fixture.work.mkdir()
        fixture.ports = ports.load()
        fixture.args = argparse.Namespace(arch="x86_64", mode="debug", archives=fixture.work,
                                          musl_build=self.args.musl_build, toolchain=self.args.toolchain,
                                          ppc_clang=None, softfp_build=None, softfp_manifest_sha256=None)
        for name in ("lua", "nano"):
            project = self.root / name
            shutil.copytree(self.sdk / "examples/sdk-store" / name, project)
            config = json.loads((project / "app.json").read_bytes())
            for port in config["archives"]:
                self.assertEqual(port, {k: fixture.ports[port["name"]][k] for k in port})
            getattr(fixture, name + "_sources")()
            fixture.args.out = self.root / (name + "-store")
            with patch.object(ports, "load", return_value=fixture.ports):
                reference = build_store.build(fixture.args)["package"]
            self.assertIn("checksum", self.cli(project, "package", "--archives", fixture.work, success=False))
            for port in config["archives"]:
                port["sha256"] = fixture.ports[port["name"]]["sha256"]
            write(project / "app.json", app_sdk.encoded(config))
            self.cli(project, "package", "--archives", fixture.work)
            original = fixture.args.out / reference["file"]
            external = project / "build/x86_64/debug/repo" / original.name
            self.assertEqual(app_sdk.digest(external), reference["sha256"], name)
            self.assertEqual(original.read_bytes(), external.read_bytes())
            print("identical model package", name, app_sdk.digest(external))

    def test_consumer_and_packages(self):
        project = self.root / "consumer"
        project.mkdir()
        env = dict(os.environ, OK_APP_SDK=str(self.sdk), OK_APP_ARCH="x86_64", OK_APP_MODE="debug",
                   OK_APP_SHA256=self.pin, OK_APP_TOOLCHAIN=str(self.args.toolchain),
                   HOME=str(project), XMAKE_GLOBALDIR=str(project), PYTHONPATH="")
        for name in ("OK_TEST_KERNEL_SDK", "OK_APP_PPC_CLANG", "OK_APP_KERNEL_SHA256"):
            env.pop(name, None)

        def run(*args):
            subprocess.run(args, cwd=project, check=True, env=env)

        def sdk(*args):
            run(sys.executable, "-IB", self.sdk / "tools/app_sdk.py", "--interface", "1", *args)

        for name in ("hello.c", "button.c", "xmake.lua", "sdk-welcome.desktop"):
            shutil.copyfile(self.sdk / "examples/app-sdk" / name, project / name)
        sdk("configure", "--out", "local")
        sdk("build", "--name", "sdk-welcome", "--version", "1", "--gui", "--launcher", "sdk-welcome.desktop",
            "--out", "with-launcher", "hello.c")
        welcome = project / "with-launcher/repo" / oap.package_filename("sdk-welcome", "1")
        self.assertIn(b"share/applications/sdk-welcome.desktop", welcome.read_bytes())
        run(sys.executable, "-IB", self.sdk / "tools/musl_cc.py", "local/driver.json", "-fsyntax-only", "button.c")
        run(sys.executable, "-IB", self.sdk / "tools/musl_cc.py", "local/driver.json", "-g", "hello.c", "-o", "raw")
        with self.assertRaisesRegex(ValueError, "stripped"):
            app_build.check(project / "raw", "x86_64")
        run("xmake", "build", "-P", ".", "-j1", "sdk-hello")
        sdk("check", "build/bin/sdk-hello")
        filename = oap.package_filename("sdk-hello", "1.0")
        package = project / "build/repo" / filename
        blob = package.read_bytes()
        self.assertEqual(oap.parse(blob)["exports"], ["bin/sdk-hello"])
        sdk("build", "--name", "sdk-hello", "--version", "1.0", "--out", "repeat", "hello.c")
        self.assertEqual(blob, (project / "repeat/repo" / filename).read_bytes())
        record = json.loads((project / "build/records" / (filename + ".json")).read_bytes())
        self.assertEqual(record["sha256"], hashlib.sha256(blob).hexdigest())
        write(project / "catalogue.json", json.dumps({"packages": {filename: record}}))
        sdk("pkg", "keygen", "--out", "keys")
        sdk("pkg", "index", "--arch", "x86_64", "--serial", "1", "--repo", "build/repo")
        sdk("pkg", "sign", "--repo", "build/repo", "--key", "keys/signing.key", "--catalogue", "catalogue.json")
        sdk("pkg", "verify", "--repo", "build/repo", "--pub", "keys/signing.pub")
        sdk("verify")


if __name__ == "__main__":
    unittest.main()
