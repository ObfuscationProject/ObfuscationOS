#!/usr/bin/env python3
"""Build the WT3.3 desktop applications: FreeType, HarfBuzz, libwayland-client,
the okgui toolkit (lib/gui), the applications, the greeter, the desktop shell
and the subset font set they use.

  build_desktop.py fonts --archives DIR [--cc CC] [--cxx CXX] --out NEW_DIR
      Build the host font subsetter (tools/desktop/fontsubset.c on the pinned
      HarfBuzz's hb-subset) and subset Noto Sans and Noto Sans Mono CJK SC to
      the code point sets below. The output (share/fonts/okgui, the OFL
      licences, manifest.json) is the same for every profile.

  build_desktop.py build --arch ARCH --mode MODE --musl-build DIR --toolchain DIR
                         [--ppc-clang FILE] [--softfp-build DIR --softfp-manifest-sha256 HEX]
                         [--backend wayland --scanner DIR | --backend native --kernel-sdk DIR]
                         --archives DIR --fonts DIR --fonts-manifest-sha256 HEX
                         --out NEW_DIR
      Cross-build static musl libraries (libfreetype.a, libharfbuzz.a,
      libwayland-client.a, libokgui.a) and the static Linux-personality
      programs stage/bin/wlterm and stage/bin/wledit through tools/musl_cc.py,
      as the other ports, and stage the fonts, licences and sample text under
      stage/share. HarfBuzz is C++: it is compiled without exceptions, RTTI or
      thread-safe statics against musl, the toolchain's freestanding libstdc++
      headers and tools/desktop/cxx, and links without libstdc++. Never
      executes target code; manifest.json records inputs, commands and hashes
      and `admit` rechecks it.

  build_desktop.py host [--backend wayland --scanner DIR | --backend native --kernel-sdk DIR]
                        --archives DIR --fonts DIR [--cc CC] [--cxx CXX]
                        [--sanitize] --out NEW_DIR
      The same sources with the host compilers for the hosted model tests
      (tests/desktop/run_host_tests.py): the libraries, wlterm and wledit, the
      unit tests and the reference renderer (tests/desktop).

The native backend builds the desktop and pinyin without Wayland.
Its host build links the window service model and repaint comparisons.

Archives are admitted by the SHA-256 pins in ports/{freetype,harfbuzz,
noto-sans,noto-sans-mono-cjk,wayland,wayland-protocols,unihan,jieba}/port.json;
`tools/ports.py fetch --name NAME --dir DIR` downloads them. Libraries are
static because the shared musl loader (WT3.1) is not merged.
"""
from __future__ import annotations

import argparse
import codecs
import json
import shutil
import subprocess
import sys
import textwrap
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools/desktop"))

import wayland_stage  # noqa: E402
import build_compositor as wl  # noqa: E402
import build_native_ime as native_ime  # noqa: E402
import freetype_sources  # noqa: E402
import kernel_sdk  # noqa: E402
import pinyin_dict  # noqa: E402
import startup_flags  # noqa: E402
import ports  # noqa: E402

SCHEMA = 1
TEXT_PORTS = ("freetype", "harfbuzz")
LIB_PORTS = TEXT_PORTS + ("wayland", "wayland-protocols")
FONT_PORTS = ("noto-sans", "noto-sans-mono-cjk")
# The input method's dictionary (tools/desktop/pinyin_dict.py).
DICTIONARY_PORTS = ("unihan", "jieba")
COMMON_PROGRAMS = ("wlterm", "wledit", "wlfiles", "wllogs", "wlsettings", "wltasks", "desktop-settings", "wlgreeter", "wldesktop",
                   "wlshot", "wlcalc", "wlclock", "wlabout", "wlviewer", "wlmusic", "wlpkg", "wldisks", "diskctl", "disk-worker", "admin", "passwd", "wlinstall")
PROGRAMS = COMMON_PROGRAMS + ("wlime",)
AUDIO = ROOT / "lib/audio"
AUDIO_CLIENT = [AUDIO / "client.c"]
AUDIO_PROGRAMS = {"audiod": [ROOT / "apps/audiod" / name for name in ("main.c", "mixer.c", "output.c", "store.c")],
                  "wavplay": [ROOT / "apps/wavplay/main.c"], "audioctl": [ROOT / "apps/audioctl/main.c"]}
NATIVE_PROGRAMS = COMMON_PROGRAMS + ("pinyin", *AUDIO_PROGRAMS)
# What the hosted repaint comparison stands in for (tests/desktop/repaint_driver.h).
REPAINT_WRAPS = ("open", "opendir", "unlink", "rmdir", "mkdir", "rename", "kill", "fork", "execv", "read", "__read_chk", "write",
                 "time", "gui_font_data_load", "sc_start", "sc_read", "sc_stop")
# Layout features kept in the CJK subset: composition and positioning only
# (no vertical, localized or alternate forms).
FONT_FEATURES = {"noto-sans": None, "noto-sans-mono-cjk": "ccmp,kern,mark,mkmk,ljmo,vjmo,tjmo"}
FONT_FILES = {"noto-sans": "NotoSans-Regular-subset.ttf", "noto-sans-mono-cjk": "NotoSansMonoCJKsc-subset.otf"}

HARFBUZZ = ["src/harfbuzz.cc"]
HARFBUZZ_SUBSET = ["src/harfbuzz-subset.cc"]
GUI = [ROOT / "lib/gui" / name for name in ("canvas.c", "utf8.c", "edit.c", "text.c", "keymap.c", "widget.c", "report.c",
                                             "fileio.c", "names.c", "chrome.c", "shape.c", "icons.c", "wallpaper.c",
                                             "secret.c", "repeat.c", "preedit.c", "find.c", "encoding.c")]
APPKIT = [ROOT / "lib/gui" / name for name in ("appkit.c", "kit_files.c", "kit_loop.c")]
DISKS = ROOT / "apps/disks"
DISKS_GUI = ROOT / "apps/gui/disks"
DISKS_CLIENT = [DISKS / "protocol.c", DISKS / "client.c"]
DISKS_SERVICE = [DISKS / name for name in ("worker.c", "device.c", "service.c", "probe.c", "format.c")]
DISKS_FILES = [*DISKS_CLIENT, *DISKS_SERVICE, DISKS / "main.c", DISKS_GUI / "view.c", DISKS_GUI / "main.c",
               DISKS_GUI / "disks.h", *[DISKS / name for name in ("protocol.h", "device.h", "service.h", "client.h")],
               ROOT / "modules/boot/partition_table.h", ROOT / "apps/login/users.h", ROOT / "apps/login/accounts.h", ROOT / "apps/login/password.h",
               ROOT / "apps/session/session.h", ROOT / "apps/setupd/install.h", ROOT / "apps/setupd/layout.h",
               ROOT / "apps/lib/poll_deadline.h"]
