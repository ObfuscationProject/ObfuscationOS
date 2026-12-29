#!/usr/bin/env python3
"""Cross-build the system Vim and its runtime. Only the host tic runs."""
import argparse
import json
import os
from pathlib import Path
import shutil
import tarfile

import build_store
import ports
from static_elf import inspect_static_elf

PORT = ports.PORTS / "vim"
TERMINFO = "/usr/share/terminfo"
RUNTIME = "/usr/share/vim"
LINKS = ("vi", "view", "vimdiff")
CONFIGURE = (
    "--with-modified-by=ObfuscationOS", "--with-features=normal", "--with-tlib=ncursesw", "--enable-multibyte",
    "--disable-gui", "--without-x", "--without-wayland", "--disable-xsmp",
    "--disable-luainterp", "--disable-perlinterp", "--disable-pythoninterp", "--disable-python3interp",
    "--disable-netbeans", "--disable-channel", "--disable-terminal", "--disable-gpm", "--disable-sysmouse",
    "--disable-nls", "--disable-smack", "--disable-selinux", "--disable-xattr", "--disable-acl",
    "--disable-libsodium", "--disable-canberra", "--disable-pixman",
)


def compile_vim(b, source, tools, cross, target, jobs):
    src = source / "src"
    # Vim embeds compiler and linker commands in :version.
    curses = os.path.relpath(target, src)
    cc = os.path.relpath(b.out / "cc", src)
    b.log.run([*tools, f"CC={cc}", "CFLAGS=" + " ".join([*b.flags, "-Os"]), f"CPPFLAGS=-I{curses}/include",
               f"LDFLAGS=-static -Wl,--gc-sections -L{curses}/lib",
               "vim_cv_uname_output=Linux", "vim_cv_uname_r_output=linux", f"vim_cv_uname_m_output={b.profile['arch']}",
               "vim_cv_timer_create_works=no", "vim_cv_stat_ignores_slash=no",
               "./configure", *cross, *CONFIGURE], src)
    b.log.run(["make", f"-j{jobs}", "vim", "COMPILEDBY=ObfuscationOS",
               f"VIMRCLOC={RUNTIME}", f"VIMRUNTIMEDIR={RUNTIME}"], src)
    return b.strip("vim", src / "vim")


def build_inputs():
    descriptors = ports.load()
    names = ports.order(descriptors, ["vim"])
    files = [build_store.WLTERM, PORT / "runtime.txt", PORT / "vimrc", Path(__file__).resolve(),
             *(ports.ROOT / "tools" / name for name in ("build_store.py", "build_python.py", "static_elf.py"))]
    return {**ports.target_inputs(ports.source_hashes(files, names)),
            "archives": {name: descriptors[name]["sha256"] for name in names}}


def runtime_files():
    return (PORT / "runtime.txt").read_text().splitlines()


def inventory():
    return {"stage/bin/vim", "stage/usr/share/licenses/vim/0001-console-policy.patch", "stage/usr/share/licenses/vim/LICENSE", "stage/usr/share/licenses/ncurses/COPYING",
            *(f"stage{TERMINFO}/{term[0]}/{term}" for term in build_store.TERMINALS),
            *(f"stage{RUNTIME}/{name}" for name in [*runtime_files(), "doc/tags", "vimrc"])}


def stage(b, source, program, curses):
    runtime = source / "runtime"
    files = {f"usr/{name}": path for name, path in curses.items()}
    files.update({"bin/vim": program, "usr/share/licenses/vim/LICENSE": source / "LICENSE",
                  "usr/share/vim/vimrc": PORT / "vimrc"})
    files["usr/share/licenses/vim/0001-console-policy.patch"] = PORT / "patches/0001-console-policy.patch"
    names = runtime_files()
    files.update({f"usr/share/vim/{name}": runtime / name for name in names})
    # Keep the upstream tag order, with no links into omitted manuals.
    help_files = {Path(name).name.encode() for name in names if name.startswith("doc/")}
    tags = b.out / "tags"
    tags.write_bytes(b"".join(line for line in (runtime / "doc/tags").read_bytes().splitlines(True)
                              if line.split(b"\t")[1] in help_files))
    files["usr/share/vim/doc/tags"] = tags
    if {"stage/" + key for key in files} != inventory():
        raise ValueError("unexpected Vim file inventory")
    hashes = {}
    for name, path in files.items():
        target = b.out / "stage" / name
        if not path.is_file() or not path.stat().st_size:
            raise ValueError(f"missing Vim input: {path}")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
        target.chmod(0o755 if name == "bin/vim" else 0o644)
        hashes["stage/" + name] = ports.digest(target)
    return hashes


def build(args):
    if not 1 <= args.jobs <= 64:
        raise ValueError("jobs must be between 1 and 64")
    descriptors = ports.load()
    port = descriptors["vim"]
    b, manifest = build_store.prepare(args)
    manifest.update(name="vim", version=port["version"], musl_build=str(args.musl_build.resolve()), **build_inputs())
    try:
        source = build_store.unpack(port, args.archives, b.out)
        ncurses = build_store.unpack(descriptors["ncurses"], args.archives, b.out)
        for patch in port["build"]["patches"]:
            b.log.run(["patch", "-p1", "--batch", "--forward", "-i", PORT / patch], source)
        tools, cross, target, _, files = build_store.build_ncurses(b, ncurses, TERMINFO)
        program = compile_vim(b, source, tools, cross, target, args.jobs)
        hashes = stage(b, source, program, files)
        manifest.update(files=hashes, bytes=sum((b.out / name).stat().st_size for name in hashes),
                        program_bytes=program.stat().st_size, status="built-not-executed")
    except (OSError, ValueError, tarfile.TarError, SystemExit) as error:
        manifest["failure"] = str(error)
        raise
    finally:
        (b.out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def admit(build, pin, arch, mode):
    build = build.resolve()
    path = build / "manifest.json"
    if ports.digest(path) != pin:
        raise ValueError("Vim manifest hash mismatch")
    manifest = json.loads(path.read_bytes())
    if (manifest.get("schema_version") != 1 or manifest.get("name") != "vim" or
            manifest.get("version") != ports.load()["vim"]["version"] or manifest.get("architecture") != arch or
            mode not in ("debug", "release") or manifest.get("mode") != mode or
            manifest.get("status") != "built-not-executed" or manifest.get("executed") is not False or
            not manifest.get("musl_manifest_sha256")):
        raise ValueError("not a completed Vim build for this profile")
    ports.check_inputs(manifest, build_inputs())
    files = manifest.get("files")
    if not isinstance(files, dict) or set(files) != inventory():
        raise ValueError("unexpected Vim file inventory")
    ports.check_inventory(build, files)
    for name, expected in files.items():
        if ports.digest(build / name) != expected:
            raise ValueError("Vim artifact mismatch: " + name)
    if (files["stage/usr/share/vim/vimrc"] != ports.digest(PORT / "vimrc") or
            manifest.get("elf") != {"vim": inspect_static_elf((build / "stage/bin/vim").read_bytes(), arch)}):
        raise ValueError("Vim program or configuration mismatch")
    return manifest


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    build_store.build_options(parser)
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    result = build(args)
    print(f"[vim] {args.arch}/{args.mode}: {result['program_bytes']} executable bytes, {result['bytes']} staged bytes")
