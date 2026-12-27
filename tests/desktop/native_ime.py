"""Hosted native input method tests, one compiler at a time."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_compositor  # noqa: E402
import build_desktop  # noqa: E402
import build_native_ime as native  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel-sdk", type=Path, required=True)
    parser.add_argument("--window-include", type=Path, help="Hosted v1 tests only, directory containing ok/uapi/window.h")
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--model-sockets", action="store_true", help="Model restricted socket calls in a sandbox")
    args = parser.parse_args()
    sdk = args.kernel_sdk.resolve()
    native.validate(sdk, "x86_64", "debug")
    for arch, mode in (("i386", "debug"), ("x86_64", "release")):
        try:
            native.validate(sdk, arch, mode)
        except ValueError as error:
            if "mismatch" not in str(error):
                raise
        else:
            raise AssertionError("accepted mismatched SDK")
    assert native.GUI / "textinput.c" in build_desktop.GUI_WAYLAND
    assert not set(native.CLIENT + native.COMMON).intersection(build_desktop.GUI_WAYLAND + build_desktop.GUI)
    assert build_desktop.IME_MAIN == native.IME / "main.c"
    print("SDK mismatch and default Wayland selection passed", flush=True)
    sanitize = []
    flags = ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
             "-Ilib/gui", "-Iapps/gui/ime", "-I" + str(sdk / "include")]
    if args.sanitize:
        sanitize = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
        flags += sanitize + ["-no-pie"]
    if args.model_sockets:
        print("Modeling bind, SO_PEERCRED and send, using socketpair for streams", flush=True)
        flags += ["-DMODEL_SOCKETS", "tests/desktop/native_ime_socket.c", "-Wl,--wrap=send"]
    with tempfile.TemporaryDirectory(prefix="im", dir=os.environ["TMPDIR"]) as tmp:
        def build(name, sources, *options):
            binary = Path(tmp) / name
            subprocess.run([os.environ.get("CC", "cc"), *flags, *sources, *options, "-o", binary],
                           check=True, cwd=ROOT)
            return binary

        def run(binary):
            runtime = Path(tmp) / "r"
            runtime.mkdir(mode=0o700, exist_ok=True)
            runtime.chmod(0o700)
            subprocess.run([binary], env=dict(os.environ, XDG_RUNTIME_DIR=str(runtime)), check=True, timeout=60)

        protocol = ["lib/gui/textinput_protocol.c", "lib/gui/utf8.c"]
        run(build("selection", ["tests/desktop/native_ime_selection.c", "lib/gui/widget.c", "lib/gui/preedit.c",
                                "lib/gui/utf8.c", "lib/gui/edit.c"],
                  "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"))
        for backend in ([], ["-DOK_GUI_NATIVE"]):
            run(build("terminal", ["tests/desktop/native_ime_terminal.c", "apps/gui/terminal/select.c",
                                   "lib/gui/utf8.c", "lib/gui/edit.c", "lib/gui/preedit.c"],
                      "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", *backend))
        field = ["lib/gui/textinput_field.c"]
        run(build("admission", ["tests/desktop/native_ime_admission.c", *field], "-DTI_START_MS=250", "-Wl,--wrap=open,--wrap=ioctl"))
        run(build("protocol", ["tests/desktop/native_ime_protocol.c", *protocol, *field], "-Wl,--wrap=getsockopt"))

        with (Path(tmp) / "build.log").open("w") as log:
            builder = build_compositor.Builder([os.environ.get("CC", "cc")], "ar", Path(tmp), log, True, True)
            builder.common += sanitize
            if sanitize:
                builder.link_common += sanitize + ["-no-pie"]
            try:
                archive, binary = native.components(builder, sdk)
            except subprocess.CalledProcessError:
                print((Path(tmp) / "build.log").read_text()[-4000:], file=sys.stderr)
                raise
        symbols = subprocess.check_output(["nm", "-u", archive, binary], text=True)
        assert "wl_" not in symbols and "zwp_" not in symbols
        result = subprocess.run([binary], capture_output=True, env=dict(os.environ, HOME=tmp, OK_DESKTOP=""), timeout=5)
        if result.returncode != 1 or b"unavailable" not in result.stderr:
            raise AssertionError("an engine without a window role must fail closed")

        include = args.window_include.resolve() if args.window_include else sdk / "include"
        flags[flags.index("-I" + str(sdk / "include"))] = "-I" + str(include)
        flags += ["-DOK_GUI_NATIVE", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"]
        if args.window_include:
            run(build("designation", ["tests/desktop/native_ime_admission.c", *field], "-DTI_START_MS=250", "-Wl,--wrap=open,--wrap=ioctl"))
        else:
            check = build("capability", ["tests/desktop/native_ime_capability.c", *native.CLIENT, *field,
                                         *protocol, "lib/gui/widget.c", "lib/gui/preedit.c", "lib/gui/edit.c"])
            result = subprocess.run([check], check=False)
            if result.returncode == 77:
                print("Direct input only. Supply --window-include for hosted v1 checks.")
                return
            result.check_returncode()
        run(build("manager", ["tests/desktop/native_ime_manager.c", *field], "-DTI_START_MS=800",
                  "-Wl,--wrap=open,--wrap=ioctl,--wrap=setgroups"))
        engine = ["apps/gui/ime/" + name + ".c" for name in ("native", "engine", "dict", "learn")]
        engine += ["lib/gui/keymap.c", "lib/gui/edit.c", *protocol]
        run(build("candidate", ["tests/desktop/native_ime_candidate.c", "lib/gui/textinput_popup.c",
                                "lib/gui/canvas.c", *engine], "-Wl,--wrap=ioctl"))
        flags.append("-DOK_IME_HEADLESS")
        run(build("engine", ["tests/desktop/native_ime_engine.c", *engine]))
        run(build("session", ["tests/desktop/native_ime_session.c", "lib/gui/fileio.c", *engine],
                  "-Wl,--wrap=accept4,--wrap=ti_peer"))
        widgets = ["lib/gui/" + name + ".c" for name in ("widget", "preedit", "secret", "canvas")]
        client = ["tests/desktop/native_ime_client.c", *widgets, *engine, *native.CLIENT]
        wraps = ["-Wl,--wrap=ti_" + name for name in ("socket", "peer", "now")]
        run(build("client", client, *wraps))


if __name__ == "__main__":
    main()
