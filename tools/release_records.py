"""Bind the SDK, source inputs and product images to their release revisions."""
from __future__ import annotations

from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import build_compositor
import build_desktop
import build_net_services
import build_packages
import build_vim
import build_window_compositor
import image_inputs
import wayland_stage
import ports
import package_seed
import ports_set
from build_compositor import digest
from kernel_sdk import validate_sdk
from mkarchive import pack
from release_paths import check_paths
from stage_rootfs import ACCEPTANCE_APPS, VERSION, desktop_service_config, seed_licenses

ROOT = Path(__file__).resolve().parents[1]
ARCHES = {"x86_64": "x86_64", "i386": "i386", "aarch64": "aarch64", "arm32": "arm", "rv64": "riscv64", "rv32": "riscv32",
          "loongarch64": "loongarch64", "mips": "mips", "mips64": "mips64", "ppc": "ppc"}
PORTS = ("musl", "busybox", "vim", "ncurses", "freetype", "harfbuzz", "noto-sans", "noto-sans-mono-cjk", "unihan", "jieba")
WAYLAND_PORTS = ("wayland", "wayland-protocols", "pixman", "libxkbcommon", "xkeyboard-config")
SOFTFP = "gcc-mips64-softfp"
GCC_LICENSE = "GPL-3.0-or-later WITH GCC-exception-3.1"
BUILDERS = {"vim": build_vim.build_inputs, "busybox": lambda: ports.kconfig_inputs(port("busybox")), "desktop-apps": build_desktop.build_inputs,
            "native-desktop-apps": lambda: build_desktop.build_inputs(True),
            "compositor": build_compositor.build_inputs, "window-compositor": build_window_compositor.build_inputs,
            "net-services": build_net_services.build_inputs, "packages": build_packages.build_inputs}
SHARED_INPUTS = {"busybox", "vim", "desktop-apps", "net-services", "packages"}
# An image has one desktop backend, and its compositor names it.
COMPOSITORS = {"compositor": "wayland", "window-compositor": "native"}
EPOCH = 1767225600
PREFIX = f"ObfuscationOS-{VERSION}"


def encoded(value: dict) -> bytes:
    return (json.dumps(value, indent=2, sort_keys=True) + "\n").encode()


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


@contextmanager
def publishing(out: Path, *, replace=False):
    """Publish only a closed, verified file. Concurrent packagers cannot overwrite one another."""
    out.parent.mkdir(parents=True, exist_ok=True)
    if not replace and out.exists():
        raise FileExistsError(out)
    with tempfile.TemporaryDirectory(dir=out.parent, prefix=".release-") as directory:
        temporary = Path(directory) / out.name
        yield temporary
        temporary.chmod(0o644)
        if replace:
            temporary.replace(out)
        else:
            os.link(temporary, out)


def port(name: str) -> dict:
    if name == SOFTFP:
        pin = json.loads((ROOT / "docs/plans/contracts/mips64-softfp.json").read_text())
        return {"name": name, "version": pin["version"], "archive": Path(pin["source_url"]).name,
                "url": pin["source_url"], "sha256": pin["archive_sha256"],
                "license": f"LGPL-2.1-or-later with linked-executable permission and {GCC_LICENSE}"}
    return json.loads((ROOT / "ports" / name / "port.json").read_text())


def backend(inputs) -> str:
    names = set(inputs) - SHARED_INPUTS
    if len(names) != 1 or not names <= set(COMPOSITORS) or not SHARED_INPUTS <= set(inputs):
        raise SystemExit("incomplete product inputs")
    return COMPOSITORS[names.pop()]


def pins(extra=(), backend="wayland", staged=False, external=False) -> dict:
    records = {name: port(name) for name in (*PORTS, *(WAYLAND_PORTS if backend == "wayland" else ()), SOFTFP, *extra)}
    if external:
        # The arm32 TinyCC payload includes the compiler runtime. Keep one source closure across profiles.
        records["libstdcxx"] = port("libstdcxx")
    if staged:
        wayland_stage.check_sources(records)
        for name, fields in wayland_stage.policy()["archives"].items():
            records[name].update(fields)
    return records