ABOUT_MAIN = ROOT / "apps/gui/about/main.c"
GUI_WAYLAND = [ROOT / "lib/gui" / name for name in ("window.c", "textinput.c", "clipboard.c", "shell.c", "shm.c", "pace.c")]
GUI_NATIVE = [ROOT / "lib/gui/native" / name for name in ("window.c", "pictures.c", "popup.c", "input.c", "clipboard.c", "shell.c")]
GUI_NATIVE += native_ime.CLIENT + native_ime.COMMON
NATIVE_TEST = ROOT / "tests/desktop/native_tests.c"
WINDOW_HEADER = "include/ok/uapi/window.h"
TERMINAL_CORE = [ROOT / "apps/gui/terminal" / name for name in ("vt.c", "select.c", "view.c", "search.c")]
TERMINAL_MAIN = ROOT / "apps/gui/terminal/main.c"
EDITOR_CORE = [ROOT / "apps/gui/editor" / name for name in ("editor.c", "syntax.c")]
EDITOR_MAIN = ROOT / "apps/gui/editor/main.c"
MEDIA_PROBE = ROOT / "lib/media/probe.c"
MEDIA = [ROOT / "lib/media" / name for name in ("media.c", "resample.c", "tags.c", "wave.c", "flac.c", "mp3.c", "vorbis.c")]
MUSIC_CORE = [ROOT / "apps/gui/music" / name for name in ("music.c", "queue.c", "player.c")]
MUSIC_MAIN = ROOT / "apps/gui/music/main.c"
MUSIC_TEST = ROOT / "tests/desktop/music_tests.c"
MEDIA_TEST = ROOT / "tests/desktop/media_tests.c"
IMAGE_PROBE = ROOT / "lib/image/probe.c"
IMAGE = [ROOT / "lib/image" / name for name in ("image.c", "inflate.c", "png.c", "jpeg.c", "gif.c")]
VIEWER_CORE = [ROOT / "apps/gui/viewer/viewer.c"]
VIEWER_MAIN = ROOT / "apps/gui/viewer/main.c"
FILES_CORE = [ROOT / "apps/gui/files" / name for name in ("files.c", "jobs.c", "operations.c", "view.c")]
ARCHIVE = ROOT / "lib/archive/archive.c"
FILES_CORE += [ARCHIVE]
FILES_MAIN = ROOT / "apps/gui/files/main.c"
LOGS_CORE = [ROOT / "apps/gui/logs/logs.c"]
SHOT_CORE = [ROOT / "apps/gui/screenshot" / name for name in ("view.c", "save.c")] + [ROOT / "lib/image/png_encode.c"]
SHOT_MAIN = ROOT / "apps/gui/screenshot/main.c"
LOGS_MAIN = ROOT / "apps/gui/logs/main.c"
SETTINGS_MAIN = ROOT / "apps/gui/settings/main.c"
# The client of admind (docs/ADMIN.md): no window, but a program of the desktop image.
ADMIN = [ROOT / "apps/admin/main.c", ROOT / "apps/admind/protocol.c", ROOT / "apps/admind/command.c"]
ADMIN_HEADERS = [ROOT / "apps/admind/protocol.h", ROOT / "apps/admind/command.h"]
PASSWD_MAIN = ROOT / "apps/passwd/main.c"
PASSWD_CLIENT = [ROOT / "apps/passwd/client.c", ROOT / "apps/admind/protocol.c"]
PASSWD_HEADERS = [ROOT / "apps/passwd/client.h", ROOT / "apps/login/password.h"]
PREFS_CORE = [ROOT / "apps/gui/settings/prefs.c"]
PREFS_MAIN = ROOT / "apps/gui/settings/wlsettings.c"
TASKS_CORE = [ROOT / "apps/gui/taskmgr/tasks.c"]
CLOCK_CORE = [ROOT / "apps/gui/clock/clock.c"]
CLOCK_MAIN = ROOT / "apps/gui/clock/main.c"
CLOCK_TEST = ROOT / "tests/desktop/clock_tests.c"
CALC_CORE = [ROOT / "apps/gui/calc" / name for name in ("decimal.c", "evaluate.c", "calc.c")]
PKG_CORE = [ROOT / "apps/gui/packages/view.c"]
PKG_CLIENT = ROOT / "apps/gui/packages/client.c"
PKG_MAIN = ROOT / "apps/gui/packages/main.c"
PKG_TEST = ROOT / "tests/desktop/packages_tests.c"
CALC_MAIN = ROOT / "apps/gui/calc/main.c"
CALC_TEST = ROOT / "tests/desktop/calc_tests.c"
TASKS_MAIN = ROOT / "apps/gui/taskmgr/main.c"
# The greeter and the desktop shell (docs/DESKTOP_SHELL.md).
SESSION_CLIENT = [ROOT / "apps/gui/session/client.c"]
GREETER_CORE = [ROOT / "apps/gui/greeter/greeter.c"]
SETUP = ROOT / "apps/gui/installer"
SETUP_COMMON = [SETUP / name for name in ("flow.c", "view.c", "client.c")]
SETUP_FILES = [*SETUP_COMMON, SETUP / "main.c", SETUP / "setup.h", SETUP / "installer.desktop",
               ROOT / "apps/setupd/protocol.h", ROOT / "apps/setupd/media.h"]
GREETER_MAIN = ROOT / "apps/gui/greeter/main.c"
SHELL_CORE = [ROOT / "apps/gui/desktop" / name for name in ("entries.c", "panel.c", "popups.c", "store.c")]
SHELL_CORE += [ROOT / "lib/oap/src" / name for name in ("format.c", "text.c")]
SHELL_CORE += [ROOT / "lib/netproto/src/sha256.c"]
SHELL_MAIN = [ROOT / "apps/gui/desktop" / name for name in ("main.c", "programs.c")]
# The input method (docs/DESKTOP_APPS.md).
IME_CORE = [ROOT / "apps/gui/ime" / name for name in ("dict.c", "learn.c", "engine.c", "panel.c", "store.c", "indicator.c")]
IME_MAIN = ROOT / "apps/gui/ime/main.c"
PINYIN = [ROOT / "tools/desktop" / name for name in ("pinyin_dict.py", "pinyin_readings.txt", "pinyin_phrases.txt")]
# Launcher entries, staged as share/applications.
ENTRIES = ROOT / "apps/gui/entries"
# The display-name registry (docs/NAMING.md), staged as share/okgui/names.tsv.
NAMES = ROOT / "apps/gui/names/names.tsv"
HEADERS = [*startup_flags.INPUTS, ROOT / "lib/gui/grapheme_data.h", ROOT / "lib/gui/pictograms.h", ROOT / "apps/gui/media.h", ROOT / "apps/gui/desktop/media_actions.h", ROOT / "lib/gui/appkit.h", ROOT / "lib/gui/appkit.hpp", ROOT / "lib/gui/controls.h",
           ROOT / "lib/gui/kit_internal.h", ROOT / "apps/about/content.h",
           ROOT / "apps/gui/clock/clock.h", ROOT / "apps/gui/clock/schedule.h", ROOT / "apps/gui/calendar.h",
           ROOT / "apps/time/zone.h", ROOT / "apps/time/zone_read.h", ROOT / "apps/gui/local_clock.h", ROOT / "lib/gui/seat_options.h", ROOT / "lib/gui/notify.h", ROOT / "apps/gui/control.h",
           ROOT / "apps/gui/desktop/inbox.h", ROOT / "apps/gui/desktop/notification_service.h",
           ROOT / "apps/gui/settings/pages.h", ROOT / "apps/gui/settings/system.h",
           ROOT / "apps/gui/taskmgr/history.h", ROOT / "apps/gui/taskmgr/services.h",
           ROOT / "apps/init/native_control_protocol.h", ROOT / "lib/gui/shortcuts.h", ROOT / "lib/gui/access.h", ROOT / "lib/gui/recent.h",
           ROOT / "lib/gui/encoding.h", ROOT / "apps/gui/editor/syntax.h", ROOT / "apps/gui/terminal/widths.h", ROOT / "ports/utf8proc/LICENSE.md",
           ROOT / "lib/gui/gui.h", ROOT / "lib/gui/find.h", ROOT / "apps/gui/terminal/search.h", ROOT / "lib/gui/display_client.h", ROOT / "lib/gui/filejob.h", ROOT / "lib/gui/filewatch.h", ROOT / "lib/gui/clipboard.h", ROOT / "lib/gui/textinput.h", ROOT / "apps/gui/terminal/select.h", ROOT / "lib/gui/reports.h", ROOT / "lib/gui/theme.h", ROOT / "apps/gui/settings/prefs.h", ROOT / "apps/gui/terminal/vt.h", ROOT / "apps/gui/terminal/view.h",
           ROOT / "apps/gui/editor/editor.h", ROOT / "apps/gui/files/files.h", ROOT / "apps/gui/files/view.h", ROOT / "apps/gui/files/operations.h", ROOT / "lib/archive/archive.h", ROOT / "apps/gui/logs/logs.h", ROOT / "apps/gui/taskmgr/tasks.h",
           ROOT / "lib/gui/shell.h", ROOT / "lib/gui/wayland.h", ROOT / "apps/session/appearance.h", ROOT / "apps/gui/session/client.h", ROOT / "apps/gui/session/native.h", ROOT / "apps/gui/session/fault.h",
           ROOT / "lib/oap/include/oap/oap.h", ROOT / "lib/netproto/include/netproto/netproto.h",
           ROOT / "apps/gui/greeter/greeter.h", ROOT / "apps/gui/desktop/desktop.h", ROOT / "apps/gui/desktop/workspace.h", ROOT / "apps/gui/desktop/actions.h",
           ROOT / "apps/gui/packages/packages.h", ROOT / "apps/gui/admin_client.h",
           ROOT / "apps/gui/calc/calc.h", ROOT / "apps/gui/calc/decimal.h", ROOT / "apps/gui/calc/evaluate.h",
           ROOT / "apps/gui/desktop/programs.h",
           ROOT / "apps/gui/session/shot.h", ROOT / "lib/image/png_encode.h",
           ROOT / "apps/gui/screenshot/shot.h", ROOT / "apps/gui/screenshot/shortcut.h",
           ROOT / "apps/gui/viewer/viewer.h", ROOT / "apps/gui/music/music.h",
           *[ROOT / "lib/media" / name for name in ("media.h", "internal.h", "layer3.h")],
           *[ROOT / "lib/image" / name for name in ("image.h", "internal.h", "inflate.h")],
           *[ROOT / "apps/gui/ime" / name for name in ("dict.h", "learn.h", "engine.h", "panel.h", "store.h", "indicator.h")]]
CXX_SHIM = ROOT / "tools/desktop/cxx"
# libgcc helpers the profile's libgcc cannot supply (tools/desktop/runtime).
RUNTIME = {"mips64": [ROOT / "tools/desktop/runtime/popcount.c"]}
FONTSUBSET = ROOT / "tools/desktop/fontsubset.c"
GUIDE = ROOT / "docs/RUNNING_THE_DESKTOP.md"
GUIDE_ZH = ROOT / "apps/gui/editor/guide.zh.tsv"
SAMPLES = ROOT / "apps/gui/samples"
HOST_TESTS = [ROOT / "tests/desktop/unit_tests.c"]
PROGRAM_TEST = ROOT / "tests/desktop/program_tests.c"
RECORDINGS = ROOT / "tests/desktop/terminal_recordings.h"
REFERENCE = ROOT / "tests/desktop/reference.c"
LEAVE_TESTS = [ROOT / "tests/desktop/window_leave_tests.c", ROOT / "tests/desktop/layer_leave_tests.c"]
SHELL_TESTS = [ROOT / "tests/desktop/shell_tests.c", ROOT / "tests/desktop/shell_reference.c"]
IME_TESTS = [ROOT / "tests/desktop/ime_tests.c", ROOT / "tests/desktop/ime_reference.c"]

