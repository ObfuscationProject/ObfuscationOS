"""Relocatable build system adapters for one admitted compiler profile."""
from __future__ import annotations

import json
import os
from pathlib import Path

import app_build
import app_sdk
import musl_cc


def generate(root: Path, sdk: dict) -> None:
    arch = sdk["arch"]
    cpu = sdk["toolchain"]["linux_target"].split("-")[0]
    family = {"i386": "x86", "powerpc": "ppc"}.get(cpu, cpu)
    endian = "big" if musl_cc.ELF_IDENTITY[arch][1] == 2 else "little"
    cross = root / "cross"
    (cross / "pkgconfig").mkdir(parents=True)
    for tool in app_sdk.WRAPPERS:
        target = root / "bin" / ("ok-" + tool)
        target.write_text(f'''#!/usr/bin/env -S python3 -IB
from pathlib import Path
import sys
root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "tools"))
import sdk_cross
sys.exit(sdk_cross.invoke(root, "{tool}", sys.argv[1:]))
''')
        target.chmod(0o755)
    (cross / "toolchain.cmake").write_text(f'''set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR {cpu})
get_filename_component(_sdk "${{CMAKE_CURRENT_LIST_DIR}}/.." ABSOLUTE)
set(CMAKE_C_COMPILER "${{_sdk}}/bin/ok-cc")
set(CMAKE_CXX_COMPILER "${{_sdk}}/bin/ok-c++")
set(CMAKE_AR "${{_sdk}}/bin/ok-ar")
set(CMAKE_RANLIB "${{_sdk}}/bin/ok-ranlib")
set(CMAKE_STRIP "${{_sdk}}/bin/ok-strip")
set(CMAKE_FIND_ROOT_PATH "${{_sdk}}/sysroot")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
foreach(kind LIBRARY INCLUDE PACKAGE)
    set(CMAKE_FIND_ROOT_PATH_MODE_${{kind}} ONLY)
endforeach()
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "")
set(ENV{{PKG_CONFIG_LIBDIR}} "${{_sdk}}/cross/pkgconfig")
set(ENV{{PKG_CONFIG_PATH}} "")
''')
    (cross / "meson.ini").write_text(f"""[binaries]
c = '@DIRNAME@/../bin/ok-cc'
cpp = '@DIRNAME@/../bin/ok-c++'
ar = '@DIRNAME@/../bin/ok-ar'
strip = '@DIRNAME@/../bin/ok-strip'
pkg-config = 'pkg-config'

[properties]
needs_exe_wrapper = true
pkg_config_libdir = '@DIRNAME@/pkgconfig'

[built-in options]
default_library = 'static'
b_pie = false

[host_machine]
system = 'linux'
cpu_family = '{family}'
cpu = '{cpu}'
endian = '{endian}'
""")
    links = [name[3:-2] for name in app_sdk.GUI_LIBS]
    defines = sdk["driver"]["defines"][-2:]
    for name, libs, flags in (("okgui", links, defines), ("image", ["image"], [])):
        (cross / f"pkgconfig/{name}.pc").write_text(f'''prefix=${{pcfiledir}}/../../sysroot/usr
includedir=${{prefix}}/include
libdir=${{prefix}}/lib

Name: {name}
Description: ObfuscationOS {arch} {name}
Version: {sdk["interface"]}
Libs: -L${{libdir}} {" ".join("-l" + lib for lib in libs)}
Cflags: -I${{includedir}} {" ".join(flags)}
''')
    (cross / "xmake.lua").write_text(f'''package("okgui")
    set_description("ObfuscationOS {arch} static GUI")
    on_fetch(function (package)
        local usr = path.join(os.scriptdir(), "..", "sysroot", "usr")
        return {{includedirs = {{path.join(usr, "include")}}, linkdirs = {{path.join(usr, "lib")}},
                links = {{"{'", "'.join(links)}"}}, defines = {{"{'", "'.join(d[2:] for d in defines)}"}}}}
    end)
package_end()
''')


def bind(root: Path) -> dict:
    # Native project builds bind once. Independent build systems verify on entry.
    local = os.getenv("OK_APP_DRIVER")
    if local:
        driver = json.loads(Path(local).read_bytes())
        if Path(driver["include"]) != root / app_sdk.USR / "include":
            raise ValueError("driver belongs to a different SDK")
        return driver
    env = os.environ
    sdk = app_sdk.admit(root, env["OK_APP_SHA256"], env["OK_APP_ARCH"], env["OK_APP_MODE"],
                        app_sdk.INTERFACE, env.get("OK_APP_KERNEL_SHA256"))
    clang = env.get("OK_APP_PPC_CLANG")
    driver = app_build.profile(root, sdk, Path(env["OK_APP_TOOLCHAIN"]).resolve(),
                               Path(clang) if clang else None, Path.cwd())
    return {**driver, "cxx": sdk["cxx"]}


def invoke(root: Path, tool: str, args: list[str]) -> int:
    app_build.clean_environment()
    driver = bind(root)
    if tool not in ("cc", "c++"):
        return musl_cc.run([driver["compiler"].removesuffix("gcc") + tool, *args])
    mode, sources, _ = musl_cc.classify(args)
    if tool == "c++":
        driver["defines"] += app_build.cxx_flags(driver, driver["cxx"])
    log = os.getenv("OK_APP_COMMANDS")
    if log and sources:
        for index in sources:
            record = dict(directory=str(Path.cwd()), file=args[index], arguments=musl_cc.compile_command(driver, args))
            with Path(log).open("a") as stream:
                print(json.dumps(record), file=stream)
    if tool == "c++" and mode == "link" and driver["cxx"]:
        lib = Path(driver["lib"])
        args = [str(lib / "crtbegin.o"), *args, str(lib / "crtend.o")]
        driver["supplements"][:0] = [str(lib / p) for p in ("libstdc++.a", *driver["cxx"]["runtimes"])]
    return musl_cc.drive(driver, args)