def product_seed(root: Path, manifest: dict) -> dict:
    if manifest["key"]["source"] != "public":
        raise SystemExit("product requires public-only package inputs")
    seed = dict(manifest["seed"])
    seed.pop("build_roots")
    files = {name.removeprefix("stage/"): value for name, value in manifest["files"].items()}
    files["var/pkg/serial"] = sha(f"{seed['serial']}\n".encode())
    actual = {"bin/pkg"}
    for directory in ("etc/pkg", "var/pkg"):
        for path in (root / directory).rglob("*"):
            if path.is_symlink() or not path.is_dir():
                actual.add(path.relative_to(root).as_posix())
    labels = "etc/pkg/licenses"
    if (set(files) | {labels} != actual or any((root / name).is_symlink() or not (root / name).is_file() or
                                     digest(root / name) != expected for name, expected in files.items())
            or (root / labels).is_symlink() or not (root / labels).is_file()
            or (root / labels).read_bytes() != seed_licenses(root, seed)
            or not (root / "bin/pkg").stat().st_mode & 0o111
            or any((root / "srv" / name).exists() for name in build_packages.REPOSITORIES)):
        raise SystemExit("product package inventory mismatch")
    return {**seed, "catalogue_sha256": sha(encoded(seed["sources"]["catalogue"]))}


def protocols(pins: dict) -> dict:
    """The wlroots protocol files, which only programs with Wayland's library use."""
    if "wayland" not in pins:
        return {}
    records = json.loads((ROOT / "protocols/pins.json").read_text())
    for name, pin in records.items():
        if digest(ROOT / "protocols" / name) != pin["sha256"]:
            raise SystemExit(f"protocol differs from its pin: {name}")
    return records


def commit(value: str) -> str:
    if not re.fullmatch(r"[0-9a-f]{40}", value):
        raise ValueError("expected a full commit id")
    return value


def revision(repo: Path) -> str:
    if not (repo / ".git").exists():
        return commit((repo / ".head").read_text().strip())
    git = ["git", "--no-optional-locks", "-C", str(repo)]
    head = commit(subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip())
    if subprocess.run([*git, "diff", "--quiet", head, "--"]).returncode:
        raise SystemExit(f"release requires committed sources: {repo}")
    # Include ignored files too. An untracked header can affect a build without a glob.
    roots = ["apps", "compat", "config", "docs", "drivers", "external", "lib", "modules", "ports", "protocols",
             "scripts", "sdk", "tests", "tools", "xmake", "xmake.lua", "LICENSE", "src", "include"]
    extra = subprocess.check_output([*git, "ls-files", "-z", "--others", "--exclude=__pycache__/", "--", *roots])
    if extra:
        name = os.fsdecode(extra).split("\0", 1)[0]
        raise SystemExit(f"untracked release input in {repo}: {name}")
    return head


def sdk_record(args) -> Path:
    manifest = validate_sdk(args.sdk, args.arch, "release")
    path = args.sdk.with_name(args.sdk.name + ".release.json")
    record = {"kernel": revision(args.kernel_repo), "manifest_sha256": digest(args.sdk / "manifest.json")}
    if manifest.get("kernel_commit", record["kernel"]) != record["kernel"]:
        raise SystemExit("SDK kernel revision differs from export checkout")
    with publishing(path, replace=True) as temporary:
        temporary.write_bytes(encoded(record))
    return path


def sdk_identity(sdk: Path, arch: str) -> dict:
    manifest = validate_sdk(sdk, arch, "release")
    identity = digest(sdk / "manifest.json")
    sidecar = sdk.with_name(sdk.name + ".release.json")
    revisions = set()
    if sidecar.is_file():
        export = json.loads(sidecar.read_bytes())
        if export["manifest_sha256"] != identity:
            raise SystemExit("SDK differs from the recorded kernel export")
        revisions.add(commit(export["kernel"]))
    if "kernel_commit" in manifest:
        revisions.add(commit(manifest["kernel_commit"]))
    if sdk.parts[-4:] == ("build", "sdk", arch, "release"):
        snapshot = sdk.parents[3]
        if not (snapshot / ".git").exists() and (snapshot / ".head").is_file():
            revisions.add(revision(snapshot))
    if not revisions:
        raise SystemExit("missing SDK revision, run sdk-record at kernel export")
    if len(revisions) != 1:
        raise SystemExit("conflicting SDK kernel revisions")
    return {"manifest_sha256": identity, "abi": manifest["abi_version"], "kernel": revisions.pop(),
            "arch": manifest["arch"], "mode": manifest["mode"]}