HB_CXXFLAGS = ["-std=c++11", "-O2", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics",
               "-fno-use-cxa-atexit", "-DHB_NO_MT", "-Wno-unused-parameter"]
APP_CFLAGS = ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"]


def ranges(*pairs: tuple[int, int]) -> list[int]:
    return [code for first, last in pairs for code in range(first, last + 1)]


def gb2312_hanzi() -> list[int]:
    """The 6763 hanzi of GB 2312 (rows 16-87), from Python's codec: all that the
    input method can write (tools/desktop/pinyin_dict.py)."""
    result = []
    for row in range(0xB0, 0xF8):
        for cell in range(0xA1, 0xFF):
            if row == 0xD7 and cell > 0xF9:
                break
            result.append(ord(codecs.decode(bytes((row, cell)), "gb2312")))
    if len(result) != 6763:
        raise ValueError(f"GB 2312 has {len(result)} hanzi, expected 6763")
    return result


def gb18030_tables(generated: Path) -> None:
    """Map BMP scalars to dense indices. Supplementary scalars use a single linear range."""
    decode = [0] * (39420 + 126 * 190)
    encode = [0] * 65536
    for scalar in range(128, 65536):
        if 0xd800 <= scalar <= 0xdfff:
            continue
        raw = chr(scalar).encode("gb18030")
        if len(raw) == 2:
            a, b = raw
            index = 39420 + (a - 129) * 190 + b - 64 - (b > 127)
        else:
            a, b, c, d = raw
            index = ((a - 129) * 10 + b - 48) * 1260 + (c - 129) * 10 + d - 48
        if decode[index]:
            raise ValueError("Non-invertible GB18030 codec")
        encode[scalar], decode[index] = index, scalar
    generated.mkdir(parents=True, exist_ok=True)
    with (generated / "gb18030.h").open("w", encoding="ascii") as out:
        out.write("#include <stdint.h>\n")
        for name, table in (("gb_decode", decode), ("gb_encode", encode)):
            out.write(f"static const uint16_t {name}[] = {{\n")
            for i in range(0, len(table), 16):
                out.write(",".join(map(str, table[i:i + 16])) + ",\n")
            out.write("};\n")


def codepoint_sets() -> dict[str, list[int]]:
    latin = ranges((0x20, 0x7E), (0xA0, 0x17F), (0x2010, 0x2027), (0x2030, 0x203A), (0x20AC, 0x20AC),
                   (0x2122, 0x2122), (0x2190, 0x2193), (0x2212, 0x2212))
    # Every character of the display-name registry is covered too.
    registry = [ord(c) for c in NAMES.read_text(encoding="utf-8") if ord(c) >= 0x2E80]
    # HarfBuzz can decompose every modern Hangul syllable when the font has
    # conjoining jamo and the three positional features in FONT_FEATURES.
    common = ranges((0x300, 0x52F), (0x1E00, 0x1FFF), (0x2000, 0x27BF))
    ui = sorted(set(latin + common))
    cjk = sorted(set(ui + ranges((0x1100, 0x11FF), (0x3000, 0x30FF), (0x3130, 0x318F),
                                 (0x31F0, 0x31FF), (0xFF00, 0xFFEF))
                     + gb2312_hanzi() + registry))
    return {"noto-sans": ui, "noto-sans-mono-cjk": cjk}


def descriptors() -> dict[str, dict]:
    found = ports.load()
    errors = ports.validate(found)
    if errors:
        raise ValueError("\n".join(errors))
    return found


def admit_file(archives: Path, port: dict) -> Path:
    path = (archives / port["archive"]).resolve()
    if not path.is_file() or wl.digest(path) != port["sha256"]:
        raise ValueError(f"{port['archive']}: missing or differs from the ports/{port['name']} pin")
    return path


def record(port: dict) -> dict:
    return {"version": port["version"], "archive": port["archive"], "sha256": port["sha256"], "url": port["url"],
            "license": port["license"]}


def prepare(archives: Path, work: Path, log, native: bool = False, staged=False) -> dict:
    found = descriptors()
    trees, records = {}, {}
    for name in (("harfbuzz",) if staged else TEXT_PORTS if native else LIB_PORTS):
        port = found[name]
        trees[name] = wl.extract(admit_file(archives, port), port, work / "src")
        records[name] = record(port) | {"patches": wl.apply_patches(trees[name], port, log)}
    return {"trees": trees, "records": records}


def generate(scanner: Path | None, trees: dict, generated: Path, run) -> None:
    if scanner is None:
        freetype_sources.config(trees["freetype"], generated)
        return
    generated.mkdir(parents=True)
    wayland, protocols = trees["wayland"], trees["wayland-protocols"]
    core = wayland / "protocol/wayland.xml"
    xdg = protocols / "stable/xdg-shell/xdg-shell.xml"
    for mode, source, target in (("client-header", core, "wayland-client-protocol.h"),
                                 ("public-code", core, "wayland-protocol.c"),
                                 ("client-header", xdg, "xdg-shell-client-protocol.h"),
                                 ("private-code", xdg, "xdg-shell-protocol.c"),
                                 ("client-header", wl.OK_SHELL, "ok-shell-v1-client-protocol.h"),
                                 ("private-code", wl.OK_SHELL, "ok-shell-v1-protocol.c")):
        run([str(scanner), "-s", mode, str(source), str(generated / target)])
    for stem, source in wl.input_protocols(protocols).items():
        run([str(scanner), "-s", "client-header", str(source), str(generated / f"{stem}-client-protocol.h")])
        run([str(scanner), "-s", "private-code", str(source), str(generated / f"{stem}-protocol.c")])
    version = json.loads((ROOT / "ports/wayland/port.json").read_text())["version"]
    major, minor, micro = version.split(".")
    (generated / "wayland-version.h").write_text(wl.substitute(wayland / "src/wayland-version.h.in", {
        "WAYLAND_VERSION_MAJOR": major, "WAYLAND_VERSION_MINOR": minor, "WAYLAND_VERSION_MICRO": micro,
        "WAYLAND_VERSION": version}))
    (wayland / "config.h").write_text(wl.wayland_config(version))
    freetype_sources.config(trees["freetype"], generated)


