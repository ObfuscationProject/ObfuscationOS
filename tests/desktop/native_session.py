"""One seat with native programs, pinyin and an unmodified Wayland client."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_compositor as wl  # noqa: E402
import build_desktop as desktop  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("desktop", "host", "kernel-sdk"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    native, host, sdk = args.desktop.resolve(), args.host.resolve(), args.kernel_sdk.resolve()
    build = json.loads((native / "manifest.json").read_text())
    comp = json.loads((host / "manifest.json").read_text())
    profile = json.loads((sdk / "manifest.json").read_text())
    wl.bridge_sdk(sdk, profile["arch"], profile["mode"], None)
    if (build["name"] != "desktop-apps-host" or build.get("backend") != "native"
            or build["kernel_sdk_manifest_sha256"] != wl.digest(sdk / "manifest.json")
            or comp["name"] != "compositor-host"):
        raise ValueError("need a native host build with this SDK and a compositor host build")
    flags = [arg for cmd in comp["commands"] if str(ROOT / "apps/compositor/seat.c") in cmd
             for arg in cmd if arg.startswith("-I")]
    cc = [build["cc"], *desktop.APP_CFLAGS, "-g", "-DOK_GUI_NATIVE", "-DOK_GUI_SERVER_FRAME",
          "-DOK_HOSTED_GUI_TEST", "-I" + str(sdk / "include"), "-Ilib/gui", "-Iapps/gui/session"]
    sanitize = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"] if (
        build["sanitize"] or comp["sanitize"]) else []
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as directory:
        work = Path(directory)
        model = work / "layers"
        layers = [ROOT / "lib/gui/native" / (name + ".c")
                  for name in ("window", "shell", "popup", "pictures", "clipboard", "input")]
        gui = [native / "lib" / name for name in ("libokgui.a", "libharfbuzz.a", "libfreetype.a")]
        subprocess.run([*cc, *sanitize, *layers, HERE / "shell_model.c",
                        *gui, "-lm", "-Wl,--wrap=ioctl,--wrap=open,--wrap=poll,--wrap=__poll_chk", "-o", model], cwd=ROOT, check=True)
        subprocess.run([model], check=True, timeout=10)
        entries = {"wlterm": desktop.TERMINAL_MAIN, "wledit": desktop.EDITOR_MAIN, "wlfiles": desktop.FILES_MAIN,
                   "wlshot": desktop.SHOT_MAIN,
                   "wlviewer": desktop.VIEWER_MAIN, "wlmusic": desktop.MUSIC_MAIN,
                   "wldisks": desktop.DISKS_GUI / "main.c",
                   "wllogs": desktop.LOGS_MAIN, "wlsettings": desktop.PREFS_MAIN, "wltasks": desktop.TASKS_MAIN,
                   "wlabout": desktop.ABOUT_MAIN, "wlinstall": desktop.SETUP / "main.c",
                   "wlcalc": desktop.CALC_MAIN, "wlclock": desktop.CLOCK_MAIN, "wlpkg": desktop.PKG_MAIN,
                   "wlgreeter": desktop.GREETER_MAIN, "wldesktop": desktop.SHELL_MAIN[0],
                   "pinyin": desktop.native_ime.ENGINE[0]}
        helpers = {"desktop-settings", "admin", "passwd", "diskctl", "disk-worker", *desktop.AUDIO_PROGRAMS}
        assert set(entries) == set(desktop.NATIVE_PROGRAMS) - helpers
        objects = []
        for name, source in entries.items():
            # Rename only the entry points. Use the same object lists as the individual binaries.
            compile_cmd, = [cmd for cmd in build["commands"] if str(source) in cmd]
            link, = [cmd for cmd in build["commands"] if cmd[-1] == str(native / "stage/bin" / name)]
            output = work / (name + ".o")
            includes = [arg for arg in compile_cmd if arg.startswith("-I")]
            subprocess.run([*cc, *sanitize, *includes, "-Dmain=session_" + name, "-c", source, "-o", output],
                           cwd=ROOT, check=True)
            objects.append(output)
            for arg in link:
                if arg.endswith(".o") and arg != compile_cmd[-1] and arg not in objects:
                    objects.append(arg)

        bridge = [*wl.BRIDGE, *[host / "generated" / (s + "-protocol.c") for s in wl.BRIDGE_PROTOCOLS]]
        libs = [host / "lib" / name for name in ("libwayland-server.a", "libpixman-1.a", "libxkbcommon.a")]
        libs += [native / "lib" / name for name in ("libokgui.a", "libharfbuzz.a", "libfreetype.a")]
        wraps = ("gui_wipe", "open", "ioctl", "read", "__read_chk", "write", "poll", "__poll_chk", "gui_window_run",
                 "gui_open_ui_fonts", "sc_start", "sc_read", "ti_peer", "ti_socket", "accept4", "send",
                 "wl_os_socket_peercred")
        binary = work / "session"
        subprocess.run([*cc, *sanitize, *flags, *wl.BRIDGE_FLAGS, *bridge, HERE / "native_session_bridge.c",
                        HERE / "native_session.c", HERE / "native_ime_socket.c", *objects, *libs,
                        "-Wl,--gc-sections", *["-Wl,--wrap=" + name for name in wraps], "-lm", "-o", binary],
                       cwd=ROOT, check=True)
        share = native / "stage/share"
        (work / "entries").symlink_to(share / "applications")
        (work / "proc").mkdir()
        (work / "files").mkdir()
        (work / "log").write_text("session started\n")
        (work / "document").touch()
        env = dict(os.environ, HOME=directory, XDG_RUNTIME_DIR=directory, OK_DESKTOP="7", OK_SESSION_ID="1",
                   OKGUI_SETTINGS=str(work / "settings"), OKGUI_NAMES=str(share / "okgui/names.tsv"))
        env.pop("OK_GREETER_MODE", None)
        subprocess.run([binary, share / "fonts/okgui", share / "okgui/pinyin.dat", host / "stage/share/X11/xkb",
                        host / "stage/bin/wlgrow"], cwd=work, env=env, check=True, timeout=70)


if __name__ == "__main__":
    main()
