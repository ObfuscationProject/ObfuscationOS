"""Distribution policy for pinned ObfuscationPorts stages."""
import hashlib
import json
from pathlib import Path
import re

import app_sdk
import build_store
import build_vim
import image_stage
import kernel_sdk
import musl_source
import oap
import ports
from build_musl_probe import admit_musl_build
from static_elf import inspect_static_elf

CONFIG = ports.ROOT / "config"
APPLETS = CONFIG / "busybox-applets.txt"
IMAGES = ("busybox", "vim")
CONFIG_PIN = "4c5931b5e2cd786eb59a607ae2719eccbf63f46095eac12e11828ebff0ea89b7"
DATA_PINS = {
    "busybox": "3544bf3e6ceaa792f5811d6963fa5d5c7e0325202f5b6e87486eb6b043cfe195",
    "vim": "0eabdcff4a26a51c21c16978fdbbf1bf9ae499426ad230c3495a9af142fdc282",
}


def store_exports():
    # Include aliases and commands whose package has a different name.
    return set(build_store.RECIPES) | {
        "sqlite3", "luac", "nvim", "https-fetch", "python", "python3", "pace-get", "paced",
        "wayland-bridge", "greet", "greet-extra", "mesa-check", "vim",
    }


def check_seed(build, packages, applets):
    commands = {"busybox", *applets}
    for name in packages.get("seed", {}).get("sources", {}).get("catalogue", {}).get("packages", {}):
        blob = (build / "stage/var/pkg/repo" / name).read_bytes()
        collisions = commands.intersection(path.removeprefix("bin/") for path in oap.parse(blob)["exports"])
        if collisions:
            raise ValueError(f"BusyBox would shadow {name} commands: {sorted(collisions)}")


def add_options(parser):
    for name in IMAGES:
        parser.add_argument(f"--{name}-stage", type=Path)
        parser.add_argument(f"--{name}-stage-manifest-sha256")
    parser.add_argument("--stage-app-sdk", type=Path)
    parser.add_argument("--stage-app-sdk-manifest-sha256")
    parser.add_argument("--stage-musl-build", type=Path)
    parser.add_argument("--stage-toolchain", type=Path)


def selections(args):
    selected = {}
    for name in IMAGES:
        directory = getattr(args, name + "_stage", None)
        pin = getattr(args, name + "_stage_manifest_sha256", None)
        if directory is None and pin is None:
            continue
        if directory is None or not re.fullmatch("[a-f0-9]{64}", pin or ""):
            raise ValueError(f"supply --{name}-stage and its exact manifest SHA-256 together")
        selected[name] = (directory, pin)
    return selected


def admit_sdk(args, kernel, version):
    if not (args.arch and args.mode and kernel and args.stage_app_sdk and args.stage_app_sdk_manifest_sha256
            and args.stage_musl_build and args.stage_toolchain):
        raise ValueError("stages require arch, mode, kernel SDK, stage toolchain, musl build and pinned application SDK")
    arch, mode = args.arch, args.mode
    tools = ports.fallback_toolchain(args.stage_toolchain, arch)
    identity = kernel_sdk.validate_sdk(kernel, arch, mode, Path(tools["compiler"]))
    sdk = app_sdk.admit(args.stage_app_sdk, args.stage_app_sdk_manifest_sha256, arch, mode,
                        app_sdk.INTERFACE, ports.digest(kernel / "manifest.json"), version)
    if (sdk["kernel_sdk"]["abi"] != identity["abi_version"] or
            sdk["kernel_sdk"]["version"] != identity["kernel_version"]):
        raise ValueError("stage application SDK kernel ABI mismatch")
    musl = args.stage_musl_build.resolve()
    libc = admit_musl_build(musl, arch)
    check_sdk(sdk, tools, libc)
    return ports.digest(musl / "manifest.json"), {
        **tools, "kernel_pin": sdk["kernel_sdk"]["sha256"],
        "frontend_pin": (sdk["driver"]["frontend"] or {}).get("sha256"),
        "softfp_pin": sdk["files"].get("sysroot/usr/lib/" + app_sdk.SOFTFP),
    }


def check_peer(data, musl_pin, tools):
    name = data["name"]
    if (data.get("musl_manifest_sha256") != musl_pin
            or data.get("toolchain", {}).get("tool_sha256") != tools["tool_sha256"]
            or (data.get("frontend") or {}).get("sha256") != tools.get("frontend_pin")):
        raise ValueError(f"{name} and stage SDK musl or compiler pins differ")
    if tools.get("softfp_pin"):
        if "compiler_runtime_supplement" in data:
            check_runtime(tools, data.get("frontend"), data["compiler_runtime_supplement"])
        elif "supplements" in data and data["supplements"] != [tools["softfp_pin"]]:
            raise ValueError(f"{name} and stage soft-fp pins differ")
    if "kernel_sdk_manifest_sha256" in data and data["kernel_sdk_manifest_sha256"] != tools["kernel_pin"]:
        raise ValueError(f"{name} and stage kernel SDK pins differ")


def check_runtime(tools, frontend, runtime):
    if ((frontend or {}).get("sha256") != tools.get("frontend_pin")
            or (runtime or {}).get("archive_sha256") != tools.get("softfp_pin")):
        raise ValueError("stage SDK frontend or soft-fp mismatch")


