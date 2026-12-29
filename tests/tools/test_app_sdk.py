"""Hosted SDK contract checks. Link model objects, never run a target image."""
from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tests/tools")]
import app_build
import app_sdk
import build_desktop
import export_app_sdk as producer
import kernel_sdk
import musl_source
import okpkg
import ports
from static_elf import ELF_PROFILES
from test_managed_init_elf import static_elf


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data.encode() if isinstance(data, str) else data)
    return app_sdk.digest(path)


class ProfileTests(unittest.TestCase):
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
            sdk = dict(arch="ppc", mode="release", driver=dict(abi_flags=musl_source.FLAGS["ppc"], frontend=frontend),
                       toolchain=dict(triple="powerpc-eabi", version="14", sha256=tools))
            (root / "include").mkdir()
            replies = ["powerpc-eabi", "14", str(root / "include"), frontend["target"]]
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

    def test_c_headers_link_from_cxx(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            for source in ("gui/find.c", "gui/widget.c", "image/png_encode.c"):
                subprocess.run(["cc", "-std=c11", "-ffunction-sections", "-c", ROOT / "lib" / source], cwd=work,
                               check=True)
            write(work / "caller.cpp", """
#include <gui/find.h>
#include <gui/appkit.hpp>
#include <image/image.h>
#include <image/png_encode.h>
int main() {
    static_assert(AK_VERSION == 1);
    ak_rect cell{};
    if (ak_cell({0, 0, 50, 50}, 2, 1, 8, 0, 0, &cell)) return 1;
    gui_find bar{};
    gui_find_clear(&bar);
    return png_encode(nullptr, 0, 0, 0, nullptr, nullptr);
}
""")
            subprocess.run(["g++", "-std=c++20", "-I", ROOT / "lib", "caller.cpp", "find.o", "widget.o", "png_encode.o",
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
               "string.h": "#include <stddef.h>\nvoid *memcpy(void *, const void *, size_t);\n",
               "time.h": "", "unistd.h": ""}
    for name, body in headers.items():
        write(usr / "include" / name, body)
    write(usr / "share/licenses/musl/COPYRIGHT", "model")
    lib = usr / "lib"
    lib.mkdir()
    for name, source in (("crt1.o", "extern int main(void); volatile int status = 1; void _start(void) { status = main(); }"),
                         ("crti.o", ""), ("crtn.o", ""), ("puts.o", "int puts(const char *s) { return 0; }")):
        subprocess.run(["cc", "-c", "-xc", "-o", lib / name, "-"], input=source, text=True, check=True)
    subprocess.run(["ar", "rcsD", lib / "libc.a", lib / "puts.o"], check=True)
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
        for name in ("tools/okpkg.py", app_sdk.USR + "lib/libc.a", "xmake/app.lua", "manifest.json"):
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
        for name, field, value in (("libgcc", "version", "0.1"), ("musl", "sha256", "bad")):
            data = json.loads(app_sdk.encoded(self.manifest))
            data["components"][name][field] = value
            pin = write(manifest, app_sdk.encoded(data))
            with self.subTest(name=name), patch.object(app_sdk, "inventory", return_value=data["files"]), \
                    self.assertRaisesRegex(ValueError, name):
                app_sdk.admit(root, pin, "x86_64", "debug", 1)
        arm = dict(self.manifest, arch="arm32", toolchain=dict(self.manifest["toolchain"], triple="arm-none-eabi"),
                   driver=dict(self.manifest["driver"], abi_flags=musl_source.FLAGS["arm32"],
                               user_base="0x10000000", ldflags=["-Wl,--no-enum-size-warning"]))
        with patch.object(app_sdk, "inventory", return_value=arm["files"]):
            pin = write(manifest, app_sdk.encoded(arm))
            with self.assertRaisesRegex(ValueError, "compiler"):
                app_sdk.admit(root, pin, "arm32", "debug", 1)
            arm["driver"]["abi_flags"] = [*musl_source.FLAGS["arm32"], "-fno-short-enums"]
            pin = write(manifest, app_sdk.encoded(arm))
            app_sdk.admit(root, pin, "arm32", "debug", 1)

    def test_export_boundary(self):
        files = self.manifest["files"]
        self.assertEqual({name for name in files if name.startswith(app_sdk.USR + "include/ok/")},
                         {app_sdk.USR + "include/ok/uapi/" + name for name in ("window.h", "input.h")})
        self.assertFalse(any("okcrt" in name or "wayland" in name or "signing.key" in name for name in files))
        self.assertIsNone(self.manifest["cxx"])
        self.assertIn("examples/app-sdk/button.c", files)
        for name in ("welcome", "notes", "pictures", "network", "gallery"):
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
        common = dict(schema=1, architecture="x86_64", mode="debug", status="built-not-executed")
        shared_record = dict(**common, version=musl_source.VERSION, loader_path="/lib/ld-musl-model.so.1",
                             tools={"gcc": {"sha256": gcc}}, files=app_sdk.inventory(shared),
                             commands=[{"log": "configure.log", "argv": [f"LIBCC={default} {support}"]}])
        args.shared_build = shared
        args.shared_manifest_sha256 = write(shared / "manifest.json", app_sdk.encoded(shared_record))
        libraries = hosted / "stage/usr/lib"
        model_archive(libraries / "libstdc++.a", "model_cxx")
        model_archive(libraries / "libsupc++.a", "model_sup")
        headers = hosted / "stage/usr/include/c++" / cxx.VERSION
        write(headers / "vector", "#include <bits/c++config.h>\n")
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
        for name in (*sdk["files"], "manifest.json"):
            data = (args.out / name).read_bytes()
            self.assertNotIn(os.fsencode(self.root), data, name)
            self.assertEqual(data, (repeat.out / name).read_bytes(), name)
        self.assertNotIn(app_sdk.USR + "lib/libc.so", sdk["files"])
        self.assertNotIn(str(shared), json.dumps(sdk))
        driver = app_build.profile(args.out, sdk, args.toolchain, None, self.root)
        source = self.root / "example.cpp"
        write(source, """#include <vector>
extern "C" int model_gcc(), model_support(), model_cxx();
int main() { return model_gcc() + model_support() + model_cxx(); }
""")
        app_build.build(sdk, driver, [source], False, self.root, self.root / "example")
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
        self.assertFalse((out / "repo/demo-1.okpkg").exists())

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
        blob = (out / "repo/demo-1.okpkg").read_bytes()
        self.assertIn(b"/usr/src/source0/file.c", blob)
        record = json.loads((out / "records/demo-1.okpkg.json").read_bytes())
        self.assertIn(str(source.parent), record["build_roots"])

    def test_publication(self):
        out = self.root / "publish"
        source = self.root / "demo.c"
        write(source, "int main(void) { return 0; }")
        self.build_app(out, source, "demo-2")
        package = out / "repo/demo-2-1.okpkg"
        record = out / "records/demo-2-1.okpkg.json"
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

        replace, index_text = Path.replace, okpkg.index_text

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
        okpkg.check_producer(package.name, package.read_bytes(), json.loads(record.read_bytes()))
        with patch.object(okpkg, "index_text", index):
            okpkg.unsigned_index(out / "repo", "x86_64", 1)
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
                                  launcher=launcher, out=out, toolchain=self.args.toolchain, ppc_clang=None)
        with patch.dict(os.environ):
            app_build.run(self.sdk, self.manifest, args)
            blob = (out / "repo/sdk-welcome-1.okpkg").read_bytes()
            self.assertIn(b"share/applications/sdk-welcome.desktop 0644", blob)
            self.assertIn(launcher.read_bytes(), blob)
            args.name = "another"
            with self.assertRaises(ValueError):
                app_build.run(self.sdk, self.manifest, args)
            self.assertFalse((out / "repo/another-1.okpkg").exists())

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
        self.assertIn(b"share/applications/sdk-welcome.desktop", (project / "with-launcher/repo/sdk-welcome-1.okpkg").read_bytes())
        run(sys.executable, "-IB", self.sdk / "tools/musl_cc.py", "local/driver.json", "-fsyntax-only", "button.c")
        run(sys.executable, "-IB", self.sdk / "tools/musl_cc.py", "local/driver.json", "-g", "hello.c", "-o", "raw")
        with self.assertRaisesRegex(ValueError, "stripped"):
            app_build.check(project / "raw", "x86_64")
        run("xmake", "build", "-P", ".", "-j1", "sdk-hello")
        sdk("check", "build/bin/sdk-hello")
        filename = "sdk-hello-1.0.okpkg"
        package = project / "build/repo" / filename
        blob = package.read_bytes()
        self.assertEqual(okpkg.parse(blob)["exports"], ["bin/sdk-hello"])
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
