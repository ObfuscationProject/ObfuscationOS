TERMINALS = ("vt100", "xterm", "xterm-256color")
TERMINFO = "/var/pkg/store/nano/cur/files/share/terminfo"


def build_ncurses(b, ncurses, terminfo):
    host, target, info = (b.out / name for name in ("host", "target", "terminfo"))
    for directory in (host, target, info):
        directory.mkdir()
    options = ["--without-shared", "--without-debug", "--without-ada", "--without-cxx",
               "--without-cxx-binding", "--without-tests", "--without-manpages", "--enable-widec"]
    # Only the build machine runs tic. Both builds use the same terminal descriptions.
    b.run([ncurses / "configure", *options], host)
    b.run(["make", "-C", "include"], host)
    b.run(["make", "-C", "progs", "tic"], host)
    b.run([host / "progs/tic", "-o", info, "-e", ",".join(TERMINALS), ncurses / "misc/terminfo.src"], host)
    b.run([host / "progs/tic", "-x", "-o", info, b.sdk_root / "apps/gui/terminal/wlterm.terminfo"], host)

    tools = ["env", "CC=ok-cc", "BUILD_CC=gcc", "AR=ok-ar", "RANLIB=ok-ranlib",
             "STRIP=ok-strip", "CFLAGS=" + " ".join(b.flags), "PKG_CONFIG=false"]
    cross = ["--build=x86_64-pc-linux-gnu", f"--host={b.linux_target}", "--prefix=/usr"]
    b.run([*tools, ncurses / "configure", *cross, *options, "--with-build-cc=gcc", "--without-progs", "--without-dlsym",
               "--without-gpm", "--without-sysmouse", "--disable-home-terminfo",
               f"--with-default-terminfo-dir={terminfo}", f"--with-terminfo-dirs={terminfo}"], target)
    b.run(["make", "-C", "include"], target)
    b.run(["make", "-C", "ncurses"], target)
    library = target / "lib/libncursesw.a"
    if not library.is_file():
        raise ValueError("missing static ncursesw")
    files = {"share/licenses/ncurses/COPYING": ncurses / "COPYING"}
    for name in (*TERMINALS, "wlterm-256color"):
        entry = info / name[0] / name
        if entry.read_bytes()[:2] not in (b"\x1a\x01", b"\x1e\x02"):
            raise ValueError(f"invalid terminfo entry for {name}")
        files[f"share/terminfo/{name[0]}/{name}"] = entry
    return tools, cross, target, library, files


def build(b, nano, ncurses):
    source = nano
    tools, cross, target, library, files = build_ncurses(b, ncurses, TERMINFO)
    # Extraction order must not trigger regeneration of the release makefiles.
    b.run([*tools, f"CPPFLAGS=-I{target}/include", f"LDFLAGS=-static -L{target}/lib",
               "ac_cv_prog_NCURSESW_CONFIG=false", "ac_cv_prog_NCURSES_CONFIG=false",
               "./configure", *cross, "--disable-maintainer-mode", "--disable-nls", "--disable-libmagic"], source)
    b.run(["make", "-C", "lib"], source)
    # Use terminfo on every console. The guest does not supply Linux VT ioctls.
    b.run(["make", "-C", "src", f"CPPFLAGS=-I{target}/include -U__linux__", f"LIBS={library}"], source)
    files["bin/nano"] = source / "src/nano"
    for notice in ("COPYING", "AUTHORS"):
        files["share/licenses/nano/" + notice] = source / notice
    return files
