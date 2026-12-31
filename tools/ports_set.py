"""Distribution admission of an unsigned, pinned ObfuscationPorts release set."""
import hashlib
import io
import json
from pathlib import Path
import re
import tarfile
import tempfile

import build_store
import image_inputs
import oap
import package_seed
import ports
import wayland_stage

STAGES = (*image_inputs.IMAGES, "wayland")
POLICY = ports.ROOT / "config/ports-store.json"
SETS = {"release": tuple(build_store.RECIPES), "release-small": ("tree", "lua", "tcc")}


def add_options(parser, *, required=False):
    parser.add_argument("--ports-set", type=Path, required=required)
    parser.add_argument("--ports-set-manifest-sha256", required=required)


def encoded(value):
    return (json.dumps(value, indent=2, sort_keys=True) + "\n").encode()


def policy():
    return json.loads(POLICY.read_bytes())


def validate(manifest, pin, arch, mode):
    if hashlib.sha256(encoded(manifest)).hexdigest() != pin:
        raise ValueError("Ports set manifest hash mismatch")
    if (not isinstance(manifest, dict) or set(manifest) != {
            "schema_version", "name", "architecture", "mode", "commit", "source_sha256", "sdk_sha256",
            "stages", "packages", "not_offered", "sources"}
            or type(manifest["schema_version"]) is not int or manifest["schema_version"] != 1
            or manifest["name"] not in SETS or manifest["architecture"] != arch or manifest["mode"] != mode
            or arch not in ports.PROFILES or mode not in ("debug", "release")
            or not re.fullmatch("[0-9a-f]{40}", manifest["commit"])):
        raise ValueError("wrong Ports set format, name or profile")
    stages, packages = manifest["stages"], manifest["packages"]
    if not isinstance(stages, dict) or set(stages) != set(STAGES) or not isinstance(packages, dict):
        raise ValueError("incomplete Ports set")
    descriptors = ports.load()
    reviewed = policy()
    names = SETS[manifest["name"]]
    missing = sorted(name for name in names if arch not in build_store.RECIPES[name].offered)
    offered = {oap.package_filename(n, descriptors[n]["version"]): n for n in names if n not in missing}
    if manifest["not_offered"] != missing or packages.keys() != offered.keys():
        raise ValueError(f"wrong Ports store members for {arch}, expected {sorted(offered)}, not offered {missing}")
    for filename, name in offered.items():
        item = packages[filename]
        if (not isinstance(item, dict) or set(item) != {"recipe_sha256", "sha256"}
                or item["recipe_sha256"] != reviewed[name]["recipe_sha256"]):
            raise ValueError(f"unreviewed Ports recipe for {filename}")
    for value in (manifest["source_sha256"], manifest["sdk_sha256"], *stages.values(),
                  *(item["sha256"] for item in packages.values())):
        if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{64}", value):
            raise ValueError("invalid Ports set member digest")
    deps = ports.order(descriptors, [*image_inputs.IMAGES, *offered.values()])
    sources = {descriptors[n]["archive"]: descriptors[n]["sha256"] for n in deps if n != "musl"}
    if manifest["sources"] != sources | wayland_stage.sources():
        raise ValueError("Ports set source pins differ from the distribution")


def inventory(root, names):
    if root.is_symlink() or {p.name for p in root.iterdir()} != set(names):
        raise ValueError(f"unexpected Ports set inventory in {root}")


def regular(path):
    if path.is_symlink() or not path.is_file() or path.stat().st_nlink != 1:
        raise ValueError(f"expected a single regular Ports set file: {path}")