def build_all(builder: wl.Builder, trees: dict, generated: Path, cxx_includes: list[str], host: bool,
              sanitize: bool = False, arch: str | None = None, sdk: Path | None = None, library=None) -> dict:
    harfbuzz = trees["harfbuzz"]
    winc = []
    libraries = {}
    extensions = generated
    if library:
        extensions = library.root / "generated"
        libraries.update(library.archives(wayland_stage.CLIENT))
        ftinc = ["-I" + str(generated), "-I" + str(library.root / "include")]
    else:
        if sdk is None:
            wayland = trees["wayland"]
            winc = ["-I" + str(generated), "-I" + str(wayland / "src"), "-I" + str(wayland)]
            libraries["libwayland-client.a"] = builder.archive("libwayland-client.a", builder.objects(
                "wayland-client", [wayland / s for s in wl.WAYLAND_CLIENT + wl.WAYLAND_PRIVATE + wl.WAYLAND_UTIL] +
                [generated / "wayland-protocol.c"], wl.WAYLAND_CFLAGS + winc))
        ftinc = ["-I" + str(generated), "-I" + str(trees["freetype"] / "include")]
        libraries["libfreetype.a"] = builder.archive("libfreetype.a", builder.objects(
            "freetype", [trees["freetype"] / s for s in freetype_sources.SOURCES], freetype_sources.CFLAGS + ftinc))
    hbinc = ["-I" + str(harfbuzz / "src")]
    libraries["libharfbuzz.a"] = builder.archive("libharfbuzz.a", builder.objects(
        "harfbuzz", [harfbuzz / s for s in HARFBUZZ], HB_CXXFLAGS + cxx_includes + hbinc))
    gui_flags = APP_CFLAGS + ftinc + hbinc + winc + ["-I" + str(ROOT / "lib/gui")]
    gb18030_tables(generated)
    core = builder.objects("okgui", GUI, gui_flags + (["-DOK_GUI_NATIVE"] if sdk else []))
    audio = builder.objects("audio-client", AUDIO_CLIENT, gui_flags)
    core = core + audio
    if sdk is not None:
        libraries["libokaudio.a"] = builder.archive("libokaudio.a", audio)
        gui_flags = gui_flags + ["-I" + str(sdk / "include"), "-DOK_GUI_SERVER_FRAME", "-DOK_GUI_NATIVE"]
        window = builder.objects("okgui-window", GUI_NATIVE, gui_flags)
    else:
        window = builder.objects("okgui-window", [*GUI_WAYLAND, extensions / "xdg-shell-protocol.c",
                                                  generated / "ok-shell-v1-protocol.c",
                                                  extensions / "text-input-unstable-v3-protocol.c",
                                                  generated / "input-method-unstable-v2-protocol.c",
                                                  generated / "virtual-keyboard-unstable-v1-protocol.c"],
                                 gui_flags)
    app_flags = gui_flags + ["-I" + str(ROOT / "apps/gui" / name) for name in ("terminal", "editor", "files", "logs", "settings", "taskmgr", "session",
                                                                         "calc", "clock", "viewer", "music",
                                                                         "greeter", "desktop", "ime")]
    terminal_core = builder.objects("terminal-core", TERMINAL_CORE, app_flags)
    editor_core = builder.objects("editor-core", EDITOR_CORE, app_flags)
    terminal = builder.objects("terminal", [TERMINAL_MAIN], app_flags)
    editor = builder.objects("editor", [EDITOR_MAIN], app_flags)
    shot_core = builder.objects("shot-core", SHOT_CORE, app_flags)
    shot = builder.objects("shot", [SHOT_MAIN], app_flags)
    probe = builder.objects("image-probe", [IMAGE_PROBE], app_flags)
    image = builder.objects("image", IMAGE, app_flags)
    kit = builder.objects("appkit", APPKIT, gui_flags)
    libraries["libokgui.a"] = builder.archive("libokgui.a", core + window + kit + image + probe)
    viewer_model = builder.objects("viewer-core", VIEWER_CORE, app_flags)
    viewer_core = viewer_model + probe + image
    viewer = builder.objects("viewer", [VIEWER_MAIN], app_flags)
    media_probe = builder.objects("media-probe", [MEDIA_PROBE], app_flags)
    media = builder.objects("media", MEDIA, app_flags) + media_probe + image + probe
    music_core = builder.objects("music-core", MUSIC_CORE, app_flags) + media
    music = builder.objects("music", [MUSIC_MAIN], app_flags)
    files_core = builder.objects("files-core", FILES_CORE, app_flags) + probe + image + media_probe
    logs_core = builder.objects("logs-core", LOGS_CORE, app_flags)
    files = builder.objects("files", [FILES_MAIN], app_flags)
    logs = builder.objects("logs", [LOGS_MAIN], app_flags)
    settings = builder.objects("settings", [SETTINGS_MAIN], app_flags)
    admin = builder.objects("admin", ADMIN, app_flags)
    password_client = builder.objects("passwd-client", PASSWD_CLIENT, app_flags)
    passwd = builder.objects("passwd", [PASSWD_MAIN], app_flags)
    prefs_core = builder.objects("prefs-core", PREFS_CORE, app_flags) + password_client
    prefs = builder.objects("prefs", [PREFS_MAIN], app_flags)
    clock_core = builder.objects("clock-core", CLOCK_CORE, app_flags)
    clock = builder.objects("clock", [CLOCK_MAIN], app_flags)
    calc_core = builder.objects("calc-core", CALC_CORE, app_flags)
    pkg_core = builder.objects("pkg-core", PKG_CORE, app_flags)
    pkg_client = builder.objects("pkg-client", [PKG_CLIENT], app_flags) + [password_client[1]]
    pkg = builder.objects("pkg", [PKG_MAIN], app_flags) + pkg_client + pkg_core
    calc = builder.objects("calc", [CALC_MAIN], app_flags)
    disk_client = builder.objects("disk-client", DISKS_CLIENT, app_flags)
    disk_worker = builder.objects("disk-worker", DISKS_SERVICE, app_flags)
    disk_gui = builder.objects("disks", [DISKS_GUI / "main.c", DISKS_GUI / "view.c"], app_flags)
    tasks_core = builder.objects("tasks-core", TASKS_CORE, app_flags)
    tasks = builder.objects("tasks", [TASKS_MAIN], app_flags) + password_client
    session_client = builder.objects("session-client", SESSION_CLIENT, app_flags)
    greeter_core = builder.objects("greeter-core", GREETER_CORE, app_flags) + session_client
    setup = builder.objects("setup", SETUP_COMMON, app_flags)
    installer = builder.objects("installer", [SETUP / "main.c"], app_flags) + setup
    about = builder.objects("about", [ABOUT_MAIN], app_flags)
    greeter = builder.objects("greeter", [GREETER_MAIN], app_flags) + setup
    store_flags = ["-I" + str(ROOT / "lib" / lib / "include") for lib in ("oap", "netproto")]
    shell_core = builder.objects("desktop-core", SHELL_CORE, app_flags + store_flags) + image + probe
    desktop = builder.objects("desktop", SHELL_MAIN, app_flags) + session_client + disk_client
    if sdk is None:
        ime_core = builder.objects("ime-core", IME_CORE, app_flags)
        ime = builder.objects("ime", [IME_MAIN], app_flags)
    toolkit = [libraries["libokgui.a"]]
    if sdk is None:
        toolkit.append(libraries["libwayland-client.a"])
    toolkit += [libraries["libharfbuzz.a"], libraries["libfreetype.a"]]
    if RUNTIME.get(arch):
        libraries["libokgui-runtime.a"] = builder.archive("libokgui-runtime.a", builder.objects(
            "runtime", RUNTIME[arch], ["-std=c11", "-O2", "-fno-builtin", "-Wall", "-Werror"]))
        toolkit.append(libraries["libokgui-runtime.a"])
    system = ["-lm"] if host else []
    programs = {
        "wlterm": builder.link("wlterm", terminal + terminal_core, toolkit, system),
        "wledit": builder.link("wledit", editor + editor_core, toolkit, system),
        "wlfiles": builder.link("wlfiles", files + files_core, toolkit, system),
        "wlshot": builder.link("wlshot", shot + shot_core, toolkit, system),
        "wlmusic": builder.link("wlmusic", music + music_core, toolkit, system),
        "wlviewer": builder.link("wlviewer", viewer + viewer_core, toolkit, system),
        "wllogs": builder.link("wllogs", logs + logs_core + password_client, toolkit, system),
        "wlsettings": builder.link("wlsettings", prefs + prefs_core, toolkit, system),
    }
    programs.update({
        "wldisks": builder.link("wldisks", disk_gui + disk_client, toolkit, system),
        "diskctl": builder.link("diskctl", builder.objects("diskctl", [DISKS / "main.c"], app_flags) + disk_client, [], []),
        "disk-worker": builder.link("disk-worker", disk_worker + disk_client, [], []),
        "wlpkg": builder.link("wlpkg", pkg, toolkit, system),
        "wlabout": builder.link("wlabout", about, toolkit, system),
        "wlclock": builder.link("wlclock", clock + clock_core, toolkit, system),
        "wlcalc": builder.link("wlcalc", calc + calc_core, toolkit, system),
        "wltasks": builder.link("wltasks", tasks + tasks_core, toolkit, system),
        "desktop-settings": builder.link("desktop-settings", settings, toolkit, system),
        "wlinstall": builder.link("wlinstall", installer, toolkit, system),
        "wlgreeter": builder.link("wlgreeter", greeter + greeter_core, toolkit, system),
        "wldesktop": builder.link("wldesktop", desktop + shell_core, toolkit, system),
        "admin": builder.link("admin", admin, [], []),
        "passwd": builder.link("passwd", passwd + password_client, toolkit, system),
    })
    if sdk is None:
        programs["wlime"] = builder.link("wlime", ime + ime_core, toolkit, system)
    else:
        for name, sources in AUDIO_PROGRAMS.items():
            programs[name] = builder.link(name, builder.objects(name, sources, app_flags),
                                          [] if name == "audiod" else [libraries["libokaudio.a"]], [])
        engine = builder.objects("native-ime", native_ime.ENGINE, app_flags)
        programs["pinyin"] = builder.link("pinyin", engine, toolkit, system)
        if host:
            client = builder.objects("shot-client", [ROOT / "tests/desktop/shot_client_tests.c"], app_flags)
            programs["shot_client_tests"] = builder.link("shot_client_tests", client + shot_core, toolkit, system)
            test = builder.objects("native-tests", [NATIVE_TEST], app_flags)
            wraps = ("open", "close", "read", "ioctl", "mmap", "munmap", "poll", "clock_gettime",
                     "__read_chk", "__poll_chk")
            programs["native_tests"] = builder.link("native_tests", test, toolkit,
                                                    [f"-Wl,--wrap={name}" for name in wraps] + system)
    if host:
        # Hosted model tests: no display server, the same toolkit and app cores.
        headless = toolkit if sdk else [libraries["libharfbuzz.a"], libraries["libfreetype.a"]]
        tests = builder.objects("tests", HOST_TESTS + [REFERENCE], app_flags + ["-Wno-error=unused-function"])
        programs["unit_tests"] = builder.link("unit_tests", [tests[0]] + core + terminal_core + editor_core + files_core + logs_core + prefs_core + tasks_core
                                              + shot_core,
                                              headless, ["-lm", "-Wl,--wrap=malloc", "-Wl,--wrap=FT_Set_Pixel_Sizes"])
        kit_tests = builder.objects("appkit-tests", [ROOT / "tests/desktop/appkit_tests.c"],
                                    app_flags + ["-I" + str(ROOT / "lib")])
        programs["appkit_tests"] = builder.link("appkit_tests", kit_tests, toolkit, [*system, "-pthread"])
        pixels = builder.objects("appkit-pixels", [ROOT / "tests/desktop/appkit_pixels.c"], app_flags)
        programs["appkit_pixels"] = builder.link("appkit_pixels", pixels + calc_core + prefs_core, toolkit, system)
        clock_tests = builder.objects("clock-tests", [CLOCK_TEST], app_flags)
        programs["clock_tests"] = builder.link("clock_tests", clock_tests + clock_core, toolkit, system)
        calc_tests = builder.objects("calc-tests", [CALC_TEST], app_flags)
        programs["calc_tests"] = builder.link("calc_tests", calc_tests + calc_core + core, headless, system)
        pkg_tests = builder.objects("pkg-tests", [PKG_TEST], app_flags)
        programs["packages_tests"] = builder.link("packages_tests", pkg_tests + pkg_client + pkg_core + core, headless,
                                                   [*system, "-Wl,--wrap=connect,--wrap=getsockopt,--wrap=send,--wrap=recv,--wrap=execv"])
        programs["reference"] = builder.link("reference", [tests[1]] + calc_core + shot_core + pkg_core
                                             + core + terminal_core + editor_core + files_core + logs_core + prefs_core + tasks_core + viewer_model,
                                             headless, ["-lm"])
        shell_tests = builder.objects("shell-tests", SHELL_TESTS, app_flags)
        shell_models = core + greeter_core + shell_core
        # The other Wayland client files each stand in for the display server.
        leave = [] if sdk else builder.objects("leave-tests", LEAVE_TESTS, app_flags)
        programs["shell_tests"] = builder.link("shell_tests", shell_tests[:1] + leave + shell_models, toolkit, system + ["-Wl,--wrap=malloc,--wrap=gui_icon_find"])
        programs["shell_reference"] = builder.link("shell_reference", shell_tests[1:] + shell_models, headless, system)
        if sdk is None:
            ime_tests = builder.objects("ime-tests", IME_TESTS, app_flags)
            for name, test in zip(("ime_tests", "ime_reference"), ime_tests):
                programs[name] = builder.link(name, [test] + core + ime_core, headless, ["-lm"])
            layer_test = builder.objects("layer-client", [ROOT / "tests/desktop/layer_client_tests.c"], app_flags)
            programs["layer_client_tests"] = builder.link("layer_client_tests", layer_test, toolkit, system)
        programs["program_tests"] = builder.link("program_tests", builder.objects(
            "program-tests", [PROGRAM_TEST], app_flags) + terminal_core + editor_core, toolkit, system)
        edit_test = builder.objects("edit-client", [ROOT / "tests/desktop/editor_client_tests.c"], app_flags)
        programs["editor_client_tests"] = builder.link("editor_client_tests", edit_test + editor_core, toolkit,
                                                       [*system, "-Wl,--wrap=malloc", "-Wl,--wrap=sigaction"])
        files_test = builder.objects("files-client", [ROOT / "tests/desktop/files_client_tests.c"], app_flags)
        programs["files_client_tests"] = builder.link("files_client_tests", files_test + files_core, toolkit,
                                                      [*system, "-Wl,--wrap=gui_list_add,--wrap=write"])
        codecs = builder.objects("archive-tests", [ROOT / "tests/desktop/archive_tests.c", ARCHIVE,
                                                    ROOT / "lib/image/inflate.c"], app_flags)
        programs["archive_tests"] = builder.link("archive_tests", codecs, [], system)
        operations = builder.objects("files-operations", [ROOT / "tests/desktop/files_operations_tests.c",
                                                          ROOT / "apps/gui/files/operations.c"], app_flags)
        programs["files_operations_tests"] = builder.link("files_operations_tests", operations + codecs[1:], toolkit,
            [*system, "-Wl,--wrap=syscall,--wrap=fsync,--wrap=statvfs,--wrap=write,--wrap=geteuid,--wrap=unlinkat,--wrap=fchown"])
        viewer_test = builder.objects("viewer-tests", [ROOT / "tests/desktop/viewer_tests.c"], app_flags)
        programs["viewer_tests"] = builder.link("viewer_tests", viewer_test + viewer_core, toolkit, system)
        music_test = builder.objects("music-tests", [MUSIC_TEST], app_flags)
        programs["music_tests"] = builder.link("music_tests", music_test + music_core + core, headless,
                                               [*system, "-Wl,--wrap=audio_open,--wrap=audio_write,--wrap=audio_drop,--wrap=audio_drain"])
        media_test = builder.objects("media-tests", [MEDIA_TEST], app_flags)
        programs["media_tests"] = builder.link("media_tests", media_test + media, [], system)
        image_test = builder.objects("image-tests", [ROOT / "tests/desktop/image_tests.c"], app_flags)
        programs["image_tests"] = builder.link("image_tests", image_test + image + probe, [], system)
        task_test = builder.objects("task-client", [ROOT / "tests/desktop/task_client_tests.c"], app_flags)
        programs["task_client_tests"] = builder.link("task_client_tests", task_test + tasks_core + password_client, toolkit, system)
        log_test = builder.objects("log-client", [ROOT / "tests/desktop/logs_client_tests.c"], app_flags)
        programs["logs_client_tests"] = builder.link("logs_client_tests", log_test + logs_core + password_client, toolkit, system)
        shell_test = builder.objects("desktop-client", [ROOT / "tests/desktop/desktop_client_tests.c"], app_flags)
        programs["desktop_client_tests"] = builder.link(
            "desktop_client_tests", shell_test + shell_core + desktop[1:], toolkit, system)
        # Every program but the input method, on a window that compares its
        # partial frames with complete ones (tests/desktop/repaint_driver.h).
        drivers = [ROOT / "tests/desktop/repaint_driver.c", ROOT / "tests/desktop/repaint_shell.c"]
        wrapped = REPAINT_WRAPS
        if sdk:
            drivers.append(ROOT / "tests/desktop/repaint_native.c")
            wrapped += ("gui_window_run", "ioctl", "mmap", "munmap", "poll", "__poll_chk", "clock_gettime", "close")
        driver = builder.objects("repaint-tests", drivers, app_flags)
        wraps = [f"-Wl,--wrap={name}" for name in wrapped]
        media = builder.objects("disk-model", [ROOT / "tests/disks/model.c"], app_flags) + disk_client[:1]
        pictures = builder.objects("disk-pictures", [ROOT / "tests/disks/pictures.c"], app_flags)
        programs["disk_pictures"] = builder.link("disk_pictures", pictures + media + disk_gui[1:] + shot_core[-1:],
                                                 toolkit, system)
        for name, objects in (("wldisks", disk_gui + media + kit), ("wlterm", terminal + terminal_core), ("wledit", editor + editor_core),
                              ("wlshot", shot + shot_core), ("wlabout", about + kit + image + probe),
                              ("wlinstall", installer),
                              ("wlfiles", files + files_core), ("wllogs", logs + logs_core + password_client),
                              ("wlviewer", viewer + viewer_core), ("wlmusic", music + music_core),
                              ("wlsettings", prefs + prefs_core), ("wltasks", tasks + tasks_core),
                              ("wlcalc", calc + calc_core), ("wlclock", clock + clock_core), ("wlpkg", pkg),
                              ("wlgreeter", greeter + greeter_core), ("wldesktop", desktop + shell_core)):
            extra = ["-Wl,--wrap=geteuid,--wrap=lstat,--wrap=connect"] if name == "wlinstall" else []
            programs[f"repaint_{name}"] = builder.link(f"repaint_{name}", driver + objects + core, headless,
                                                       ["-lm", *wraps, *extra])
        if sdk is None:
            input_test = builder.objects("wayland-input", [ROOT / "tests/desktop/wayland_input_tests.c"], app_flags)
            programs["wayland_input_tests"] = builder.link("wayland_input_tests", input_test, toolkit, system)
            save_test = builder.objects("ime-save", [ROOT / "tests/desktop/ime_save_tests.c"], app_flags)
            programs["ime_save_tests"] = builder.link("ime_save_tests", save_test + ime_core, toolkit, system)
        # The C++ runtime of the host is linked only where the host compiler
        # needs it for sanitizers; the target links none.
    if library:
        for name in wayland_stage.CLIENT:
            del libraries[name]
    return {"libraries": libraries, "programs": programs}


