"""Hosted checks using a tools/build_compositor.py host build and an exported SDK."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import kernel_sdk


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--kernel-sdk", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    sdk = args.kernel_sdk.resolve()
    manifest = json.loads((sdk / "manifest.json").read_text())
    sdk_info = kernel_sdk.validate_sdk(sdk, manifest["arch"], manifest["mode"])
    for name in ("input.h", "window.h"):
        assert "include/ok/uapi/" + name in sdk_info["files"]
    host = args.host.resolve()
    build = json.loads((host / "manifest.json").read_text())
    assert build["name"] == "compositor-host"
    flags = [arg for cmd in build["commands"] if str(ROOT / "apps/compositor/seat.c") in cmd
             for arg in cmd if arg.startswith("-I")]
    args.out.mkdir(parents=True, exist_ok=True)
    cc = [build["cc"], "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
          "-DOK_HOSTED_GUI_TEST", *flags, "-I" + str(sdk / "include")]
    if args.sanitize or build["sanitize"]:
        cc += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"]
    common = [HERE / "picture.c", ROOT / "lib/gui/canvas.c"]
    libs = [host / "lib" / name for name in ("libwayland-server.a", "libpixman-1.a")]
    binary = args.out / "picture-test"
    subprocess.run([*cc, *common, HERE / "picture_test.c", "-Wl,--wrap=ioctl", *libs, "-lm", "-o", binary], check=True)
    subprocess.run([binary], check=True)
    shared = [ROOT / "apps/compositor" / name for name in
              ("surface.c", "xdg.c", "seat.c", "text_input.c", "output.c", "data_device.c")]
    protocols = [host / "generated" / (name + "-protocol.c") for name in
                 ("xdg-shell", "xdg-decoration-unstable-v1", "text-input-unstable-v3")]
    sources = [*common, *shared, *protocols, HERE / "server.c", HERE / "surfaces.c", HERE / "input.c", HERE / "clipboard.c", HERE / "session.c"]
    libs.extend(host / "lib" / name for name in ("libwayland-client.a", "libxkbcommon.a"))
    binary = args.out / "bridge-test"
    subprocess.run([*cc, "-DOK_WAYLAND_BRIDGE", "-I" + str(HERE), "-ffunction-sections", *sources,
                    HERE / "bridge_test.c", "-Wl,--gc-sections,--wrap=ioctl,--wrap=wl_os_socket_peercred", *libs, "-lm", "-o", binary], check=True)
    subprocess.run([binary, host / "stage/share/X11/xkb", host / "stage/bin/wlgrow"], check=True, timeout=60)


if __name__ == "__main__":
    main()
