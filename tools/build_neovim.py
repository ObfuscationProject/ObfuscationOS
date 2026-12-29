"""Neovim 0.13 source recipe for build_store. Only the host Lua runs generators."""
from __future__ import annotations

import re
import shutil
from pathlib import Path

from build_python import RUNTIME, RUNTIME_ARCHES

PORT = Path(__file__).resolve().parents[1] / "ports/neovim"
PREFIX = "/var/pkg/store/neovim/cur/files"
PARSERS = ("c", "diff", "lua", "markdown", "markdown_inline", "query", "vim", "vimdoc")
NVIM_DIRS = (".", "os", "api", "api/private", "msgpack_rpc", "tui", "tui/termkey", "vterm", "event",
             "eval", "lua", "lib", "viml", "viml/parser")
WINDOWS = {"pty_proc_win.c", "pty_conpty_win.c", "os_win_console.c", "win_defs.h"}
UV_UNIX = """async core dl fs getaddrinfo getnameinfo loop-watcher loop pipe poll process random-devurandom
             signal stream tcp thread tty udp linux procfs-exepath proctitle random-getrandom random-sysctl-linux"""
INPUTS = [Path(__file__).resolve(), PORT / "include/linux/errqueue.h", RUNTIME]


def sources(root, dirs, pattern="*.c"):
    return sorted(p for d in dirs for p in (root / d).glob(pattern) if p.name not in WINDOWS)


def configure(out, source, mode):
    # The compiler describes the target, including ILP32 and big-endian profiles.
    auto = out / "include/auto"
    auto.mkdir(parents=True)
    features = """FD_CLOEXEC FSEEKO LANGINFO_H NL_LANGINFO_CODESET PWD_FUNCS READLINK STRNLEN STRCASECMP
                  STRINGS_H STRNCASECMP STRPTIME SYS_UTSNAME_H SYS_WAIT_H TERMIOS_H SYS_UIO_H READV
                  DIRFD_AND_FLOCK FORKPTY BE64TOH BUILTIN_ADD_OVERFLOW WIMPLICIT_FALLTHROUGH_FLAG"""
    (auto / "config.h").write_text("""#pragma once
#define PROJECT_NAME "nvim"
#define UNIX 1
#define SIZEOF_INT __SIZEOF_INT__
#define SIZEOF_INTMAX_T 8
#define SIZEOF_LONG __SIZEOF_LONG__
#define SIZEOF_SIZE_T __SIZEOF_SIZE_T__
#if __SIZEOF_POINTER__ == 8
#define ARCH_64
#else
#define ARCH_32
#endif
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define ORDER_BIG_ENDIAN
#endif
#define ENDIAN_INCLUDE_FILE <endian.h>
""" + "".join(f"#define HAVE_{key} 1\n" for key in features.split()))
    (auto / "pathdef.h").write_text(f'''char *default_vim_dir = "{PREFIX}/share/nvim";
char *default_vimruntime_dir = "{PREFIX}/share/nvim/runtime";
char *default_lib_dir = "{PREFIX}/lib/nvim";
''')
    settings = (source / "CMakeLists.txt").read_text()
    values = dict(re.findall(r'^set\((NVIM_(?:VERSION|API)_\w+) "?([^" )]*)"?\)', settings, re.M))
    lua = (source / "src/gen/nvim_version.lua.in").read_text()
    (out / "nvim_version.lua").write_text(re.sub(r'\$\{(\w+)\}', lambda m: values[m[1]], lua))
    (auto / "versiondef_git.h").write_text("")
    (auto / "versiondef.h").write_text(
        "".join(f"#define {k} {v}\n" for k, v in values.items() if k in
                ("NVIM_VERSION_MAJOR", "NVIM_VERSION_MINOR", "NVIM_VERSION_PATCH"))
        + f'''#define NVIM_VERSION_PRERELEASE "{values['NVIM_VERSION_PRERELEASE']}"
#define NVIM_VERSION_CFLAGS "static musl"
#define NVIM_VERSION_BUILD_TYPE "{mode.title()}"
''')


