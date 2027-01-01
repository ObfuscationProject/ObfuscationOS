#!/usr/bin/env python3
"""Export one musl application SDK from an admitted native desktop build."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import app_sdk
import build_desktop
import kernel_sdk
import musl_cc
import musl_source
import oap
import ports
import sdk_contract
import sdk_cross
import sdk_reference
from build_musl_probe import admit_musl_build
from release_paths import check_paths
from stage_rootfs import VERSION

ROOT = Path(__file__).resolve().parents[1]


def install(source: Path, target: Path, expected: str | None = None) -> None:
    if source.is_symlink() or not source.is_file():
        raise ValueError(f"expected a regular input: {source}")
    target.parent.mkdir(parents=True, exist_ok=True)
    with target.open("xb") as output:
        output.write(source.read_bytes())
    if expected is not None and app_sdk.digest(target) != expected:
        raise ValueError(f"SDK input checksum mismatch: {source}")


def artifact(directory: Path, files: dict, name: str, target: Path) -> None:
    source = directory / name
    if not files.get(name) or source.resolve() != source or not source.is_relative_to(directory):
        raise ValueError(f"unrecorded or redirected SDK input: {name}")
    install(source, target, files[name])


# Only program requests and the input codes they can receive cross the boundary.
WINDOW_CONSTANTS = """
UAPI_VERSION MAX_RECORD MAX_BUFFERS MAX_DAMAGE MAX_EDGE MAX_QUEUED TEXT_CAPACITY TYPE_CAPACITY
MAX_CLIPBOARD MAX_PTY_TEXT ROLE_PROGRAM KIND_TOPLEVEL KIND_POPUP RELEASE_CANCELLED
EVENT_CONFIGURE EVENT_CLOSE EVENT_BUFFER_RELEASED EVENT_DISMISSED EVENT_DESKTOP_ENDED EVENT_FOCUS
EVENT_KEY EVENT_BUTTON EVENT_POINTER EVENT_WHEEL EVENT_SYNC_LOST EVENT_CLIPBOARD EVENT_FRAME
EVENT_OUTPUT_CHANGED EVENT_KEY_CONSUMED EVENT_REPEAT_STOP KEY_DISPATCHED
KEY_FORWARD KEY_CONSUME
IOC_CONNECT IOC_CREATE_WINDOW IOC_DESTROY_WINDOW IOC_SET_WINDOW IOC_CREATE_BUFFER IOC_DESTROY_BUFFER
IOC_PRESENT IOC_ACT IOC_SET_CLIPBOARD IOC_GET_CLIPBOARD IOC_GET_OUTPUT IOC_REPOSITION IOC_SET_TEXT_FIELD
IOC_RETURN_KEY IOC_GET_BUDGET IOC_BEGIN_PTY_FIELD IOC_WRITE_PTY_TEXT
""".split()
WINDOW_RECORDS = """
connect reposition create set budget buffer rectangle present text_field pty_field pty_text
return_key event output action clipboard
""".split()


def program_headers(sdk: Path, kernel: dict, include: Path) -> None:
    destination = include / "ok/uapi"
    destination.mkdir(parents=True)
    for name in ("input", "window"):
        path = sdk / "include/ok/uapi" / (name + ".h")
        if kernel["files"].get(f"include/ok/uapi/{name}.h") != app_sdk.digest(path):
            raise ValueError(f"missing or changed {name} UAPI")
        guard = "OK_UAPI_" + name.upper() + "_H"
        code, directives = kernel_sdk.uapi_contract_directives(
            path, guard, ["#ifndef " + guard, "#endif"], name)
        lines = ["#ifndef " + guard, "#define " + guard, "", "#include <stdint.h>", ""]
        if name == "input":
            lines += [s for s in directives if s.startswith(("#define OK_INPUT_KEY_", "#define OK_INPUT_BTN_"))]
            if not any(s.startswith("#define OK_INPUT_BTN_LEFT ") for s in lines):
                raise ValueError("missing input codes")
        else:
            names = {"OK_WINDOW_" + suffix for suffix in WINDOW_CONSTANTS}
            groups = ("CREATE_", "SET_", "STATE_", "CURSOR_", "FORMAT_", "FIELD_", "MODIFIER_", "ACTION_", "EDGE_")
            names.update(k for k in kernel_sdk.WINDOW_DEFINES if k.removeprefix("OK_WINDOW_").startswith(groups))
            defines = [s for s in directives if s.startswith("#define ") and s.split()[1] in names]
            if len(defines) != len(names):
                raise ValueError("incomplete program window constants")
            lines.extend(defines)
            for record in WINDOW_RECORDS:
                matches = re.findall(r"\bstruct ok_window_" + record + r"\s*\{[^{}]*\}\s*;", code)
                if len(matches) != 1:
                    raise ValueError(f"missing or duplicate window record: {record}")
                lines += ["", *(s.rstrip() for s in matches[0].splitlines())]
        (destination / path.name).write_text("\n".join([*lines, "", "#endif", ""]))


def driver_settings(profile: dict, frontend: dict | None) -> dict:
    driver = {name: profile[name] for name in ("abi_flags", "defines", "ldflags", "elf_abi_version", "user_base")}
    driver["frontend"] = None if not frontend else {
        name: frontend[name] for name in ("flags", "target", "sha256", "version")}
    driver["defines"] = [*driver["defines"], "-DOK_GUI_NATIVE", "-DOK_GUI_SERVER_FRAME"]
    if profile["arch"] == "arm32":
        driver["abi_flags"] = [*driver["abi_flags"], "-fno-short-enums"]
        driver["ldflags"] = [*driver["ldflags"], "-Wl,--no-enum-size-warning"]
    if profile["arch"] == "loongarch64":
        driver["abi_flags"] = [*driver["abi_flags"], "-mno-explicit-relocs"]
    return driver


def queue_headers(sdk: Path, kernel: dict, include: Path) -> None:
    # eq_errno translates the queue's kernel error numbers on MIPS. Export
    # just the constants it uses, without exposing the native syscall API.
    header = ROOT / "lib/eq/eq.h"
    install(header, include / "eq/eq.h")
    prefix = "include/ok/uapi/"
    target = include / "ok/uapi"
    artifact(sdk, kernel["files"], prefix + "event_queue.h", target / "event_queue.h")
    path = sdk / prefix / "syscall.h"
    if kernel["files"].get(prefix + "syscall.h") != app_sdk.digest(path):
        raise ValueError("changed queue error definitions")
    names = set(re.findall(r"EQ_ERROR\((E[A-Z]+)\)", header.read_text()))
    values = dict(re.findall(r"^#define OK_(E[A-Z]+) (\d+)$", path.read_text(), re.M))
    if not names or not names <= values.keys():
        raise ValueError("missing queue error definitions")
    (target / "syscall.h").write_text("".join(f"#define OK_{name} {values[name]}\n" for name in sorted(names)))


def export_cxx(args, usr: Path, profile: dict, compiler_hash: str) -> dict | None:
    inputs = (args.libstdcxx_build, args.libstdcxx_manifest_sha256, args.shared_build, args.shared_manifest_sha256)
    if not any(inputs):
        return None
    if not all(inputs):
        raise ValueError("libstdc++ requires both the hosted and shared musl builds and their manifest pins")
    from build_libstdcxx import HOSTS, VERSION as cxx_version, TOP, UNWINDER_PROFILES, admit
    from build_shared_musl_tests import admit_shared
    build, shared = args.libstdcxx_build.resolve(), args.shared_build.resolve()
    musl = admit_shared(shared, args.shared_manifest_sha256, args.arch, args.mode)
    record = admit(build, args.libstdcxx_manifest_sha256, args.arch, args.shared_manifest_sha256)
    if (record["mode"] != args.mode or record["host"] != HOSTS[args.arch] or
            record["compiler"]["sha256"] != compiler_hash or musl["tools"]["gcc"]["sha256"] != compiler_hash or
            record["archive_sha256"] != json.loads((ROOT / "ports/libstdcxx/port.json").read_bytes())["sha256"]):
        raise ValueError("libstdc++ profile, compiler or source mismatch")
    if musl["source_inspection"]["archive_sha256"] != musl_source.source_pin()["archive_sha256"]:
        raise ValueError("shared musl source mismatch")
    for name, pin in app_sdk.CXX_NOTICES.items():
        install(build / "work/source" / TOP / name, usr / "share/licenses/libstdcxx" / name, pin)
    for name in record["files"]:
        if name.startswith(f"stage/usr/include/c++/{cxx_version}/"):
            artifact(build, record["files"], name, usr / name.removeprefix("stage/usr/"))
    lib = usr / "lib"
    for name in ("libstdc++.a", "libsupc++.a"):
        artifact(build, record["files"], record["library_dir"] + "/" + name, lib / name)
    libgcc_hash = app_sdk.digest(lib / "libgcc.a")
    default = "runtime-inputs/default-libgcc/libgcc.a"
    if default in musl["files"] and musl["files"][default] != libgcc_hash:
        raise ValueError("shared musl libgcc mismatch")
    expected = list(musl["_runtimes"])
    if args.arch in UNWINDER_PROFILES:
        expected.insert(0, str(build / "stage/usr/lib/unwind/libgcc_unwind.a"))
    if args.arch not in ("mips", "mips64"):
        expected.append(record["runtime"]["libgcc"])
    if record["runtime"]["link_libraries"] != expected:
        raise ValueError("incorrect libstdc++ runtime order or unwinder")
    runtimes = []
    private = ["libstdc++.a", "libsupc++.a"]
    compiler_strip = profile["compiler"].removesuffix("gcc") + "strip"
    strip = app_sdk.cxx_strip(args.arch, compiler_strip)
    for value in record["runtime"]["link_libraries"]:
        path = Path(value)
        if value == record["runtime"]["libgcc"]:
            if record["runtime"]["libgcc_sha256"] != libgcc_hash:
                raise ValueError("libstdc++ libgcc mismatch")
            continue
        if path == shared / default and value in musl["_runtimes"]:
            continue
        name = f"cxx/runtime-{len(runtimes)}.a"
        if value in musl["_runtimes"]:
            artifact(shared, musl["files"], str(path.relative_to(shared)), lib / name)
        elif path == build / "stage/usr/lib/unwind/libgcc_unwind.a":
            artifact(build, record["files"], str(path.relative_to(build)), lib / name)
        else:
            raise ValueError(f"unknown libstdc++ runtime: {value}")
        runtimes.append(name)
        # LLVM 18 leaves empty DWARF macro groups in the PIC libgcc archive.
        if path == shared / "runtime-inputs/pic-libgcc/libgcc_pic.a":
            subprocess.run([compiler_strip, "-D", "--strip-debug", lib / name], env=ports.clean_env(), check=True)
        else:
            private.append(name)
    # Keep the shared profile out of ok-cc's library search path. MIPS
    # needs abicalls objects, and PowerPC needs the secure PLT startup.
    inputs = ["libc.so"]
    if args.arch in app_sdk.CXX_CRT:
        inputs += ["libc.a", "crt1.o", "crti.o", "crtn.o"]
        private.extend("cxx/" + name for name in inputs[1:])
    for name in inputs:
        artifact(shared, musl["files"], app_sdk.USR + "lib/" + name, lib / "cxx" / name)
    if args.arch in ("aarch64", "arm32"):
        install(ROOT / "ports/musl/cxx-arm.ld", lib / "cxx/arm.ld")
    shared_libs = []
    for soname in app_sdk.CXX_SHARED:
        for directory, manifest, prefix in ((build, record, record["library_dir"]), (shared, musl, "sysroot/usr/lib")):
            matches = [n for n in manifest["files"] if re.fullmatch(re.escape(prefix + "/" + soname) + r"(?:\.\d+)*", n)]
            if matches:
                if len(matches) != 1:
                    raise ValueError("ambiguous shared runtime: " + soname)
                artifact(directory, manifest["files"], matches[0], lib / "cxx" / soname)
                shared_libs.append(soname)
                break
    override = musl.get("linker_override") or {}
    binutils = {tool: override[key] for tool, key in (("ld", "linker_sha256"), ("as", "assembler_sha256"))
                if override.get(key)}
    flags = [f for f in musl["cflags"] if f.startswith(("-m", "-B", "-Wa,")) or f in ("-EB", "-G0")]
    compiler = profile["compiler"]
    gxx = Path(compiler.removesuffix("gcc") + "g++")
    sources = ROOT / "tests/musl/shared"
    common = [compiler, *flags, "-Os", "-ffunction-sections", "-fdata-sections", "-c"]
    for obj, macro in (("crtbegin.o", "BEGIN"), ("crtend.o", "END")):
        tls = ["-include", ROOT / "ports/musl/cxx-rv64.h"] if args.arch == "rv64" and macro == "BEGIN" else []
        command = [*common, *tls, "-DCXX_CRT_" + macro, "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
                   "-fno-exceptions", sources / "cxx_crt.c", "-o", lib / obj]
        subprocess.run(command, env=ports.clean_env(), check=True)
    if args.arch == "ppc":
        subprocess.run([*common, sources / "ppc_eabi.c", "-o", lib / "cxx/ppc_eabi.o"],
                       env=ports.clean_env(), check=True)
    if args.arch in ("mips", "mips64"):
        # The Linux linker needs symbols ordered by the matching assembler.
        subprocess.run([*common, "-nostdinc", "-isystem", usr / "include", "-isystem", profile["compiler_include"],
                        ROOT / "ports/python/runtime.c", "-o", lib / "cxx/support.o"], env=ports.clean_env(), check=True)
    subprocess.run([strip, "--strip-unneeded", *(lib / "cxx" / name for name in ["libc.so", *shared_libs])],
                   env=ports.clean_env(), check=True)
    subprocess.run([strip, "-D", "--strip-debug", *(lib / name for name in private)], env=ports.clean_env(), check=True)
    return {"version": cxx_version, "host": record["host"], "runtimes": runtimes, "loader": musl["loader_path"],
            "gxx_sha256": app_sdk.digest(gxx), "binutils": binutils, "shared": shared_libs}


def install_runtime(args, desktop: dict, tools: dict, usr: Path) -> None:
    if args.arch != "mips64":
        if args.softfp_build or args.softfp_manifest_sha256 or desktop["compiler_runtime_supplement"]:
            raise ValueError("soft-fp supplement is only for mips64")
        return
    from mips64_softfp import admit
    if not args.softfp_build or not args.softfp_manifest_sha256:
        raise ValueError("mips64 needs a pinned soft-fp build")
    archive, runtime = admit(args.softfp_build, args.softfp_manifest_sha256, args.arch, args.mode, Path(tools["compiler"]))
    expected = desktop["compiler_runtime_supplement"]
    if not expected or expected["manifest_sha256"] != args.softfp_manifest_sha256:
        raise ValueError("desktop soft-fp identity mismatch")
    install(archive, usr / "lib" / app_sdk.SOFTFP, expected["archive_sha256"])
    for name in runtime["files"]:
        if name.startswith(app_sdk.USR + "share/licenses/gcc-soft-fp/"):
            artifact(args.softfp_build.resolve(), runtime["files"], name, usr / name.removeprefix(app_sdk.USR))


def produce(args, root: Path) -> dict:
    arch, mode = args.arch, args.mode
    musl, desktop, sdk = args.musl_build.resolve(), args.desktop_build.resolve(), args.kernel_sdk.resolve()
    tools = ports.fallback_toolchain(args.toolchain, arch)
    compiler = Path(tools["compiler"])
    kernel = kernel_sdk.validate_sdk(sdk, arch, mode, compiler)
    kernel_pin = app_sdk.digest(sdk / "manifest.json")
    libc = admit_musl_build(musl, arch)
    apps = build_desktop.admit(desktop, args.desktop_manifest_sha256, arch, mode, "native")
    if (apps["kernel_sdk_manifest_sha256"] != kernel_pin or
            apps["window_header_sha256"] != kernel["files"][build_desktop.WINDOW_HEADER] or
            apps["musl_manifest_sha256"] != app_sdk.digest(musl / "manifest.json") or libc["mode"] != mode):
        raise ValueError("desktop kernel SDK or musl identity mismatch")
    frontend = musl_source.ppc_frontend(arch, args.ppc_clang, required=True)
    if (libc["compiler"] != {"triple": tools["triple"], "version": tools["version"]} or
            libc["cflags"] != musl_source.FLAGS[arch] + ["-O2"] + (["-g"] if mode == "debug" else []) or
            libc["ldflags"] != (["-Wl,--oformat=elf64-bigmips"] if arch == "mips64" else []) or
            any(tools["tool_sha256"][k] != libc["tool_sha256"][k] for k in ("gcc", "ar", "as", "ld", "ranlib")) or
            apps["toolchain"]["tool_sha256"] != tools["tool_sha256"] or
            (apps["frontend"] or {}).get("sha256") != (frontend or {}).get("sha256")):
        raise ValueError("application compiler or ABI mismatch")
    profile = ports.driver_profile(arch, musl, libc, tools, frontend, [], root)
    settings = driver_settings(profile, frontend)
    usr = root / app_sdk.USR
    lib = usr / "lib"
    for name in libc["files"]:
        if (name.startswith(app_sdk.USR + "include/") or name == app_sdk.USR + "share/licenses/musl/COPYRIGHT" or
                re.fullmatch(r"sysroot/usr/lib/(?:crt[1in]\.o|lib\w+\.a)", name)):
            artifact(musl, libc["files"], name, root / name)
    libgcc = subprocess.check_output([compiler, *profile["abi_flags"], "-print-libgcc-file-name"], text=True).strip()
    install(Path(libgcc).resolve(), lib / "libgcc.a", libc["compiler_runtime"]["sha256"])
    install_runtime(args, apps, tools, usr)
    for name in (*app_sdk.GUI_LIBS, *(["libokgui-runtime.a"] if arch == "mips64" else [])):
        artifact(desktop, apps["libraries"], "lib/" + name, lib / name)
    share = ["licenses/freetype/LICENSE.TXT", "licenses/freetype/FTL.TXT", "licenses/harfbuzz/COPYING"]
    for port, name in build_desktop.FONT_FILES.items():
        share.extend([f"fonts/okgui/{name}", f"licenses/{port}/LICENSE"])
    for name in share:
        artifact(desktop, apps["files"], "stage/share/" + name, usr / "share" / name)
    for name in app_sdk.HOST_FILES:
        install(ROOT / name, root / name)
    (root / "bin/oksdk").chmod(0o755)
    (root / "sdk/templates/repository/build.sh").chmod(0o755)
    install(ROOT / "tools/appkit/appkit.h", usr / "include/appkit/appkit.h")
    for name in app_sdk.HEADERS:
        if not name.startswith("ok/"):
            install(ROOT / "lib" / name, usr / "include" / name, apps["sources"]["lib/" + name])
    program_headers(sdk, kernel, usr / "include")
    queue_headers(sdk, kernel, usr / "include")
    install(ports.LINKER_SCRIPT, root / "static-exec.ld", apps["linker_script_sha256"])
    install(ROOT / "LICENSE", usr / "share/licenses/ObfuscationOS/LICENSE")
    install(ROOT / "LICENSE", usr / "share/licenses/gcc/COPYING3")
    install(ROOT / "ports/tcc/COPYING.RUNTIME", usr / "share/licenses/gcc/COPYING.RUNTIME")
    install(ROOT / "ports/musl/NOTICES", usr / "share/licenses/musl/NOTICES")
    # The desktop links the encoder directly into its screenshot program.
    profile.update({k: settings[k] for k in ("abi_flags", "defines", "ldflags")})
    archives = {"libimage.a": ROOT / "lib/image/png_encode.c"}
    if "libapp-atomic.a" in app_sdk.supplements(arch):
        archives["libapp-atomic.a"] = ROOT / "ports/python/runtime.c"
    with tempfile.TemporaryDirectory() as work:
        ar = Path(tools["bindir"]) / (tools["triple"] + "-ar")
        for name, source in archives.items():
            obj = Path(work) / (source.stem + ".o")
            command = musl_cc.compile_command(profile, ["-O2", "-c", str(source), "-o", str(obj)])
            subprocess.run(command, env=ports.clean_env(), check=True)
            subprocess.run([ar, "rcsD", lib / name, obj], env=ports.clean_env(), check=True)
    cxx = export_cxx(args, usr, profile, tools["tool_sha256"]["gcc"])
    # Compare original runtime hashes before removing debug and FILE symbols.
    strip = Path(tools["bindir"]) / (tools["triple"] + "-strip")
    if cxx:
        queue_headers(sdk, kernel, usr / "include/c++" / cxx["version"])
        for name in app_sdk.CXX_FILES:
            install(ROOT / name, root / name)
    subprocess.run([strip, "-D", "--strip-debug", lib / "libgcc.a"], env=ports.clean_env(), check=True)
    # The same GCC source pin covers libgcc and the optional hosted C++ runtime.
    gcc = build_desktop.record(json.loads((ROOT / "ports/libstdcxx/port.json").read_bytes()))
    if gcc["version"] != tools["version"]:
        raise ValueError("no GCC source pin for this toolchain version")
    components = {"ObfuscationOS": {"version": VERSION, "license": "GPL-3.0-only"}, "libgcc": gcc}
    for name in ("musl", *build_desktop.TEXT_PORTS, *build_desktop.FONT_PORTS, *(["libstdcxx"] if cxx else [])):
        components[name] = build_desktop.record(json.loads((ROOT / "ports" / name / "port.json").read_bytes()))
        if name in build_desktop.TEXT_PORTS and apps["ports"][name]["sha256"] != components[name]["sha256"]:
            raise ValueError(f"desktop text library source mismatch: {name}")
        if name in build_desktop.FONT_PORTS and apps["fonts"][name]["sha256"] != components[name]["sha256"]:
            raise ValueError(f"desktop font source mismatch: {name}")
    if arch == "mips64":
        from mips64_softfp import PIN
        pin = json.loads(PIN.read_bytes())
        components["gcc-soft-fp"] = {"version": pin["version"], "sha256": pin["archive_sha256"],
                                     "license": "LGPL-2.1-or-later with linked-executable permission and " +
                                                components["libgcc"]["license"]}
    record = {"name": "ObfuscationOS-app-sdk", "schema": 1, "interface": app_sdk.INTERFACE, "arch": arch, "mode": mode,
            "target_release": VERSION, "backend": "native", "driver": settings, "cxx": cxx, "package_format": oap.FORMAT,
            "components": components, "kernel_sdk": {"version": kernel["kernel_version"], "abi": kernel["abi_version"],
                "sha256": kernel_pin, "window_version": kernel_sdk.WINDOW_VERSION},
            "toolchain": {"triple": tools["triple"], "version": tools["version"], "linux_target": tools["linux_target"],
                          "sha256": {k: tools["tool_sha256"][k] for k in app_sdk.TOOLS}}}
    if not cxx:
        record["cxx_unavailable"] = app_sdk.NO_CXX
    sdk_cross.generate(root, record)
    sdk_contract.generate(root, record, str(compiler).removesuffix("gcc") + "nm")
    (root / sdk_reference.PATH).write_text(sdk_reference.render(root))
    record["files"] = app_sdk.inventory(root)
    return record


def export(args) -> str:
    out = args.out.absolute()
    if out.is_symlink() or out.exists():
        raise ValueError("SDK output must be a new directory")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as work:
        root = Path(work) / "sdk"
        record = produce(args, root)
        manifest = root / "manifest.json"
        manifest.write_bytes(app_sdk.encoded(record))
        paths = [root.parent.resolve(), Path.cwd(), *(path.resolve() for path in vars(args).values()
                                                      if isinstance(path, Path))]
        for name in (*record["files"], "manifest.json"):
            try:
                check_paths(name, (root / name).read_bytes(), paths, source=name in (*app_sdk.HOST_FILES, *app_sdk.CXX_FILES))
            except SystemExit as error:
                raise ValueError(str(error)) from error
        pin = app_sdk.digest(manifest)
        app_sdk.admit(root, pin, args.arch, args.mode, app_sdk.INTERFACE)
        root.rename(out)
    return pin


def arguments(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=kernel_sdk.ARCH_TRIPLES, required=True)
    parser.add_argument("--mode", choices=("debug", "release"), required=True)
    for name in ("kernel-sdk", "toolchain", "musl-build", "desktop-build", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--desktop-manifest-sha256", required=True)
    parser.add_argument("--ppc-clang", type=Path)
    for name in ("softfp", "libstdcxx", "shared"):
        parser.add_argument(f"--{name}-build", type=Path)
        parser.add_argument(f"--{name}-manifest-sha256")
    return parser.parse_args(argv)


if __name__ == "__main__":
    try:
        print(export(arguments()))
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as error:
        sys.exit(f"export_app_sdk: {error}")
