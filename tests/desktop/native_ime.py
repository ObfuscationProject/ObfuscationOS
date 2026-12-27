"""Hosted native input method tests, one compiler at a time."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import kernel_sdk  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel-sdk", type=Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--model-sockets", action="store_true", help="Model restricted socket calls in a sandbox")
    args = parser.parse_args()
    sdk = args.kernel_sdk.resolve()
    manifest = kernel_sdk.validate_sdk(sdk, "x86_64", "debug")
    for name in ("window", "input"):
        if f"include/ok/uapi/{name}.h" not in manifest["files"]:
            raise ValueError("missing window service interface " + name)
    flags = ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
             "-Ilib/gui", "-Iapps/gui/ime", "-I" + str(sdk / "include")]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer", "-no-pie"]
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
        field = ["lib/gui/textinput_field.c"]
        run(build("protocol", ["tests/desktop/native_ime_protocol.c", *protocol, *field], "-Wl,--wrap=getsockopt"))

        engine = ["apps/gui/ime/" + name + ".c" for name in ("native", "engine", "dict", "learn")]
        engine += ["lib/gui/keymap.c", "lib/gui/edit.c", *protocol]
        run(build("engine", ["tests/desktop/native_ime_engine.c", *engine]))
        binary = build("pinyin", ["apps/gui/ime/native_main.c", "lib/gui/fileio.c", *engine, *field])
        result = subprocess.run([binary], capture_output=True, env={"HOME": tmp}, timeout=5)
        if result.returncode != 1 or b"unavailable" not in result.stderr:
            raise AssertionError("an engine without a window role must fail closed")

        client = ["lib/gui/textinput_native.c", "lib/gui/textinput_popup.c", "lib/gui/canvas.c"]
        wraps = ["-Wl,--wrap=ti_" + name for name in ("socket", "peer", "now", "exchange")]
        run(build("client", ["tests/desktop/native_ime_client.c", *client, *engine], "-DOK_GUI_NATIVE", "-Wl,--wrap=ioctl", *wraps))


if __name__ == "__main__":
    main()