def generate(b, source, lua, lua_sources, modules):
    out, src = b.out, source / "src"
    inc, gen, nv = out / "include", out / "generated", src / "nvim"
    for directory in NVIM_DIRS:
        for root in (inc, gen):
            (root / directory).mkdir(parents=True, exist_ok=True)
    configure(out, source, b.profile["mode"])
    host, nlua = out / "lua", out / "nlua0.so"
    b.log.run(["gcc", "-O2", "-DLUA_USE_POSIX", "-DLUA_USE_DLOPEN", "-rdynamic", lua / "lua.c",
               *lua_sources, "-lm", "-ldl", "-o", host], out)
    b.log.run(["gcc", "-O2", "-shared", "-fPIC", f"-I{lua}", f"-I{src}", f"-I{inc}",
               src / "nlua0.c", *modules, "-o", nlua], out)
    scripts = src / "gen"

    def run(name, *args):
        b.log.run([host, scripts / "preload_nlua.lua", source, nlua, out, scripts / f"gen_{name}.lua", *args], out)

    def declarations(path, stem, inline=False):
        suffix = ".h.inline.generated.h" if inline else ".c.generated.h"
        local = str(stem) + suffix
        public = inc / (str(stem) + ".h.generated.h")
        run("declarations", path, (inc if inline else gen) / local, "SKIP" if inline else public, local)
        return public

    files = sources(nv, NVIM_DIRS)
    api = [path for path in sorted((nv / "api").glob("*.h")) if path.name != "ui_events.in.h"]
    for path in files:
        public = declarations(path, path.relative_to(nv).with_suffix(""))
        if path.parent == nv / "api":
            api.append(public)
    for path in sources(nv, NVIM_DIRS, "*.h"):
        if not path.name.endswith(".c.h"):
            declarations(path, path.relative_to(nv).with_suffix(""), True)

    def header(name):
        return gen / (name + ".generated.h")

    dispatch = header("api/private/dispatch_wrappers")
    exported, evaluation, ui = (out / (key + ".mpack") for key in ("exported", "evaluation", "ui"))
    run("api_dispatch", dispatch, exported, evaluation, header("lua_api_c_bindings"), header("keysets_defs"),
        nv / "api/dispatch_deprecated.lua", *api)
    call, remote, client = (header("ui_events_" + name) for name in ("call", "remote", "client"))
    run("api_ui_events", nv / "api/ui_events.in.h", call, remote, ui, client)
    for path in (dispatch, call, remote, client):
        declarations(path, path.relative_to(gen).as_posix().split(".")[0])
    run("api_metadata", exported, ui, nv / "api/ui.h", inc / "auto/versiondef_git.h", out / "nvim_version.lua",
        scripts / "dump_bin_array.lua", header("api/private/api_metadata"))
    run("ex_cmds", inc / "ex_cmds_enum.generated.h", header("ex_cmds_defs"), nv / "ex_cmds.lua")
    run("eval", header("funcs"), evaluation, out / "funcs_data.mpack", nv / "eval.lua")
    run("events", inc / "auevents_enum.generated.h", header("auevents_name_map"), nv / "auevents.lua")
    run("keycodes", header("keycode_names"), nv / "keycodes.lua")
    run("options", *(header(key) for key in ("options", "options_enum", "options_map", "option_vars",
                                             "options_chartab", "options_keysets")), nv / "options.lua")

    # Preload source, never host bytecode. Keep health checks discoverable on disk.
    runtime = source / "runtime/lua"
    first = [runtime / "vim/_init_packages.lua", runtime / "vim/inspect.lua"]
    args = []
    for path in first + sorted(set(runtime.rglob("*.lua")) - set(first)):
        relative = path.relative_to(runtime).with_suffix("")
        if "_meta" in relative.parts or (path.name == "health.lua" and relative.as_posix() != "vim/health"):
            continue
        args.extend([path, ".".join(relative.parts)])
    b.log.run([host, scripts / "gen_char_blob.lua", header("lua/vim_module"), *args], out)
    return files


