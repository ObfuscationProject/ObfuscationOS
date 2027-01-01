#!/usr/bin/env python3
"""Standalone ObfuscationOS application SDK consumer. See docs/APP_SDK.md."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

INTERFACE = 1
NO_CXX = "This SDK has no hosted C++ runtime."
CXX_FILES = ("tools/sdk_cxx.py", "examples/sdk-cxx/main.cpp", "examples/sdk-cxx/LICENSE", "examples/sdk-cxx/app.json")
CXX_NOTICES = {
    "COPYING3": "8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903",
    "COPYING.RUNTIME": "9d6b43ce4d8de0c878bf16b54d8e7a10d9bd42b75178153e3af6a815bdc90f74",
}
CXX_CRT = ("mips", "mips64", "ppc")
CXX_SHARED = ("libstdc++.so.6", "libgcc_s.so.1")
CXX_HEADERS = ("vector", "exception", "typeinfo", "atomic", "thread", "iostream", "filesystem", "locale")
TRIPLES = {
    "i386": "i386-elf", "x86_64": "x86_64-elf", "aarch64": "aarch64-elf",
    "arm32": "arm-none-eabi", "rv64": "riscv64-elf", "rv32": "riscv32-elf",
    "loongarch64": "loongarch64-elf", "mips": "mips-elf", "mips64": "mips64-elf", "ppc": "powerpc-eabi",
}
# Admission runs without the producer's musl and desktop recipes.
ABI_FLAGS = {
    "i386": ["-m32", "-march=i686"], "x86_64": ["-m64", "-mno-red-zone"],
    "aarch64": ["-march=armv8-a"], "arm32": ["-march=armv7-a", "-marm", "-mfloat-abi=soft", "-fno-short-enums"],
    "rv64": ["-march=rv64gc", "-mabi=lp64d"], "rv32": ["-march=rv32gc", "-mabi=ilp32d"],
    "loongarch64": ["-march=loongarch64", "-mabi=lp64d", "-msimd=none", "-mno-explicit-relocs"],
    "mips": ["-march=mips32r2", "-mabi=32", "-EB", "-mhard-float", "-mabicalls", "-G0"],
    "mips64": ["-march=mips64r2", "-mabi=64", "-EB", "-mhard-float", "-mabicalls", "-G0"],
    "ppc": ["-mcpu=8548", "-msoft-float", "-mlong-double-64", "-msdata=none"],
}
LDFLAGS = {"arm32": ["-Wl,--no-enum-size-warning"], "mips64": ["-Wl,--oformat=elf64-bigmips"]}
DEFINES = ["-D__linux__=1", "-D__linux=1", "-D__unix__=1", "-D__unix=1", "-DOK_GUI_NATIVE", "-DOK_GUI_SERVER_FRAME"]
PPC_FLAGS = ["--target=powerpc-linux-musl", "-mcpu=8548", "-msoft-float", "-mlong-double-64", "-ftls-model=local-exec"]
BINUTILS = ("ar", "ranlib", "strip", "nm", "readelf", "objcopy", "objdump")
TOOLS = ("gcc", "as", "ld", *BINUTILS)
WRAPPERS = ("cc", "c++", *BINUTILS)
CROSS_FILES = ("cross/toolchain.cmake", "cross/meson.ini", "cross/pkgconfig/okgui.pc",
               "cross/pkgconfig/image.pc", "cross/xmake.lua", *("bin/ok-" + tool for tool in WRAPPERS))
HOST_FILES = (
    "bin/oksdk", "tools/sdk_cross.py", "tools/sdk_project.py", "tools/sdk_guest.py",
    "tools/sdk_reference.py", "tools/sdk_contract.py", "tools/sdk_port.py", "scripts/qemu_distro.py",
    "tools/appkit/window.c", "tools/appkit/window.cpp", "docs/SDK_TUTORIAL.md", "docs/SDK_INTERFACE.md",
    "docs/APP_SDK.md", "docs/STORE.md", "docs/PACKAGES.md", "apps/gui/terminal/wlterm.terminfo",
    "apps/net/net.h", "apps/net/net.c", *("lib/netproto/src/" + name for name in ("text.c", "dns.c", "http.c")),
    *("sdk/templates/repository/" + name for name in ("README.md", "build.sh", ".github/workflows/build.yml")),
    *(f"examples/sdk-store/{name}/{file}" for name in ("lua", "nano") for file in ("app.json", "recipe.py")),
    *("lib/image/" + name for name in ("image.h", "internal.h", "inflate.h", "image.c", "probe.c",
                                        "png.c", "inflate.c", "jpeg.c", "gif.c")),
    "tools/app_sdk.py", "tools/app_build.py", "tools/musl_cc.py", "tools/static_elf.py",
    "tools/oap.py", "tools/release_paths.py", "xmake/app.lua", "tests/packages/oap_cli.c",
    "lib/oap/include/oap/oap.h", "lib/oap/src/crypto.c", "lib/oap/src/format.c",
    "lib/oap/src/text.c", "lib/netproto/include/netproto/netproto.h", "lib/netproto/src/sha256.c",
    "docs/APPKIT.md", "sdk/appkit.symbols",
    "examples/app-sdk/xmake.lua", "examples/app-sdk/hello.c", "examples/app-sdk/button.c",
    "examples/app-sdk/welcome.c", "examples/app-sdk/sdk-welcome.desktop", "examples/app-sdk/notes.c",
    "examples/app-sdk/drawing.c", "examples/app-sdk/files.c", "examples/app-sdk/sound.c", "examples/app-sdk/worker.c",
    "examples/app-sdk/pictures.c", "examples/app-sdk/network.c", "examples/app-sdk/gallery.c",
)
HEADERS = ("audio/audio.h", "gui/appkit.h", "gui/appkit.hpp", "image/image.h",
           "gui/gui.h", "gui/theme.h", "gui/find.h", "image/png_encode.h", "ok/uapi/window.h", "ok/uapi/input.h")
QUEUE_HEADERS = ("eq/eq.h", "ok/uapi/event_queue.h", "ok/uapi/syscall.h")
GUI_LIBS = ("libokgui.a", "libharfbuzz.a", "libfreetype.a")
MUSL_COMPAT = ("libcrypt.a", "libdl.a", "libm.a", "libpthread.a", "libresolv.a", "librt.a", "libutil.a", "libxnet.a")
SOFTFP = "libobfuscation-mips64-softfp.a"
USR = "sysroot/usr/"
FONTS = ("NotoSans-Regular-subset.ttf", "NotoSansMonoCJKsc-subset.otf")


def digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def encoded(record: dict) -> bytes:
    return (json.dumps(record, sort_keys=True, indent=2) + "\n").encode()


def inventory(root: Path) -> dict[str, str]:
    def raise_error(error):
        raise error

    result = {}
    for directory, dirs, files in os.walk(root, onerror=raise_error):
        for name in dirs + files:
            path = Path(directory) / name
            if path.is_symlink() or not (path.is_dir() or path.is_file()):
                raise ValueError(f"invalid SDK entry: {path}")
        if not dirs and not files:
            raise ValueError(f"empty SDK directory: {directory}")
        for name in files:
            path = Path(directory) / name
            relative = path.relative_to(root).as_posix()
            if relative != "manifest.json":
                result[relative] = digest(path)
    return result


def cxx_strip(arch: str, default: str) -> str:
    # The bare-metal MIPS strip rewrites Linux symbol and program headers.
    if arch in ("mips", "mips64"):
        tool = shutil.which("llvm-strip-18") or shutil.which("llvm-strip")
        if not tool:
            raise ValueError("hosted MIPS requires llvm-strip on PATH")
        return tool
    return default


def supplements(arch: str) -> list[str]:
    if arch == "mips64":
        return ["libokgui-runtime.a", SOFTFP]
    if arch in ("mips", "ppc", "rv32"):
        return ["libapp-atomic.a"]
    return []


def required_files(arch: str, cxx: dict | None) -> set[str]:
    libs = ["crt1.o", "crti.o", "crtn.o", "libc.a", *MUSL_COMPAT, "libgcc.a", "libimage.a", *GUI_LIBS, *supplements(arch)]
    headers = ["unistd.h", "errno.h", "time.h", "stdint.h", "stdio.h", *HEADERS, *QUEUE_HEADERS]
    extra = set()
    if cxx is not None:
        extra.update(CXX_FILES)
        extra.update(USR + "share/licenses/libstdcxx/" + name for name in CXX_NOTICES)
        libs += ["cxx/libc.so", *("cxx/" + name for name in cxx["shared"])]
        if arch in ("aarch64", "arm32"):
            libs.append("cxx/arm.ld")
        if arch in CXX_CRT:
            libs += ["cxx/" + name for name in ("crt1.o", "crti.o", "crtn.o", "libc.a")]
        if arch == "ppc":
            libs.append("cxx/ppc_eabi.o")
        if arch in ("mips", "mips64"):
            libs.append("cxx/support.o")
        libs += ["libstdc++.a", "libsupc++.a", "crtbegin.o", "crtend.o", *cxx["runtimes"]]
        prefix = f'c++/{cxx["version"]}/'
        headers.extend(prefix + name for name in (*CXX_HEADERS, *QUEUE_HEADERS))
        headers.append(prefix + cxx["host"] + "/bits/c++config.h")
        if arch == "i386":
            headers.append(prefix + cxx["host"] + "/bits/alltypes.h")
    softfp = ("COPYING", "COPYING3", "COPYING.LIB", "COPYING3.LIB", "COPYING.RUNTIME") if arch == "mips64" else ()
    return {*HOST_FILES, *CROSS_FILES, *extra, "interface.json", "docs/SDK_REFERENCE.md", USR + "include/appkit/appkit.h",
            *(USR + "share/licenses/gcc-soft-fp/" + name for name in softfp),
            "static-exec.ld", USR + "share/licenses/ObfuscationOS/LICENSE",
            USR + "share/licenses/gcc/COPYING3", USR + "share/licenses/gcc/COPYING.RUNTIME",
            USR + "share/licenses/musl/COPYRIGHT", USR + "share/licenses/musl/NOTICES",
            USR + "share/licenses/freetype/LICENSE.TXT",
            USR + "share/licenses/freetype/FTL.TXT", USR + "share/licenses/harfbuzz/COPYING",
            USR + "share/licenses/noto-sans/LICENSE", USR + "share/licenses/noto-sans-mono-cjk/LICENSE",
            *(USR + "include/" + name for name in headers), *(USR + "lib/" + name for name in libs),
            *(USR + "share/fonts/okgui/" + name for name in FONTS)}


def admit(root: Path, sha256: str, arch: str, mode: str, interface: int,
          kernel_sha256: str | None = None, target_release: str | None = None) -> dict:
    """Use a caller-held pin. Never import or run a payload during admission."""
    path = root / "manifest.json"
    if root.is_symlink() or path.is_symlink() or not path.is_file():
        raise ValueError(f"expected a regular {path} in the unpacked SDK. Check OK_APP_SDK or --sdk")
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != sha256:
        raise ValueError("application SDK manifest SHA-256 mismatch. Check OK_APP_SHA256 against the trusted manifest pin, not the archive hash.")
    data = json.loads(raw)
    if not isinstance(data, dict) or raw != encoded(data):
        raise ValueError("non-canonical application SDK manifest")
    expected = {"name": "ObfuscationOS-app-sdk", "schema": 1, "interface": INTERFACE,
                "arch": arch, "mode": mode, "backend": "native", "package_format": 1}
    if arch not in TRIPLES or mode not in ("debug", "release") or type(interface) is not int or interface != INTERFACE:
        raise ValueError("unsupported application SDK profile or interface")
    for name, value in expected.items():
        if type(data.get(name)) is not type(value) or data[name] != value:
            raise ValueError(f"application SDK {name} mismatch. Requested {value!r}, export has {data.get(name)!r}.")
    try:
        release = data.get("target_release")
        if (not isinstance(release, str) or not re.fullmatch(r"[0-9][A-Za-z0-9.+-]{0,63}", release)
                or release != data["components"]["ObfuscationOS"]["version"]):
            raise ValueError("The SDK has no consistent system release target. Use a current export.")
        if target_release is not None and release != target_release:
            raise ValueError(f"This SDK targets ObfuscationOS {release}, but you requested {target_release}.")
        kernel, tools, driver = data["kernel_sdk"], data["toolchain"], data["driver"]
        if (not re.fullmatch("[0-9a-f]{64}", kernel["sha256"]) or
                (kernel_sha256 is not None and kernel["sha256"] != kernel_sha256) or
                type(kernel["abi"]) is not int or kernel["abi"] < 1 or not kernel["version"] or
                type(kernel["window_version"]) is not int or kernel["window_version"] != 3):
            raise ValueError("kernel SDK identity mismatch")
        cpu = TRIPLES[arch].split("-")[0]
        linux = cpu + ("-linux-musleabi" if arch == "arm32" else "-linux-musl")
        if (tools["triple"] != TRIPLES[arch] or tools["linux_target"] != linux or
                not isinstance(tools["version"], str) or not tools["version"] or
                any(not re.fullmatch("[0-9a-f]{64}", tools["sha256"][tool]) for tool in TOOLS) or
                driver["abi_flags"] != ABI_FLAGS[arch] or driver["defines"] != DEFINES or
                driver["ldflags"] != LDFLAGS.get(arch, []) or
                type(driver["elf_abi_version"]) is not int or
                driver["elf_abi_version"] != int(arch in ("mips", "mips64")) or
                driver["user_base"] != ("0x10000000" if arch in ("aarch64", "arm32") else "0x40000000") or
                (driver["frontend"] is not None) != (arch == "ppc")):
            raise ValueError("application SDK compiler profile mismatch")
        if arch == "ppc":
            frontend = driver["frontend"]
            if (frontend["target"] != "powerpc-unknown-linux-musl" or frontend["flags"] != PPC_FLAGS or
                    not frontend["version"] or not re.fullmatch("[0-9a-f]{64}", frontend["sha256"])):
                raise ValueError("invalid ppc frontend")
        cxx = data["cxx"]
        if cxx is not None:
            host = {"i386": "i686-linux-musl", "ppc": "powerpc-linux-muslsf"}.get(arch, linux)
            loader = "powerpc-sf" if arch == "ppc" else cpu
            if (cxx["host"] != host or cxx["version"] != tools["version"] or
                    cxx["loader"] != f"/lib/ld-musl-{loader}.so.1" or
                    cxx["shared"] not in ([], list(CXX_SHARED)) or
                    not isinstance(cxx["runtimes"], list) or
                    cxx["runtimes"] != [f"cxx/runtime-{i}.a" for i in range(len(cxx["runtimes"]))] or
                    (arch in CXX_CRT and not cxx["runtimes"]) or
                    not isinstance(cxx["binutils"], dict) or set(cxx["binutils"]) - {"as", "ld"} or
                    any(not re.fullmatch("[0-9a-f]{64}", pin)
                        for pin in (cxx["gxx_sha256"], *cxx["binutils"].values())) or
                    data["components"]["libstdcxx"] != data["components"]["libgcc"] or
                    any(data["files"].get(USR + "share/licenses/libstdcxx/" + name) != pin
                        for name, pin in CXX_NOTICES.items())):
                raise ValueError("invalid hosted libstdc++ profile")
        required = required_files(arch, cxx)
        if not required.issubset(data["files"]):
            raise ValueError("application SDK missing required files")
        components = ["ObfuscationOS", "musl", "libgcc", "freetype", "harfbuzz", "noto-sans", "noto-sans-mono-cjk"]
        if arch == "mips64":
            components.append("gcc-soft-fp")
        if data["cxx"] is not None:
            components.append("libstdcxx")
        for name in components:
            component = data["components"][name]
            if (not isinstance(component["version"], str) or not component["version"] or
                    not isinstance(component["license"], str) or not component["license"]):
                raise ValueError(f"incomplete SDK component: {name}")
            if name != "ObfuscationOS" and not re.fullmatch("[0-9a-f]{64}", component["sha256"]):
                raise ValueError(f"invalid SDK component source SHA-256: {name}")
        if data["components"]["libgcc"]["version"] != tools["version"]:
            raise ValueError("libgcc version mismatch")
        if data["cxx"] is not None and data["components"]["libstdcxx"]["version"] != data["cxx"]["version"]:
            raise ValueError("libstdc++ version mismatch")
    except (KeyError, TypeError) as error:
        raise ValueError("incomplete SDK manifest") from error
    actual = inventory(root)
    if actual != data["files"]:
        changed = sorted(k for k in actual.keys() | data["files"].keys() if actual.get(k) != data["files"].get(k))
        raise ValueError(f"application SDK inventory or file SHA-256 mismatch at {changed[0]}. "
                         "Unpack a fresh authenticated SDK and keep projects outside it.")
    return data


def package_target(sdk: dict) -> dict:
    """Record the admitted export, without local paths or the unrelated module ABI."""
    return {key: sdk[key] for key in ("target_release", "interface", "arch", "mode", "package_format")} | {
        "window_version": sdk["kernel_sdk"]["window_version"],
        "sha256": hashlib.sha256(encoded(sdk)).hexdigest()}


def check_target(filename: str, producer: dict, sdk: dict) -> None:
    origin = producer.get("app_sdk") if isinstance(producer, dict) else None
    if (not isinstance(origin, dict) or not isinstance(origin.get("sha256"), str)
            or not re.fullmatch("[0-9a-f]{64}", origin["sha256"])):
        raise ValueError(f"{filename} lacks an SDK target record. Rebuild it with a current application SDK.")
    for key, expected in package_target(sdk).items():
        # An older pin is fine when the complete application contract still matches.
        if key != "sha256" and (type(origin.get(key)) is not type(expected) or origin[key] != expected):
            field = key.replace("_", " ")
            raise ValueError(f"{filename} requires {field} {origin.get(key, 'unknown')}, "
                             f"but this SDK targets {expected}. Rebuild for ObfuscationOS {sdk['target_release']}.")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sdk", "sha256", "arch", "mode"):
        default = os.getenv("OK_APP_" + name.upper())
        parser.add_argument("--" + name, default=default, required=not default)
    parser.add_argument("--interface", type=int, required=True)
    parser.add_argument("--kernel-sha256", default=os.getenv("OK_APP_KERNEL_SHA256"))
    parser.add_argument("--target-release", default=os.getenv("OK_APP_TARGET_RELEASE"))
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("verify")
    sub.add_parser("check").add_argument("program", type=Path)
    sub.add_parser("pkg").add_argument("args", nargs=argparse.REMAINDER)
    for name in ("configure", "build"):
        p = sub.add_parser(name)
        p.add_argument("--toolchain", type=Path, default=os.getenv("OK_APP_TOOLCHAIN"))
        p.add_argument("--ppc-clang", type=Path, default=os.getenv("OK_APP_PPC_CLANG"))
        p.add_argument("--out", type=Path, required=True)
        if name == "build":
            p.add_argument("--name", required=True)
            p.add_argument("--version", required=True)
            p.add_argument("--summary", default="")
            p.add_argument("--gui", action="store_true")
            p.add_argument("--launcher", type=Path)
            p.add_argument("sources", type=Path, nargs="+")
    args = parser.parse_args()
    root = Path(args.sdk)
    sdk = admit(root, args.sha256, args.arch, args.mode, args.interface, args.kernel_sha256, args.target_release)
    if args.command == "verify":
        print(f"Admitted application interface {INTERFACE} for ObfuscationOS {sdk['target_release']} "
              f"on {args.arch}/{args.mode}.")
        return 0
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(root.resolve() / "tools"))
    if args.command == "pkg":
        import oap
        sys.argv = ["oap.py", *args.args]
        return oap.main(sdk)
    import app_build
    if args.command == "check":
        print(json.dumps(app_build.check(args.program, args.arch), sort_keys=True))
    else:
        if not args.toolchain:
            parser.error("--toolchain or OK_APP_TOOLCHAIN is required")
        app_build.run(root.resolve(), sdk, args)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as error:
        sys.exit(f"app_sdk: {error.cmd[0]} failed (exit {error.returncode}). See the diagnostic above.")
    except (OSError, ValueError) as error:
        sys.exit(f"app_sdk: {error}")