def cxx_include_dirs(toolchain: dict, frontend: dict | None, abi_flags: list[str]) -> list[str]:
    """tools/desktop/cxx, then the toolchain's freestanding libstdc++ headers
    (the multilib's c++config.h directory when there is one)."""
    root = Path(toolchain["bindir"]).parent / toolchain["triple"] / "include/c++" / toolchain["version"]
    target = root / toolchain["triple"]
    multi = subprocess.check_output([toolchain["compiler"], *abi_flags, "-print-multi-directory"], text=True).strip()
    bits = target / multi if multi != "." and (target / multi / "bits/c++config.h").is_file() else target
    if not (root / "type_traits").is_file() or not (bits / "bits/c++config.h").is_file():
        raise ValueError(f"no freestanding libstdc++ headers under {root}")
    return ["-isystem", str(CXX_SHIM), "-isystem", str(root), "-isystem", str(bits)]


def launcher_files() -> list[Path]:
    # Executable launch commands have an explicit inventory, like the binaries.
    entries = [
        "about",
        "calc",
        "clock",
        "disks",
        "editor",
        "files",
        "help",
        "logs",
        "music",
        "pkg",
        "screenshot",
        "settings",
        "tasks",
        "terminal",
        "viewer",
    ]
    files = [ENTRIES / (name + ".desktop") for name in entries]
    if set(files) != set(ENTRIES.iterdir()) or any(f.is_symlink() or not f.is_file() for f in files):
        raise ValueError("untracked or missing launcher entry")
    return files