def make_disk(command: list[str]) -> None:
    subprocess.run(command, check=True)


def compiler_runtime(version: str) -> dict:
    if not isinstance(version, str) or not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
        raise SystemExit("missing or invalid GCC toolchain version")
    return {"name": "libgcc", "version": version, "license": GCC_LICENSE,
            "url": f"https://ftp.gnu.org/gnu/gcc/gcc-{version}/gcc-{version}.tar.xz"}


def product(args) -> Path:
    """Only the release build graph supplies these fixed image paths."""
    if args.mode != "release":
        raise SystemExit("rootfs-product requires release mode")
    build, sdk = args.build.resolve(), args.sdk.resolve()
    identity = sdk_identity(sdk, args.arch)
    commits = {"os": revision(ROOT), "kernel": identity["kernel"]}
    epoch = int(os.environ.get("SOURCE_DATE_EPOCH", EPOCH))
    inputs, applications = {}, set()
    root = build / "rootfs-product"
    runtime = None
    paths = {ROOT, build, sdk}
    external = ports_set.select(args)
    if external:
        commits["ports"] = external["commit"]
        paths.add(args.ports_set.resolve())
    stages = image_inputs.selections(args)
    stage_records = {}
    library = None
    if stages or wayland_stage.selected(args):
        musl_pin, tools = image_inputs.admit_sdk(args, sdk, VERSION)
        library = wayland_stage.admit(args)
        if library:
            paths.add(library.root.parent)
        runtime = compiler_runtime(tools["version"])
        paths.update(path.resolve() for path in (args.stage_musl_build, args.stage_app_sdk, args.stage_toolchain))
        for name, (directory, pin) in stages.items():
            admitted = image_inputs.admit_image(name, directory, pin, args.arch, args.mode,
                                                 args.stage_app_sdk_manifest_sha256, musl_pin)
            image_inputs.verify_install(root, admitted)
            paths.add(directory.resolve())
            inputs[name] = pin
            stage_records[name] = {"manifest_sha256": pin, "inputs": admitted["inputs"],
                                   "sources": admitted["sources"], "data_sha256": image_inputs.DATA_PINS[name]}
    for name, expected_hash in args.input:
        directory = Path(name).resolve()
        manifest = directory / "manifest.json"
        payload = manifest.read_bytes()
        if sha(payload) != expected_hash:
            raise SystemExit(f"product input manifest changed after staging: {directory}")
        data = json.loads(payload)
        if data["mode"] != "release" or data["architecture"] != args.arch:
            raise SystemExit(f"wrong product input profile: {directory}")
        if data["name"] in COMPOSITORS and data["kernel_sdk_manifest_sha256"] != identity["manifest_sha256"]:
            raise SystemExit("compositor built against another SDK")
        if stages or library:
            image_inputs.check_peer(data, musl_pin, tools)
        native = data["name"] == "desktop-apps" and data.get("backend") == "native"
        if native and data["kernel_sdk_manifest_sha256"] != identity["manifest_sha256"]:
            raise SystemExit("desktop built against another SDK")
        applications |= {"native" if native else "wayland"} if data["name"] == "desktop-apps" else set()
        builder = BUILDERS["native-desktop-apps" if native else data["name"]]
        if library and data["name"] in ("desktop-apps", "compositor"):
            names = wayland_stage.CLIENT if data["name"] == "desktop-apps" else wayland_stage.SERVER + wayland_stage.CLIENT
            library.check_build(data, names)
            ports.check_inputs(data, builder(stage_pin=library.pin))
        else:
            wayland_stage.check_pin(data, None)
            ports.check_inputs(data, builder())
        if data["name"] == "packages":
            admitted = build_packages.admit(directory, expected_hash, args.arch, args.mode)
            seed = product_seed(root, admitted)
            ports_set.check_seed(external, getattr(args, "ports_set_manifest_sha256", None), seed["sources"]["catalogue"])
            if external:
                image_inputs.check_seed(directory, admitted, image_inputs.APPLETS.read_text().splitlines())
            for roots in admitted["seed"]["build_roots"].values():
                paths.update(map(Path, roots))
        current = compiler_runtime(data["toolchain"]["version"])
        if runtime and runtime != current:
            raise SystemExit("product inputs disagree on the GCC toolchain version")
        runtime = current
        inputs[data["name"]] = expected_hash
        paths.update((directory, Path(data["musl_build"]).resolve()))
        # BusyBox and musl compile in temporary siblings of their output.
        if len(directory.parent.parts) > 2:
            paths.add(directory.parent)
        profile = directory / ("driver/profile.json" if data["name"] == "busybox" else "driver.json")
        for flag in json.loads(profile.read_bytes())["prefix_maps"]:
            paths.add(Path(flag.removeprefix("-ffile-prefix-map=").rsplit("=", 1)[0]))
    disk, kernel = build / "rootfs.product.img", build / "distro/kernel.bin"
    window_system = backend(inputs)
    if len(args.input) + len(stages) != len(inputs):
        raise SystemExit("incomplete product inputs")
    if library and window_system != "wayland":
        raise SystemExit("Wayland stage requires a Wayland product")
    if applications != {window_system}:
        raise SystemExit("the desktop and the compositor are of different backends")
    services = desktop_service_config((ROOT / "config/services-desktop.conf").read_bytes(), True, window_system)
    if (any((root / "bin" / name).exists() for name in ACCEPTANCE_APPS) or
            not (root / "bin/wldesktop").is_file() or os.path.lexists(root / "etc/gui-reports") or
            (root / "etc/services.conf").read_bytes() != services or
            (root / "etc/netd.conf").read_bytes() != (ROOT / "config/netd-product.conf").read_bytes()):
        raise SystemExit("not a product desktop root")
    archive = (build / "boot.product.okar").read_bytes()
    boot = build / "product-boot"
    modules = set((boot / "lib/modules").glob("*.okmod"))
    if (not modules or any(not module.is_file() for module in modules) or
            set(boot.rglob("*")) != {boot / "lib", boot / "lib/modules", *modules} or
            archive != pack(boot) or archive not in kernel.read_bytes()):
        raise SystemExit("kernel does not contain the product boot archive")
    command = [sys.executable, "-B", str(ROOT / "tools/mkext4.py"), "--format", "journalled", "--size", "256M",
               "--root", str(root), "--out", str(disk), "--source-date-epoch", str(epoch),
               "--identity", f"{PREFIX}/{args.arch}/{commits['os']}/{commits['kernel']}"]
    if args.e2fsprogs:
        command += ["--e2fsprogs", str(args.e2fsprogs), "--e2fsprogs-manifest-sha256", args.e2fsprogs_manifest_sha256]
    make_disk(command)
    source_pins = pins(seed["sources"]["ports"], window_system, bool(library), bool(external))
    record = {"profile": "rootfs-product", "version": VERSION, "arch": args.arch, "mode": args.mode,
              "commits": commits, "sdk": identity, "source_date_epoch": epoch, "inputs": inputs, "compiler_runtime": runtime,
              "e2fsprogs_manifest_sha256": args.e2fsprogs_manifest_sha256, "seed": seed,
              "pins": source_pins, "protocols": protocols(source_pins),
              "images": {"kernel.bin": digest(kernel), "disk.img": digest(disk)},
              "local": {"sdk": str(sdk), "paths": sorted(map(str, paths))}}
    if external:
        record.update(ports_set=external, ports_set_sha256=args.ports_set_manifest_sha256)
    if library:
        record["wayland_stage"] = library.record()
    if stages:
        record["image_stages"] = {"sdk_sha256": args.stage_app_sdk_manifest_sha256,
                                  "musl_sha256": musl_pin, "packages": stage_records}
    out = build / "product.json"
    with publishing(out, replace=True) as temporary:
        temporary.write_bytes(encoded(record))
    return out