def check_sdk(sdk, tools, libc):
    if (sdk["toolchain"]["sha256"] != tools["tool_sha256"] or sdk["toolchain"]["version"] != tools["version"]
            or any(tools["tool_sha256"][k] != v for k, v in libc["tool_sha256"].items())
            or (sdk["arch"] == "ppc" and sdk["driver"]["frontend"]["sha256"] != libc["probe_compiler"]["sha256"])):
        raise ValueError("stage application SDK toolchain mismatch")
    descriptors = ports.load()
    for component, record in sdk["components"].items():
        if component == "ObfuscationOS":
            continue
        if component == "gcc-soft-fp":
            pin = json.loads((ports.ROOT / "docs/plans/contracts/mips64-softfp.json").read_bytes())["archive_sha256"]
        else:
            pin = descriptors["libstdcxx" if component == "libgcc" else component]["sha256"]
        if pin != record["sha256"]:
            raise ValueError(f"stage application SDK {component} source pin mismatch")
    flags = musl_source.FLAGS[sdk["arch"]] + ["-O2"] + (["-g"] if sdk["mode"] == "debug" else [])
    linker = ["-Wl,--oformat=elf64-bigmips"] if sdk["arch"] == "mips64" else []
    if (libc["mode"] != sdk["mode"] or libc["cflags"] != flags or libc["ldflags"] != linker
            or libc["compiler"] != {"triple": tools["triple"], "version": tools["version"]}
            or not {"gcc", "ar", "as", "ld", "ranlib"} <= libc["tool_sha256"].keys()):
        raise ValueError("stage application SDK musl profile mismatch")
    for name, pin in libc["files"].items():
        if (name.startswith("sysroot/usr/include/") or name == "sysroot/usr/share/licenses/musl/COPYRIGHT"
                or re.fullmatch(r"sysroot/usr/lib/(?:crt[1in]\.o|lib\w+\.a)", name)):
            if sdk["files"].get(name) != pin:
                raise ValueError(f"stage application SDK musl mismatch: {name}")
    for name, source in (("static-exec.ld", ports.LINKER_SCRIPT),
                         ("apps/gui/terminal/wlterm.terminfo", build_store.WLTERM)):
        if sdk["files"].get(name) != ports.digest(source):
            raise ValueError(f"stage application SDK input mismatch: {name}")


def inputs(name):
    result = json.loads((CONFIG / "image-stages.json").read_bytes())[name]
    port = ports.PORTS / name
    local = ["NOTICES"] if name == "busybox" else ["runtime.txt", "vimrc"]
    local.extend(ports.load()[name]["build"]["patches"])
    for path in local:
        result[f"packages/{name}/{path}"] = ports.digest(port / path)
    if name == "busybox":
        result["packages/busybox/applets.txt"] = ports.digest(APPLETS)
    return result


def data_pin(files):
    # Compare the profile-independent payload, including modes, with the reviewed build.
    data = {path: entry for path, entry in files.items()
            if not path.startswith("stage/bin/") and path != "stage/share/busybox/.config"}
    return hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()


def admit_image(name, directory, pin, arch, mode, sdk_pin, musl_pin):
    descriptors = ports.load()
    descriptor = descriptors[name]
    dependencies = ("vim", "ncurses") if name == "vim" else ("busybox",)
    sources = {descriptors[key]["archive"]: descriptors[key]["sha256"] for key in dependencies}
    manifest = image_stage.read_stage(
        directory, pin, name=name, version=descriptor["version"], architecture=arch, mode=mode,
        sdk_sha256=sdk_pin, sources=sources, inspect_elf=inspect_static_elf,
        expected_applets=APPLETS.read_text().splitlines(), store_exports=store_exports())
    if manifest["inputs"] != inputs(name):
        raise ValueError(f"{name} stage recipe or local input pin mismatch")
    files = manifest["files"]
    if name == "vim":
        if set(files) != build_vim.inventory():
            raise ValueError("unexpected Vim stage inventory")
    else:
        config = "stage/share/busybox/.config"
        if config not in files or files[config]["mode"] != 0o644:
            raise ValueError("missing or invalid BusyBox config")
        resolved = (directory / config).read_bytes().decode("ascii")
        requested = ports.config_lines((ports.PORTS / "busybox/busybox.config").read_text())
        flags = descriptor["build"]["clang_cflags"] if arch == "ppc" else []
        requested.append(f'CONFIG_EXTRA_CFLAGS="{" ".join(flags)}"')
        debug = "# CONFIG_DEBUG is not set"
        requested.append("CONFIG_DEBUG=y" if mode == "debug" else debug)
        normalized = resolved.replace(requested[-2] + "\n", 'CONFIG_EXTRA_CFLAGS=""\n')
        normalized = normalized.replace(requested[-1] + "\n", debug + "\n")
        if ports.unmet_config(requested, resolved) or hashlib.sha256(normalized.encode()).hexdigest() != CONFIG_PIN:
            raise ValueError("BusyBox stage configuration mismatch")
    if data_pin(files) != DATA_PINS[name]:
        raise ValueError(f"{name} stage runtime, tests or licences differ from the reviewed inventory")
    return {**manifest, "musl_manifest_sha256": musl_pin,
            "files": {path: item["sha256"] for path, item in files.items()},
            "modes": {path: item["mode"] for path, item in files.items()}}


def verify_install(root, manifest):
    """Bind the product disk to the admitted files, including every relative command link."""
    name = manifest["name"]
    for relative, expected in manifest["files"].items():
        if relative.startswith("stage/share/busybox/"):
            continue
        path = relative.removeprefix("stage/")
        if path.startswith("share/"):
            path = "usr/" + path
        target = root / path
        if (target.resolve() != target or not target.is_file() or ports.digest(target) != expected
                or target.stat().st_mode & 0o7777 != manifest["modes"][relative]):
            raise ValueError(f"installed {name} stage file mismatch: {path}")
    for command in manifest["applets"] if name == "busybox" else build_vim.LINKS:
        link = root / "bin" / command
        if not link.is_symlink() or link.readlink() != Path(name):
            raise ValueError(f"installed {name} link mismatch: {command}")
