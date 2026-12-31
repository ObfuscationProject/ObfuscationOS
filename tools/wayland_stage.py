"""Target-only inputs from the reviewed Wayland library stage."""
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re

import image_stage
import ports

POLICY = ports.ROOT / "config/wayland-stage.json"
SOURCES = [POLICY, Path(__file__).resolve(), Path(image_stage.__file__).resolve(), ports.ROOT / "tools/image_inputs.py",
           ports.ROOT / "tools/ports_set.py", ports.ROOT / "config/ports-store.json"]
SERVER = ("libwayland-server.a", "libpixman-1.a", "libxkbcommon.a")
CLIENT = ("libwayland-client.a", "libfreetype.a")


def policy():
    return json.loads(POLICY.read_bytes())


def add_options(parser, *, builder=False):
    parser.add_argument("--wayland-stage", type=Path)
    parser.add_argument("--wayland-stage-manifest-sha256")
    if builder:
        import ports_set
        ports_set.add_options(parser)
        parser.add_argument("--stage-app-sdk", type=Path)
        parser.add_argument("--stage-app-sdk-manifest-sha256")


def selected(args):
    directory = getattr(args, "wayland_stage", None)
    pin = getattr(args, "wayland_stage_manifest_sha256", None)
    if directory is None and pin is None:
        return False
    if directory is None or not re.fullmatch("[a-f0-9]{64}", pin or ""):
        raise ValueError("Wayland stage requires a directory and exact manifest SHA-256 together")
    return True


def sources():
    return {item["archive"]: item["sha256"] for item in policy()["archives"].values()}


def check_sources(descriptors):
    for key, record in policy()["archives"].items():
        port = descriptors[key]
        if any(port[field] != value for field, value in record.items()):
            raise ValueError(f"Wayland stage and distribution disagree on {key}")
        for patch in port["build"].get("patches", []):
            if ports.digest(ports.PORTS / key / patch) != policy()["inputs"]["packages/wayland/" + patch]:
                raise ValueError(f"Wayland stage patch mismatch: {key}/{patch}")


def check_pin(manifest, pin):
    if manifest.get("wayland_stage_sha256") != pin or (pin is not None and not re.fullmatch("[a-f0-9]{64}", pin)):
        raise ValueError("Wayland library stage manifest pin mismatch")


def check_record(record):
    if (not isinstance(record, dict) or set(record) != {"manifest_sha256", "sdk_sha256", "policy_sha256", "libraries"}
            or record["policy_sha256"] != ports.digest(POLICY)
            or not isinstance(record["libraries"], dict) or set(record["libraries"]) != set(SERVER + CLIENT)
            or any(not isinstance(pin, str) or not re.fullmatch("[a-f0-9]{64}", pin)
                   for pin in [record["manifest_sha256"], record["sdk_sha256"], *record["libraries"].values()])):
        raise ValueError("invalid Wayland stage record")
    check_sources(ports.load())


@dataclass
class Library:
    root: Path
    pin: str
    manifest: dict

    def record(self):
        return {"manifest_sha256": self.pin, "sdk_sha256": self.manifest["sdk_sha256"],
                "policy_sha256": ports.digest(POLICY), "libraries": self.consumed(SERVER + CLIENT)}

    def read(self, name):
        data = (self.root / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != self.manifest["files"]["stage/" + name]["sha256"]:
            raise ValueError(f"Wayland stage file changed: {name}")
        return data

    def copy(self, name, target):
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(self.read(name))
        target.chmod(0o644)
        if ports.digest(target) != self.manifest["files"]["stage/" + name]["sha256"]:
            raise ValueError(f"Wayland stage copy mismatch: {name}")

    def archives(self, names):
        return {name: self.root / "lib" / name for name in names}

    def consumed(self, names):
        return {name: self.manifest["files"]["stage/lib/" + name]["sha256"] for name in names}

    def check_build(self, data, names):
        check_pin(data, self.pin)
        if (data.get("consumed_libraries") != self.consumed(names)
                or data.get("stage_sdk_sha256") != self.manifest["sdk_sha256"]):
            raise ValueError("Wayland build uses different staged archives or SDK")


def admit(args, *, builder=False, frontend=None, runtime=None):
    if builder:
        import ports_set
        ports_set.select(args, builder=True)
    if not selected(args):
        return None
    if builder:
        from image_inputs import admit_sdk, check_runtime
        from stage_rootfs import VERSION
        if getattr(args, "backend", "wayland") != "wayland":
            raise ValueError("native desktop bootstrap cannot consume a Wayland stage")
        args.stage_toolchain, args.stage_musl_build = args.toolchain, args.musl_build
        _, tools = admit_sdk(args, args.kernel_sdk, VERSION)
        check_runtime(tools, frontend, runtime)
    check_sources(ports.load())
    spec = policy()
    pin = args.wayland_stage_manifest_sha256
    manifest = image_stage.read_stage(
        args.wayland_stage, pin, name="wayland", version=spec["archives"]["wayland"]["version"],
        architecture=args.arch, mode=args.mode, sdk_sha256=args.stage_app_sdk_manifest_sha256,
        sources=sources(), kind="library")
    if manifest["inputs"] != spec["inputs"]:
        raise ValueError("Wayland stage recipe, patches or notice pins differ")
    files = manifest["files"]
    archives = {path for path in files if path.startswith("stage/lib/")}
    names = sorted(path.removeprefix("stage/") for path in files.keys() - archives)
    inventory = hashlib.sha256(("\n".join(names) + "\n").encode()).hexdigest()
    if (archives != {"stage/lib/" + name for name in SERVER + CLIENT} or inventory != spec["inventory_sha256"]):
        raise ValueError("unexpected Wayland library stage inventory")
    notices = dict(spec["xml"])
    for key in spec["archives"].keys() - {"wayland-protocols"}:
        notices[key + "/NOTICES"] = spec["inputs"]["packages/wayland/notices/" + key]
        if ports.digest(ports.PORTS / key / "NOTICES") != notices[key + "/NOTICES"]:
            raise ValueError(f"distribution notice differs from Wayland stage: {key}")
    for name, digest in notices.items():
        if files["stage/share/licenses/" + name]["sha256"] != digest:
            raise ValueError(f"Wayland stage notice mismatch: {name}")
    return Library(args.wayland_stage.resolve() / "stage", pin, manifest)