def source_hashes(native: bool = False, stage_pin=None) -> dict:
    if native:
        files = [*AUDIO_CLIENT, AUDIO / "audio.h", AUDIO / "protocol.h",
                 ROOT / "apps/lib/poll_deadline.h",
                 *[path for sources in AUDIO_PROGRAMS.values() for path in sources],
                 *[ROOT / "apps/audiod" / name for name in ("mixer.h", "output.h", "store.h")],
                 *PKG_CORE, PKG_MAIN, PKG_CLIENT, *SHOT_CORE, SHOT_MAIN,
                 *MUSIC_CORE, MUSIC_MAIN, MEDIA_PROBE, *MEDIA, *VIEWER_CORE, VIEWER_MAIN, IMAGE_PROBE, *IMAGE,
                 *GUI, *APPKIT, *DISKS_FILES, ABOUT_MAIN, *GUI_NATIVE, Path(native_ime.__file__).resolve(),
                 *native_ime.HEADERS, *native_ime.ENGINE, *PINYIN, ROOT / "lib/gui/native/window.h", ROOT / "lib/gui/native/desktop_keys.h", ROOT / "lib/gui/native.h",
                 *TERMINAL_CORE, TERMINAL_MAIN, *EDITOR_CORE, EDITOR_MAIN, *FILES_CORE, FILES_MAIN,
                 *LOGS_CORE, LOGS_MAIN, SETTINGS_MAIN, *PREFS_CORE, PREFS_MAIN, *TASKS_CORE, TASKS_MAIN,
                 *CLOCK_CORE, CLOCK_MAIN, *CALC_CORE, CALC_MAIN,
                 *ADMIN, *ADMIN_HEADERS, PASSWD_MAIN, *PASSWD_CLIENT, *PASSWD_HEADERS, *SESSION_CLIENT, *GREETER_CORE, GREETER_MAIN, *SETUP_FILES, *SHELL_CORE, *SHELL_MAIN,
                 *[h for h in HEADERS if h.parent.name != "ime" and h.name not in ("wayland.h", "textinput.h")],
                 NAMES, *ports.tree_files(SAMPLES), *launcher_files(), GUIDE, GUIDE_ZH, *ports.tree_files(CXX_SHIM),
                 *[path for paths in RUNTIME.values() for path in paths],
                 Path(__file__).resolve(), Path(wl.__file__).resolve(), Path(freetype_sources.__file__).resolve(),
                 ROOT / "tools/kernel_sdk.py", *[ROOT / "ports" / name / "LICENSE" for name in FONT_PORTS + DICTIONARY_PORTS]]
        return ports.source_hashes(files, TEXT_PORTS + FONT_PORTS + DICTIONARY_PORTS)
    files = [*PKG_CORE, PKG_MAIN, PKG_CLIENT, PKG_TEST, *AUDIO_CLIENT, AUDIO / "audio.h", AUDIO / "protocol.h", *MUSIC_CORE, MUSIC_MAIN, MEDIA_PROBE, *MEDIA, *VIEWER_CORE, VIEWER_MAIN, IMAGE_PROBE, *IMAGE, *SHOT_CORE, SHOT_MAIN, *CLOCK_CORE, CLOCK_MAIN, *CALC_CORE, CALC_MAIN, CALC_TEST, CLOCK_TEST, *GUI, *APPKIT, *DISKS_FILES, ABOUT_MAIN, *GUI_WAYLAND, *TERMINAL_CORE, TERMINAL_MAIN, *EDITOR_CORE, EDITOR_MAIN, *FILES_CORE, FILES_MAIN,
             *LOGS_CORE, LOGS_MAIN, SETTINGS_MAIN, *PREFS_CORE, PREFS_MAIN, *TASKS_CORE, TASKS_MAIN, *ADMIN, *ADMIN_HEADERS, PASSWD_MAIN, *PASSWD_CLIENT, *PASSWD_HEADERS, *SESSION_CLIENT, *GREETER_CORE, GREETER_MAIN, *SETUP_FILES,
             *SHELL_CORE, *SHELL_MAIN, *IME_CORE, IME_MAIN, *PINYIN, *launcher_files(), GUIDE, GUIDE_ZH, NAMES, *HEADERS, FONTSUBSET,
             *ports.tree_files(CXX_SHIM), *[path for paths in RUNTIME.values() for path in paths],
             Path(freetype_sources.__file__).resolve(),
             *ports.tree_files(SAMPLES), *HOST_TESTS, MUSIC_TEST, MEDIA_TEST, PROGRAM_TEST, RECORDINGS, ROOT / "tests/desktop/layer_client_tests.c", REFERENCE, *SHELL_TESTS, *LEAVE_TESTS, *IME_TESTS, wl.OK_SHELL,
             Path(__file__).resolve(), Path(wl.__file__).resolve(),
             *[ROOT / "ports" / name / "LICENSE" for name in FONT_PORTS + DICTIONARY_PORTS],
             wl.PROTOCOL_PINS, wl.INPUT_METHOD, wl.VIRTUAL_KEYBOARD]
    if stage_pin:
        files.remove(Path(freetype_sources.__file__).resolve())
        return ports.source_hashes([*files, *wayland_stage.SOURCES], ("harfbuzz",) + FONT_PORTS + DICTIONARY_PORTS)
    return ports.source_hashes(files, LIB_PORTS + FONT_PORTS + DICTIONARY_PORTS)


def build_inputs(native: bool = False, stage_pin=None) -> dict:
    if native and stage_pin:
        raise ValueError("native desktop cannot use Wayland libraries")
    extra = {"wayland_stage_sha256": stage_pin} if stage_pin else {}
    return {**ports.target_inputs(source_hashes(native, stage_pin)), **extra, "startup_trace": startup_flags.enabled(),
            "session_protocols": ["OKSESS1-enroll-login", "desktop-start-fd"]}


# ---- fonts ------------------------------------------------------------------

def font_inputs() -> dict:
    files = [FONTSUBSET, NAMES, Path(__file__).resolve(), Path(wl.__file__).resolve(),
             *(ROOT / "ports" / name / "LICENSE" for name in FONT_PORTS)]
    return ports.source_hashes(files, ("harfbuzz", *FONT_PORTS))


def command_fonts(args) -> int:
    out = wl.new_output(args.out)
    found = descriptors()
    archives = args.archives.resolve()
    with (out / "build.log").open("w") as log:
        harfbuzz = found["harfbuzz"]
        tree = wl.extract(admit_file(archives, harfbuzz), harfbuzz, out / "work")
        tool = out / "bin/fontsubset"
        tool.parent.mkdir()
        builder = wl.Builder([args.cxx], "ar", out, log, False, host=True)
        # harfbuzz-subset.cc is the whole library plus the subsetter.
        objects = builder.objects("harfbuzz", [tree / s for s in HARFBUZZ_SUBSET],
                                  ["-std=c++11", "-O2", "-fno-exceptions", "-fno-rtti", "-DHB_NO_MT",
                                   "-I" + str(tree / "src")])
        builder.cc = [args.cc]
        objects += builder.objects("fontsubset", [FONTSUBSET], ["-std=c11", "-O2", "-I" + str(tree / "src")])
        builder.run([args.cxx, *map(str, objects), "-lm", "-o", str(tool)])
        share = out / "share/fonts/okgui"
        share.mkdir(parents=True)
        licenses = out / "share/licenses"
        sets = codepoint_sets()
        results = {}
        for name in FONT_PORTS:
            port = found[name]
            source = admit_file(archives, port)
            listing = out / f"{name}.codepoints"
            listing.write_text("".join(f"{code:x}\n" for code in sets[name]))
            target = share / FONT_FILES[name]
            features = [FONT_FEATURES[name]] if FONT_FEATURES[name] else []
            report = subprocess.run([str(tool), str(source), str(listing), str(target), *features], check=True,
                                    capture_output=True, text=True).stdout.strip()
            log.write(report + "\n")
            (licenses / name).mkdir(parents=True)
            shutil.copyfile(ROOT / "ports" / name / "LICENSE", licenses / name / "LICENSE")
            results[name] = record(port) | {
                "codepoints": len(sets[name]), "codepoints_sha256": wl.digest(listing), "subsetter": report,
                "file": f"share/fonts/okgui/{FONT_FILES[name]}", "size": target.stat().st_size,
                "layout_features": FONT_FEATURES[name] or "hb-subset default",
                "license_file_sha256": wl.digest(ROOT / "ports" / name / "LICENSE")}
    files = {str(path.relative_to(out)): wl.digest(path) for path in sorted((out / "share").rglob("*"))
             if path.is_file()}
    manifest = {"schema_version": SCHEMA, "name": "desktop-fonts", "harfbuzz": record(found["harfbuzz"]),
                "host_cc": args.cc, "host_cxx": args.cxx,
                "host_cxx_version": subprocess.check_output([args.cxx, "--version"], text=True).splitlines()[0],
                "commands": builder.commands, "fonts": results, "files": files,
                "sources": font_inputs()}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    shutil.rmtree(out / "work")
    sizes = ", ".join(f"{name} {result['size']} bytes" for name, result in results.items())
    print(f"[desktop] fonts: {sizes}; manifest {wl.digest(out / 'manifest.json')}")
    return 0