def neovim(b, source, **deps):
    out, src = b.out, source / "src"
    lua = deps["lua51"] / "src"
    lua_sources = [p for p in sorted(lua.glob("*.c")) if p.stem not in ("lua", "luac", "print")]
    modules = [*sources(src, ("mpack", "lpeg")), src / "bit.c"]
    files = generate(b, source, lua, lua_sources, modules)
    objects = []

    def compile_group(group, paths, *flags):
        for path in paths:
            obj = out / "objects" / group / (path.stem + ".o")
            if obj.exists():
                raise ValueError(f"duplicate Neovim object: {obj}")
            obj.parent.mkdir(parents=True, exist_ok=True)
            b.log.run([*b.cc, *b.flags, "-Os", "-DNDEBUG", "-D_GNU_SOURCE", *flags, "-c", path, "-o", obj], out)
            objects.append(obj)

    uv = deps["libuv"]
    uv_include = f"-I{uv}/include"
    compile_group("uv", [*sorted((uv / "src").glob("*.c")), *(uv / f"src/unix/{k}.c" for k in UV_UNIX.split())],
                  uv_include, f"-I{uv}/src", f"-I{PORT}/include", "-fno-strict-aliasing", "-D_FILE_OFFSET_BITS=64")
    compile_group("lua", lua_sources, "-DLUA_USE_POSIX")
    luv = deps["luv"] / "src"
    (out / "include/luv").mkdir()
    shutil.copyfile(luv / "luv.h", out / "include/luv/luv.h")
    compile_group("luv", [luv / "luv.c"], uv_include, f"-I{lua}", f"-I{deps['lua-compat-5.3']}/c-api")
    compile_group("utf8proc", [deps["utf8proc"] / "utf8proc.c"], "-DUTF8PROC_STATIC")
    ts = deps["tree-sitter"] / "lib"
    compile_group("ts", [ts / "src/lib.c", src / "static_ts_registry.c"], f"-I{ts}/include", f"-I{ts}/src",
                  "-DNVIM_STATIC_PARSERS")
    for lang in PARSERS:
        parser = deps["tree-sitter-" + lang.split("_")[0]]
        if lang.startswith("markdown"):
            parser /= "tree-sitter-" + lang.replace("_", "-")
        parser /= "src"
        compile_group("parser-" + lang, sorted(parser.glob("*.c")), f"-I{parser}")
    flags = ["-fsigned-char", "-DNVIM_VENDOR_BIT", "-DNVIM_STATIC_PARSERS", "-DUTF8PROC_STATIC",
             f"-I{out}/generated", f"-I{out}/include", f"-I{src}", f"-I{lua}", uv_include,
             f"-I{ts}/include", f"-I{deps['utf8proc']}"]
    compile_group("vendor", [*modules, *sources(src, ("xdiff", "cjson", "klib"))], *flags)
    for path in files:
        compile_group("nvim/" + str(path.parent.relative_to(src / "nvim")), [path], *flags)
    if b.profile["arch"] in RUNTIME_ARCHES:
        compile_group("runtime", [RUNTIME])
    program = b.program("nvim", objects)
    return package_files(out, source, deps, program)


