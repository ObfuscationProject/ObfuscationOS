"""Link glibc qualification programs without searching the producer's libc."""
from pathlib import Path
import re

from build_shared_musl_tests import elf_check, mark_linux
from musl_source import digest, inspect_elf

SOURCES = Path(__file__).resolve().parents[1] / "tests/glibc"


def build_tests(out, env, run, tools):
    from build_glibc import LIB, LOADER, query

    root = out / "sysroot"
    lib = root / LIB[1:]
    dest = out / "tests"
    dest.mkdir()
    cc = env["CC"]
    builtin = query(env, cc, "-print-file-name=include")
    # bits/errno.h and bits/socket.h include exported Linux UAPI headers.
    # Keep the producer's libc headers out of this search path.
    uapi = out / "uapi"
    uapi.mkdir()
    for name in ("asm", "asm-generic", "linux"):
        path = Path("/usr/include/x86_64-linux-gnu/asm" if name == "asm" else "/usr/include/" + name)
        (uapi / name).symlink_to(path, target_is_directory=True)
    headers = ["-nostdinc", "-isystem", builtin, "-isystem", root / "usr/include", "-isystem", uapi]
    flags = ["-O2", "-Wall", "-Wextra", "-Werror",
             "-ffile-prefix-map=" + str(SOURCES) + "=/usr/src/probes"]
    link = ["-nostdlib", "-Wl,-z,noexecstack,-z,relro,-z,now,-z,text,--build-id=none"]
    fixed = ["-static", "-no-pie", "-Wl,-Ttext-segment=0x40400000"]
    pie = ["-pie", "-Wl,--dynamic-linker=" + LOADER]
    gcc = [tools[n]["path"] for n in ("libgcc.a", "libgcc_eh.a")]
    # Passing the actual ELF files avoids any absolute paths in libc.so's GROUP script.
    shared = [lib / "libc.so.6", root / LOADER[1:]]
    programs = {}
    sources = {}

    def compile_one(name, source, options, cxx=False):
        path = SOURCES / source
        sources[source] = digest(path)
        obj = dest / (name + ".o")
        run("compile-" + name, [env["CXX"] if cxx else cc, *flags, *options, "-c", path, "-o", obj])
        return obj

    def finish(name, args, static=False, plugin=False, low=False):
        binary = dest / name
        run("link-" + name, [cc, *link, *args, "-o", binary])
        if name == "dynamic":
            # Keep an unmarked System V control identical to the PIE except for EI_OSABI.
            control = dest / "sysv"
            data = binary.read_bytes()
            if data[7] != 0:
                raise ValueError("the unmarked PIE must have System V OSABI")
            control.write_bytes(data)
            control.chmod(0o755)
            programs["sysv"] = digest(control)
        if not plugin:
            mark_linux(binary, "x86_64")
        if static:
            inspect_elf(binary, "x86_64")
        else:
            elf_check(binary.read_bytes(), "x86_64", None if plugin else LOADER, plugin, 2 if low else 3)
            table = query(env, "readelf", "-Wd", binary)
            needed = set(re.findall(r"\(NEEDED\).*?\[(.*?)\]", table))
            if "libc.so.6" not in needed or not needed <= {"libc.so.6", Path(LOADER).name}:
                raise ValueError(f"unexpected dependencies for {name}: {needed}")
        programs[name] = digest(binary)

    raw = compile_one("abi", "abi.c", [*headers, "-ffreestanding", "-fno-pie", "-fno-stack-protector"])
    finish("abi", [*fixed, raw], static=True)
    obj = compile_one("static", "start.c", [*headers, "-fno-pie", "-DDYNAMIC=0"])
    finish("static", [*fixed, lib / "crt1.o", lib / "crti.o", tools["crtbeginT.o"]["path"], obj,
                      "-Wl,--start-group", lib / "libc.a", *gcc, "-Wl,--end-group",
                      tools["crtend.o"]["path"], lib / "crtn.o"], static=True)
    plugin = compile_one("plugin", "plugin.c", [*headers, "-fPIC"])
    finish("plugin.so", ["-shared", "-Wl,-soname,plugin.so", plugin, "-Wl,--no-as-needed", *shared], plugin=True)

    def dynamic(name, source, flags=(), extra=(), ldflags=()):
        obj = compile_one(name, source, [*headers, "-fPIE", *flags], cxx=source.endswith(".cpp"))
        tail = [*ldflags, lib / "crti.o", tools["crtbeginS.o"]["path"], obj,
                "-Wl,--start-group", *extra, *gcc, *shared, "-Wl,--end-group",
                tools["crtendS.o"]["path"], lib / "crtn.o"]
        finish(name, [*pie, lib / "Scrt1.o", *tail])
        if name == "dynamic":
            finish("low", ["-no-pie", "-Wl,-Ttext-segment=0x400000", "-Wl,--dynamic-linker=" + LOADER,
                           lib / "crt1.o", *tail], low=True)

    dynamic("dynamic", "start.c", ["-DDYNAMIC=1"])
    dynamic("features", "features.c", ["-pthread"], ldflags=["-Wl,-rpath,$ORIGIN"])
    dynamic("resolve", "resolve.c")
    stdcpp = Path(query(env, env["CXX"], "-print-file-name=libstdc++.a"))
    runtime = None
    if stdcpp.is_absolute() and stdcpp.is_file():
        runtime = dict(path=str(stdcpp), sha256=digest(stdcpp))
        dynamic("exceptions", "exceptions.cpp", ["-nostdinc++"], [stdcpp])
    return dict(programs=programs, sources=sources, libstdcxx=runtime, recipe_sha256=digest(Path(__file__)))