def check_record(record: dict, expected: str | None) -> None:
    arch = record["arch"]
    if (arch not in ARCHES or (expected and expected != arch) or record["profile"] != "rootfs-product" or
            record["mode"] != "release" or record["version"] != VERSION):
        raise SystemExit("wrong product architecture, profile, version or mode")
    sdk = record["sdk"]
    if (sdk["arch"] != arch or sdk["mode"] != "release" or sdk["kernel"] != record["commits"]["kernel"] or
            not 0 < record["source_date_epoch"] <= 0x7fffffff or
            set(record["images"]) != {"kernel.bin", "disk.img"} or
            any(not re.fullmatch("[a-f0-9]{64}", value) for value in
                [*record["inputs"].values(), *record["images"].values(), sdk["manifest_sha256"]])):
        raise SystemExit("inconsistent product record or SDK")
    seed = record["seed"]
    sources = seed["sources"]
    package_seed.check_fingerprints(seed["fingerprints"])
    if (set(seed) != {"serial", "signer", "index_sha256", "fingerprints", "sources", "catalogue_sha256"}
            or seed["signer"] not in {key[:16] for key in seed["fingerprints"]}
            or not 1 <= seed["serial"] <= 0xffffffff or not re.fullmatch("[a-f0-9]{16}", seed["signer"])
            or not re.fullmatch("[a-f0-9]{64}", seed["index_sha256"])
            or seed.get("catalogue_sha256") != sha(encoded(sources["catalogue"]))
            or sources != package_seed.source_inventory(sources["catalogue"])):
        raise SystemExit("inconsistent package source inventory")
    expected_pins = pins(sources["ports"], backend(record["inputs"]), "wayland_stage" in record, "ports_set" in record)
    if record["pins"] != expected_pins or record["protocols"] != protocols(expected_pins):
        raise SystemExit("product source pins changed")
    if "wayland_stage" in record:
        wayland_stage.check_record(record["wayland_stage"])
        if (backend(record["inputs"]) != "wayland" or
                record.get("image_stages", record["wayland_stage"])["sdk_sha256"] != record["wayland_stage"]["sdk_sha256"]):
            raise SystemExit("inconsistent product Wayland stage")
    if "image_stages" in record:
        stages = record["image_stages"]
        if (set(stages) != {"sdk_sha256", "musl_sha256", "packages"} or not stages["packages"] or
                not all(re.fullmatch("[a-f0-9]{64}", stages[key]) for key in ("sdk_sha256", "musl_sha256"))):
            raise SystemExit("incomplete image stage record")
        for name, package in stages["packages"].items():
            if name not in image_inputs.IMAGES:
                raise SystemExit("unknown product stage")
            names = ("vim", "ncurses") if name == "vim" else ("busybox",)
            sources = {expected_pins[n]["archive"]: expected_pins[n]["sha256"] for n in names}
            if package != {"manifest_sha256": record["inputs"][name], "inputs": image_inputs.inputs(name),
                           "sources": sources, "data_sha256": image_inputs.DATA_PINS[name]}:
                raise SystemExit(f"{name} product stage inputs changed")
    external, pin = record.get("ports_set"), record.get("ports_set_sha256")
    if "ports_set" in record or "ports_set_sha256" in record or "ports" in record["commits"]:
        ports_set.validate(external, pin, arch, record["mode"])
        stages, library = record.get("image_stages", {}), record.get("wayland_stage", {})
        if (record["commits"].get("ports") != external["commit"]
                or stages.get("sdk_sha256") != external["sdk_sha256"]
                or set(stages.get("packages", {})) != set(image_inputs.IMAGES)
                or external["stages"] != {"wayland": library.get("manifest_sha256"),
                                          **{n: record["inputs"][n] for n in image_inputs.IMAGES}}):
            raise SystemExit("inconsistent Ports set and product stages")
    ports_set.check_seed(external, pin, seed["sources"]["catalogue"])
    runtime = record.get("compiler_runtime", {})
    if not isinstance(runtime, dict) or runtime != compiler_runtime(runtime.get("version")):
        raise SystemExit("inconsistent compiler runtime record")


def checked(args) -> tuple[dict, dict, set]:
    record = json.loads(args.record.read_bytes())
    local = record.pop("local")
    check_record(record, args.arch)
    arch, commits = record["arch"], record["commits"]
    if (record["sdk"] != sdk_identity(args.sdk or Path(local["sdk"]), arch) or
            commits["os"] != revision(ROOT) or
            (args.kernel_commit and commits["kernel"] != args.kernel_commit) or
            (args.os_commit and commits["os"] != args.os_commit)):
        raise SystemExit("product SDK or source revision mismatch")
    paths = {*local["paths"], ROOT, args.record.resolve().parent, args.archives.resolve(), args.out.resolve()}
    images = {}
    for name, path in (("kernel.bin", args.kernel or args.record.parent / "distro/kernel.bin"),
                       ("disk.img", args.rootfs or args.record.parent / "rootfs.product.img")):
        data = path.read_bytes()
        if sha(data) != record["images"][name]:
            raise SystemExit(f"{name} does not match the product build")
        check_paths(name, data, paths)
        images[name] = data
    return record, images, paths