# The producer and seed verifier use the same public names for the embedded notices.
NOTICES = {
    "neovim/LICENSE.txt": "LICENSE.txt", "neovim/lpeg": "src/lpeg/LICENSE",
    "neovim/mpack": "src/mpack/LICENSE-MIT", "neovim/vterm": "src/nvim/vterm/LICENSE",
    "neovim/xdiff": "src/xdiff/COPYING", "neovim/bit": "src/bit.c", "neovim/cjson": "src/cjson/lua_cjson.c",
    "lua51/COPYRIGHT": "COPYRIGHT", "luv/LICENSE.txt": "LICENSE.txt", "lua-compat-5.3/LICENSE": "LICENSE",
    "libuv/LICENSE": "LICENSE", "libuv/LICENSE-extra": "LICENSE-extra", "utf8proc/LICENSE.md": "LICENSE.md",
    "tree-sitter/LICENSE": "LICENSE", "tree-sitter/unicode": "lib/src/unicode/LICENSE",
    **{f"tree-sitter-{lang}/LICENSE": "LICENSE.md" if lang == "lua" else "LICENSE"
       for lang in PARSERS if lang != "markdown_inline"},
}
RUNTIME_FILES = """filetype.lua ftplugin.vim ftplugof.vim ftoff.vim indent.vim indoff.vim
    colors/default.vim syntax/syntax.vim syntax/synload.vim syntax/nosyntax.vim syntax/manual.vim
    syntax/dtd.vim syntax/vb.vim autoload/htmlcomplete.vim
    autoload/dist/vim.vim autoload/ccomplete.vim autoload/python.vim autoload/python3complete.vim
    autoload/provider.vim autoload/provider/*.vim autoload/remote/*.vim autoload/shada.vim
    autoload/msgpack.vim autoload/syntaxcomplete.vim plugin/dir.lua plugin/editorconfig.lua
    plugin/matchparen.lua plugin/osc52.lua plugin/rplugin.vim plugin/shada.lua
    lua/**/health.lua queries/*/*.scm"""
FILETYPES = """c cpp checkhealth diff help lua make markdown python query sh vim json yaml toml html css
               javascript xml text gitcommit gitconfig conf"""


# Keep a compact reference with no host path examples in the signed payload.
HELP = """api api-ui-events change channel credits diff faq filetype fold health help helphelp
          indent index insert intro job_control lua-guide lua-bit lua-async lua-plugin luvref
          motion news nvim pattern quickfix quickref repeat scroll sign tabpage terminal
          treesitter tui undo visual windows vim_diff vimscript usr_toc usr_01 usr_02 usr_03"""


def help_files(out, runtime):
    files, tags = {}, []
    for topic in HELP.split():
        path = runtime / "doc" / (topic + ".txt")
        files["doc/" + path.name] = path
        for line, content in enumerate(path.read_text().split("\n"), 1):
            for tag in re.findall(r"(?<!\S)\*([^\s*|]+)\*(?=\s|$)", content):
                tags.append(f"{tag}\t{path.name}\t{line}\n")
    (out / "tags").write_text("".join(sorted(tags)))
    return {**files, "doc/tags": out / "tags"}


def notice_bytes(relative, data):
    if relative.endswith(".c"):
        notice, end, _ = data.partition(b"*/")
        if not end or b"Permission is hereby granted" not in notice:
            raise ValueError(f"missing notice in {relative}")
        return notice + end + b"\n"
    return data


def package_files(out, source, deps, program):
    runtime = source / "runtime"
    files = help_files(out, runtime)
    for pattern in RUNTIME_FILES.split():
        matches = sorted(runtime.glob(pattern))
        if not matches:
            raise ValueError(f"missing Neovim runtime: {pattern}")
        for path in matches:
            files[path.relative_to(runtime).as_posix()] = path
    for filetype in FILETYPES.split():
        for directory in ("ftplugin", "indent", "syntax"):
            for path in (runtime / directory).glob(filetype + ".*"):
                files[path.relative_to(runtime).as_posix()] = path
    # language.add and :checkhealth enumerate parser/* before consulting the registry.
    for lang in PARSERS:
        marker = out / (lang + ".static")
        marker.write_text(f"tree_sitter_{lang}\n")
        files["parser/" + marker.name] = marker
    result = {"share/nvim/runtime/" + name: path for name, path in files.items()}
    roots = {**deps, "neovim": source}
    for name, relative in NOTICES.items():
        path = roots[name.split("/")[0]] / relative
        if relative.endswith(".c"):
            data = notice_bytes(relative, path.read_bytes())
            path = out / Path(name).name
            path.write_bytes(data)
        result["share/licenses/" + name] = path
    return {**result, "bin/nvim": program}