def admit_fonts(directory: Path, manifest_sha256: str | None) -> dict:
    directory = directory.resolve()
    path = directory / "manifest.json"
    if manifest_sha256 is not None and wl.digest(path) != manifest_sha256:
        raise ValueError("font manifest differs from the pinned SHA-256")
    manifest = json.loads(path.read_text())
    if manifest.get("schema_version") != SCHEMA or manifest.get("name") != "desktop-fonts":
        raise ValueError("not a desktop font build")
    ports.check_inputs(manifest, {"sources": font_inputs()})
    found = descriptors()
    for name in FONT_PORTS:
        if manifest["fonts"].get(name, {}).get("sha256") != found[name]["sha256"]:
            raise ValueError(f"font build is not from the ports/{name} pin")
    ports.check_inventory(directory, manifest["files"], "share")
    for name, expected in manifest["files"].items():
        target = directory / name
        if not target.is_file() or target.is_symlink() or wl.digest(target) != expected:
            raise ValueError(f"font artifact mismatch: {name}")
    return manifest


# The kernel resolves path components of at most 31 bytes (ENAMETOOLONG
# beyond; ObfuscationKernel docs/modules/filesystem.md), so every staged name
# must fit.
COMPONENT_LIMIT = 31


def check_components(stage: Path) -> None:
    for path in stage.rglob("*"):
        name = path.name
        if len(name.encode()) > COMPONENT_LIMIT:
            raise ValueError(f"staged name longer than {COMPONENT_LIMIT} bytes: {path.relative_to(stage)}")


def guide_pages() -> dict[str, str]:
    source = GUIDE.read_text(encoding="utf-8")
    start, end = "<!-- guide -->", "<!-- /guide -->"
    if source.count(start) != 1 or source.count(end) != 1 or source.index(start) > source.index(end):
        raise ValueError("expected one desktop guide block")
    body = source.partition(start)[2].partition(end)[0]
    paragraphs = [" ".join(p.split()) for p in body.strip().split("\n\n")]
    translations = {}
    for number, row in enumerate(GUIDE_ZH.read_text(encoding="utf-8").splitlines(), 1):
        key, _, value = row.partition("\t")
        if key in translations or "\t" in value or not any("\u4e00" <= c <= "\u9fff" for c in value):
            raise ValueError(f"{GUIDE_ZH}:{number}: expected one Chinese translation per paragraph")
        translations[key] = value
    if "" in paragraphs or set(paragraphs) != translations.keys():
        raise ValueError("desktop guide and translation differ")

    def wrap_chinese(line: str) -> str:
        # A short line containing a shell command can fit more than 26 characters.
        if sum(1 if c.isascii() else 2 for c in line) <= 52:
            return line
        return textwrap.fill(line, 26)

    return {"guide-en.txt": "\n\n".join(textwrap.fill(p, 52) for p in paragraphs) + "\n",
            "guide-zh.txt": "\n\n".join(wrap_chinese(translations[p]) for p in paragraphs) + "\n"}


def stage_share(out: Path, fonts_dir: Path, trees: dict, archives: Path, library=None) -> dict:
    """Fills stage/share; returns what the pinyin dictionary was made of."""
    share = out / "stage/share"
    shutil.copytree(fonts_dir / "share", share)
    licenses = share / "licenses"
    (licenses / "freetype").mkdir()
    for name in ("LICENSE.TXT", "docs/FTL.TXT"):
        target = licenses / "freetype" / Path(name).name
        if library:
            library.copy("share/licenses/freetype/" + target.name, target)
        else:
            shutil.copyfile(trees["freetype"] / name, target)
    (licenses / "utf8proc").mkdir()
    shutil.copyfile(ROOT / "ports/utf8proc/LICENSE.md", licenses / "utf8proc/LICENSE.md")
    (licenses / "harfbuzz").mkdir()
    shutil.copyfile(trees["harfbuzz"] / "COPYING", licenses / "harfbuzz/COPYING")
    for directory, destination in ((SAMPLES, "desktop-apps"), (ENTRIES, "applications")):
        (share / destination).mkdir()
        for source in (launcher_files() if directory == ENTRIES else ports.tree_files(directory)):
            shutil.copyfile(source, share / destination / source.name)
    (share / "okgui").mkdir()
    for name, page in guide_pages().items():
        (share / "desktop-apps" / name).write_text(page, encoding="utf-8")
    shutil.copyfile(NAMES, share / "okgui/names.tsv")
    data, summary = pinyin_dict.build(archives)
    (share / "okgui/pinyin.dat").write_bytes(data)
    found = descriptors()
    for name in DICTIONARY_PORTS:
        (licenses / name).mkdir()
        shutil.copyfile(ROOT / "ports" / name / "LICENSE", licenses / name / "LICENSE")
        summary[name] = record(found[name])
    check_components(out / "stage")
    return summary


# ---- target build -------------------------------------------------------------

def backend_inputs(args, compiler: Path | None = None) -> tuple[Path | None, Path | None, dict]:
    if args.backend == "wayland":
        if not args.scanner:
            raise ValueError("the Wayland backend requires --scanner")
        scanner = wl.admit_scanner(args.scanner)
        return scanner, None, {"scanner_sha256": wl.digest(scanner)}
    if not args.kernel_sdk:
        raise ValueError("the native backend requires --kernel-sdk")
    sdk = args.kernel_sdk.resolve()
    if compiler is None:
        # Hosted tests take the same UAPI from any validated profile.
        profile = json.loads((sdk / "manifest.json").read_text())
        arch, mode = profile.get("arch"), profile.get("mode")
    else:
        arch, mode = args.arch, args.mode
    manifest = kernel_sdk.validate_sdk(sdk, arch, mode, compiler)
    if WINDOW_HEADER not in manifest["files"]:
        raise ValueError("kernel SDK lacks a hashed window service interface")
    if "include/ok/uapi/input.h" not in manifest["files"]:
        raise ValueError("kernel SDK lacks a hashed input interface")
    return None, sdk, {"backend": "native", "window_version": kernel_sdk.WINDOW_VERSION,
                       "kernel_sdk_manifest_sha256": wl.digest(sdk / "manifest.json"),
                       "kernel_sdk_abi": manifest["abi_version"], "window_header_sha256": manifest["files"][WINDOW_HEADER]}