def select(args, *, desktop=True, builder=False):
    root = getattr(args, "ports_set", None)
    pin = getattr(args, "ports_set_manifest_sha256", None)
    if root is None and pin is None:
        return None
    if root is None or not re.fullmatch("[0-9a-f]{64}", pin or ""):
        raise ValueError("supply the Ports set directory and its exact manifest SHA-256 together")
    if image_inputs.selections(args) or wayland_stage.selected(args):
        raise ValueError("choose either a Ports set or individual stages")
    inventory(root, ("manifest.json", "repo", "stages"))
    regular(root / "manifest.json")
    raw = (root / "manifest.json").read_bytes()
    if hashlib.sha256(raw).hexdigest() != pin:
        raise ValueError("Ports set manifest hash mismatch")
    manifest = json.loads(raw)
    validate(manifest, pin, args.arch, args.mode)
    if getattr(args, "stage_app_sdk_manifest_sha256", None) not in (None, manifest["sdk_sha256"]):
        raise ValueError("Ports set application SDK pin mismatch")
    inventory(root / "stages", STAGES)
    for name, digest in manifest["stages"].items():
        directory = root / "stages" / name
        path = directory / "manifest.json"
        regular(path)
        if directory.is_symlink() or ports.digest(path) != digest:
            raise ValueError(f"Ports set stage mismatch: {name}")
    inventory(root / "repo", manifest["packages"])
    for filename, item in manifest["packages"].items():
        path = root / "repo" / filename
        regular(path)
        if ports.digest(path) != item["sha256"]:
            raise ValueError(f"Ports set package mismatch: {filename}")
    args.stage_app_sdk_manifest_sha256 = manifest["sdk_sha256"]
    selected = [] if builder else list(image_inputs.IMAGES)
    if desktop:
        selected.append("wayland")
    for name in selected:
        setattr(args, name + "_stage", root / "stages" / name)
        setattr(args, name + "_stage_manifest_sha256", manifest["stages"][name])
    return manifest


def check_seed(manifest, pin, catalogue):
    packages = catalogue["packages"]
    if manifest is None:
        if any("ports_set_sha256" in item for item in packages.values()):
            raise ValueError("the external seed requires its Ports set")
        return
    if (packages.keys() != manifest["packages"].keys() or any(
            item.get("ports_set_sha256") != pin or item["sha256"] != manifest["packages"][filename]["sha256"]
            for filename, item in packages.items())):
        raise ValueError("signed seed differs from the Ports set")


def seed(args):
    from stage_rootfs import VERSION
    manifest = select(args)
    musl, _ = image_inputs.admit_sdk(args, args.sdk, VERSION)
    wayland_stage.admit(args)
    for name, (directory, pin) in image_inputs.selections(args).items():
        image_inputs.admit_image(name, directory, pin, args.arch, args.mode, manifest["sdk_sha256"], musl)
    producers = {}
    descriptors = ports.load()
    roots = [args.ports_set, args.stage_app_sdk, args.stage_toolchain, args.stage_musl_build, args.out]
    args.out.parent.mkdir(parents=True, exist_ok=True)
    if args.out.exists() or args.out.is_symlink():
        raise ValueError("use a fresh seed output")
    with tempfile.TemporaryDirectory(dir=args.out.parent) as tmp:
        ready = Path(tmp) / "seed"
        repo = ready / "repo"
        repo.mkdir(parents=True)
        for filename, item in manifest["packages"].items():
            blob = (args.ports_set / "repo" / filename).read_bytes()
            if hashlib.sha256(blob).hexdigest() != item["sha256"]:
                raise ValueError(f"Ports package changed: {filename}")
            producer = package_seed.recipe(filename, descriptors, blob, set_pin=args.ports_set_manifest_sha256)
            producers[filename] = {**producer, **oap.producer_record(blob, roots)}
            (repo / filename).write_bytes(blob)
        catalogue = {"track": args.track, "minimum_abi": args.minimum_abi, "packages": producers}
        package_seed.source_inventory(package_seed.public_catalogue(catalogue))
        index = oap.index_text(repo, args.arch, args.serial, producers)
        (repo / "INDEX").write_text(index, encoding="ascii")
        (ready / "catalogue.json").write_bytes(encoded(catalogue))
        ready.rename(args.out)
    for name in manifest["not_offered"]:
        print(f"{name} is not offered on {args.arch}")
    return args.out / "catalogue.json"


def check_export(payload, manifest):
    if hashlib.sha256(payload).hexdigest() != manifest["source_sha256"]:
        raise ValueError("Ports Git export differs from the set")
    required = {**wayland_stage.policy()["inputs"], **image_inputs.inputs("busybox"), **image_inputs.inputs("vim")}
    reviewed = policy()
    for filename, item in manifest["packages"].items():
        name = package_seed.store_name(filename)
        required[f"packages/{name}/recipe.py"] = item["recipe_sha256"]
        required[f"packages/{name}/app.json"] = reviewed[name]["app_sha256"]
    with tarfile.open(fileobj=io.BytesIO(payload)) as tree:
        for name, digest in required.items():
            member = tree.getmember("ObfuscationPorts/" + name)
            if not member.isfile() or hashlib.sha256(tree.extractfile(member).read()).hexdigest() != digest:
                raise ValueError(f"Ports Git export differs from reviewed input: {name}")
