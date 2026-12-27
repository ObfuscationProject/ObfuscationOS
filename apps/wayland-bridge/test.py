"""Hosted checks using a tools/build_compositor.py host build and an exported SDK."""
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
import build_compositor as wl
import okpkg


def package_test(host, out, arch, cc, sources, libs):
    # Compile the actual entry point. This temporary host package is never installed.
    with tempfile.TemporaryDirectory(dir=out) as directory:
        scratch = Path(directory)
        stage = scratch / "stage"
        program = stage / "bin/wayland-bridge"
        program.parent.mkdir(parents=True)
        subprocess.run([*cc, *sources, "-Wl,--gc-sections", *libs, "-lm", "-o", program], check=True)
        assert subprocess.run([program], env={**os.environ, "OK_DESKTOP": "0"}).returncode == 2
        for name in wl.STAGED_XKB:
            relative = Path("share/X11/xkb") / name
            dest = stage / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes((host / "stage" / relative).read_bytes())
        package = okpkg.parse(wl.bridge_package(scratch, arch).read_bytes())
        assert package["exports"] == ["bin/wayland-bridge"] and package["arch"] == arch
        assert sum(e["kind"] == "file" for e in package["entries"]) == 1 + len(wl.STAGED_XKB)
        dest.unlink()
        try:
            wl.bridge_package(scratch, arch)
        except ValueError as exc:
            assert "incomplete" in str(exc)
        else:
            raise AssertionError("packaged an incomplete keymap")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--kernel-sdk", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    sdk = args.kernel_sdk.resolve()
    manifest = json.loads((sdk / "manifest.json").read_text())
    arch, mode = manifest["arch"], manifest["mode"]
    wl.bridge_sdk(sdk, arch, mode, None)
    try:
        wl.bridge_sdk(sdk, "i386" if arch != "i386" else "x86_64", mode, None)
    except ValueError as exc:
        assert "arch mismatch" in str(exc)
    else:
        raise AssertionError("admitted another architecture")
    hashes = wl.bridge_inputs()["sources"]
    assert all(str(p.relative_to(ROOT)) in hashes for p in wl.BRIDGE_HEADERS)
    host = args.host.resolve()
    build = json.loads((host / "manifest.json").read_text())
    assert build["name"] == "compositor-host"
    flags = [arg for cmd in build["commands"] if str(ROOT / "apps/compositor/seat.c") in cmd
             for arg in cmd if arg.startswith("-I")]
    args.out.mkdir(parents=True, exist_ok=True)
    cc = [build["cc"], *wl.APP_CFLAGS, "-g", *flags, "-I" + str(sdk / "include")]
    if args.sanitize or build["sanitize"]:
        cc += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"]
    libs = [host / "lib" / name for name in ("libwayland-server.a", "libpixman-1.a")]
    binary = args.out / "picture-test"
    subprocess.run([*cc, HERE / "picture.c", ROOT / "lib/gui/canvas.c", HERE / "picture_test.c",
                    "-Wl,--wrap=ioctl", *libs, "-lm", "-o", binary], check=True)
    subprocess.run([binary], check=True)
    cc.extend(wl.BRIDGE_FLAGS)
    sources = wl.BRIDGE + [host / "generated" / (name + "-protocol.c") for name in wl.BRIDGE_PROTOCOLS]
    libs.append(host / "lib/libxkbcommon.a")
    package_test(host, args.out, arch, cc, sources, libs)
    binary = args.out / "bridge-test"
    models = [[]]
    if manifest["abi_version"] == 102:
        models.append(["-include", ROOT / "tests/desktop/shell_model.h"])
    for flags in models:
        subprocess.run([*cc, *flags, "-DOK_HOSTED_GUI_TEST", *sources, HERE / "bridge_test.c",
                        ROOT / "tests/desktop/native_ime_socket.c",
                        "-Wl,--gc-sections,--wrap=ioctl,--wrap=wl_os_socket_peercred,--wrap=ti_socket,--wrap=ti_peer,--wrap=send", *libs,
                        host / "lib/libwayland-client.a", "-lm", "-o", binary], check=True)
        subprocess.run([binary, host / "stage/share/X11/xkb", host / "stage/bin/wlgrow"], check=True, timeout=60)



if __name__ == "__main__":
    main()