def command_build(args) -> int:
    from build_musl_probe import admit_musl_build
    from musl_source import inspect_elf, ppc_frontend, validate_build_path
    musl = args.musl_build.resolve()
    musl_manifest = admit_musl_build(musl, args.arch)
    if musl_manifest["mode"] != args.mode:
        raise ValueError("musl build mode differs from the requested mode")
    toolchain = ports.fallback_toolchain(args.toolchain, args.arch)
    if musl_manifest["tool_sha256"]["gcc"] != toolchain["tool_sha256"]["gcc"]:
        raise ValueError("compiler differs from the compiler that built the admitted musl sysroot")
    frontend = ppc_frontend(args.arch, args.ppc_clang, required=True)
    if bool(args.softfp_build) != bool(args.softfp_manifest_sha256):
        raise ValueError("soft-fp build and manifest hash must be supplied together")
    if args.arch == "mips64" and not args.softfp_build:
        raise ValueError("mips64 needs --softfp-build and --softfp-manifest-sha256 (tools/mips64_softfp.py)")
    supplements, softfp = [], None
    if args.softfp_build:
        from mips64_softfp import admit as admit_softfp
        archive, runtime = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch, args.mode,
                                        Path(toolchain["compiler"]))
        supplements = [str(archive)]
        softfp = {"manifest_sha256": args.softfp_manifest_sha256, "archive_sha256": wl.digest(archive),
                  "profile": runtime["profile"]}
    library = wayland_stage.admit(args, builder=True, frontend=frontend, runtime=softfp)
    stage_pin = library.pin if library else None
    scanner, sdk, inputs = backend_inputs(args, Path(toolchain["compiler"]))
    if library:
        inputs.update(stage_sdk_sha256=library.manifest["sdk_sha256"],
                      consumed_libraries=library.consumed(wayland_stage.CLIENT))
    programs = NATIVE_PROGRAMS if sdk else PROGRAMS
    fonts = admit_fonts(args.fonts, args.fonts_manifest_sha256)
    out = wl.new_output(args.out)
    validate_build_path(out)
    profile = ports.driver_profile(args.arch, musl, musl_manifest, toolchain, frontend, supplements, out,
                                   *([library.root] if library else [sdk] if sdk else []))
    (out / "driver.json").write_text(json.dumps(profile, indent=2) + "\n")
    driver = [sys.executable, "-B", str(ROOT / "tools/musl_cc.py"), str(out / "driver.json")]
    ar = str(Path(toolchain["bindir"]) / f"{toolchain['triple']}-ar")
    manifest = {"schema_version": SCHEMA, "name": "desktop-apps", "architecture": args.arch, "mode": args.mode,
                "programs": list(programs), "musl_manifest_sha256": wl.digest(musl / "manifest.json"),
                "musl_build": str(musl), "toolchain": toolchain, "frontend": frontend,
                "compiler_runtime_supplement": softfp, **inputs,
                "fonts_manifest_sha256": wl.digest(args.fonts.resolve() / "manifest.json"),
                "fonts": fonts["fonts"], **build_inputs(bool(sdk), stage_pin),
                "personality": {"elf_osabi": 3, "name": "linux"}, "linkage": "static",
                "qualification": "cross-build-only", "status": "building", "executed": False,
                "files": {}, "elf": {}, "libraries": {}}
    try:
        with (out / "build.log").open("w") as log:
            prepared = prepare(args.archives.resolve(), out / "work", log, bool(sdk), bool(library))
            manifest["ports"] = prepared["records"]
            builder = wl.Builder(driver, ar, out, log, args.mode == "debug", host=False,
                                 readelf=str(Path(toolchain["bindir"]) / f"{toolchain['triple']}-readelf"))
            if args.arch == "arm32":
                builder.common = ["-fno-short-enums"]
                builder.link_common = ["-Wl,--no-enum-size-warning"]
            builder.common += startup_flags.compile_flags(args.mode == "release")
            builder.link_common += startup_flags.link_flags(args.mode == "release")
            if library:
                wl.generate_local(scanner, out / "generated", builder.run, client_only=True)
            else:
                generate(scanner, prepared["trees"], out / "generated", builder.run)
            result = build_all(builder, prepared["trees"], out / "generated",
                               cxx_include_dirs(toolchain, frontend, profile["abi_flags"]), host=False, arch=args.arch, sdk=sdk, library=library)
            manifest["pinyin"] = stage_share(out, args.fonts.resolve(), prepared["trees"], args.archives.resolve(), library)
            manifest["commands"] = builder.commands
            for name, path in result["libraries"].items():
                manifest["libraries"][f"lib/{name}"] = wl.digest(path)
            for name, path in result["programs"].items():
                manifest["elf"][name] = inspect_elf(path, args.arch)
            for path in sorted((out / "stage").rglob("*")):
                if path.is_file():
                    manifest["files"][str(path.relative_to(out))] = wl.digest(path)
        manifest["status"] = "built-not-executed"
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        manifest["status"] = "build-failed"
        manifest["failure"] = str(exc)
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2, default=str) + "\n")
    shutil.rmtree(out / "work")
    print(f"[desktop] {args.arch}/{args.mode}: built {', '.join(programs)}; manifest {wl.digest(out / 'manifest.json')}")
    return 0


def admit(build_dir: Path, manifest_sha256: str | None, arch: str, mode: str | None = None,
          backend: str = "wayland", stage_pin=None) -> dict:
    """Recheck a cross build: manifest pin (when given), profile, status and every staged file."""
    build_dir = build_dir.resolve()
    path = build_dir / "manifest.json"
    if manifest_sha256 is not None and wl.digest(path) != manifest_sha256:
        raise ValueError("desktop-apps manifest differs from the pinned SHA-256")
    manifest = json.loads(path.read_text())
    if manifest.get("schema_version") != SCHEMA or manifest.get("name") != "desktop-apps":
        raise ValueError("not a desktop-apps build manifest")
    if manifest.get("architecture") != arch or (mode is not None and manifest.get("mode") != mode):
        raise ValueError("desktop-apps build profile differs from the image profile")
    if manifest.get("status") != "built-not-executed" or manifest.get("personality", {}).get("elf_osabi") != 3:
        raise ValueError("desktop-apps build is not a completed Linux-personality build")
    if backend not in ("wayland", "native") or manifest.get("backend", "wayland") != backend:
        raise ValueError("desktop-apps backend mismatch")
    programs = NATIVE_PROGRAMS if backend == "native" else PROGRAMS
    if sorted(manifest.get("programs", [])) != sorted(programs):
        raise ValueError("desktop-apps build lacks a program")
    files = manifest.get("files", {})
    if backend == "native":
        if "stage/share/okgui/pinyin.dat" not in files:
            raise ValueError("native desktop lacks the pinyin dictionary")
        kernel_sdk.validate_window_build(manifest)
        if not all(manifest.get(k) for k in ("kernel_sdk_manifest_sha256", "window_header_sha256")):
            raise ValueError("native desktop lacks Kernel SDK identity")
    ports.check_inventory(build_dir, files)
    for name, expected in files.items():
        target = build_dir / name
        if not name.startswith("stage/") or not target.is_file() or target.is_symlink() or \
                wl.digest(target) != expected:
            raise ValueError(f"desktop-apps artifact mismatch: {name}")
    for program in programs:
        name = f"stage/bin/{program}"
        if name not in files:
            raise ValueError(f"desktop-apps build lacks {name}")
        data = (build_dir / name).read_bytes()[:9]
        if data[:4] != b"\x7fELF" or data[7] != 3:
            raise ValueError(f"desktop-apps program is not marked Linux: {name}")
    wayland_stage.check_pin(manifest, stage_pin)
    ports.check_inputs(manifest, build_inputs(backend == "native", stage_pin))
    return manifest


# ---- host build ---------------------------------------------------------------

def command_host(args) -> int:
    scanner, sdk, inputs = backend_inputs(args)
    admit_fonts(args.fonts, None)
    out = wl.new_output(args.out)
    sanitize = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-sanitize-recover=undefined"] \
        if args.sanitize else []
    with (out / "build.log").open("w") as log:
        prepared = prepare(args.archives.resolve(), out / "work", log, bool(sdk))
        builder = wl.Builder([args.cc, *sanitize], "ar", out, log, True, host=True)
        generate(scanner, prepared["trees"], out / "generated", builder.run)
        # One driver per language: the C++ objects need the C++ compiler; the
        # links use it too so the sanitizer runtimes resolve.
        original = builder.objects

        def objects(group, sources, flags):
            if any(str(source).endswith(".cc") for source in sources):
                saved = builder.cc
                builder.cc = [args.cxx, *sanitize]
                try:
                    return original(group, sources, flags)
                finally:
                    builder.cc = saved
            return original(group, sources, flags)

        builder.objects = objects
        original_link = builder.link

        def link(name, objs, libraries, extra):
            saved = builder.cc
            builder.cc = [args.cxx, *sanitize]
            try:
                return original_link(name, objs, libraries, extra)
            finally:
                builder.cc = saved

        builder.link = link
        result = build_all(builder, prepared["trees"], out / "generated", [], host=True, sanitize=args.sanitize, sdk=sdk)
        stage_share(out, args.fonts.resolve(), prepared["trees"], args.archives.resolve())
    manifest = {"schema_version": SCHEMA, "name": "desktop-apps-host", "ports": prepared["records"],
                "cc": args.cc, "cxx": args.cxx, "sanitize": bool(args.sanitize), "sources": source_hashes(bool(sdk)),
                "fonts_manifest_sha256": wl.digest(args.fonts.resolve() / "manifest.json"),
                "commands": builder.commands,
                "programs": {name: str(path) for name, path in result["programs"].items()}}
    if sdk:
        manifest.update(inputs)
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    shutil.rmtree(out / "work")
    print(f"[desktop] host build in {out / 'stage/bin'}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    fonts = commands.add_parser("fonts")
    fonts.add_argument("--archives", type=Path, required=True)
    fonts.add_argument("--cc", default="cc")
    fonts.add_argument("--cxx", default="c++")
    fonts.add_argument("--out", type=Path, required=True)
    build = commands.add_parser("build")
    from kernel_sdk import ARCH_TRIPLES
    build.add_argument("--arch", choices=sorted(ARCH_TRIPLES), required=True)
    build.add_argument("--mode", choices=("debug", "release"), required=True)
    wayland_stage.add_options(build, builder=True)
    build.add_argument("--musl-build", type=Path, required=True)
    build.add_argument("--toolchain", type=Path, required=True)
    build.add_argument("--ppc-clang", type=Path)
    build.add_argument("--softfp-build", type=Path)
    build.add_argument("--softfp-manifest-sha256")
    build.add_argument("--archives", type=Path, required=True)
    build.add_argument("--fonts", type=Path, required=True)
    build.add_argument("--fonts-manifest-sha256", required=True)
    build.add_argument("--out", type=Path, required=True)
    host = commands.add_parser("host")
    for command in (build, host):
        command.add_argument("--backend", choices=("wayland", "native"), default="wayland")
        command.add_argument("--scanner", type=Path)
        command.add_argument("--kernel-sdk", type=Path)
    host.add_argument("--archives", type=Path, required=True)
    host.add_argument("--fonts", type=Path, required=True)
    host.add_argument("--cc", default="cc")
    host.add_argument("--cxx", default="c++")
    host.add_argument("--sanitize", action="store_true")
    host.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        return {"fonts": command_fonts, "build": command_build, "host": command_host}[args.command](args)
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        print(f"build_desktop: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
