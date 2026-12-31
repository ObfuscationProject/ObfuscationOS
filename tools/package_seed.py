"""Admit a signed offline store snapshot and its release source inventory."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import shutil
import xml.etree.ElementTree as ET

import oap
import ports
import wayland_stage

ROOT = Path(__file__).resolve().parents[1]
KEYS = ROOT / "config/package-keys.json"
NOTICES = ("busybox", "musl", "freetype", "harfbuzz", "pixman", "wayland", "libxkbcommon", "xkeyboard-config")
PROTOCOLS = {"wayland": ("protocol/wayland.xml",),
             "wayland-protocols": ("stable/xdg-shell/xdg-shell.xml", "unstable/text-input/text-input-unstable-v3.xml",
                                   "unstable/xdg-decoration/xdg-decoration-unstable-v1.xml")}
PYTHON_NOTICES = {"python/LICENSE": "LICENSE", "python/license.rst": "THIRD-PARTY.rst", "zlib/LICENSE": "ZLIB"}


# Names agree with build_release.licences. PACE includes two vendored libraries and an xxHash notice.
PACE_NOTICES = ("pace/LICENSE", "pace/LICENSE.txt", "pace/LICENSE-CC0", "pace/content_hash.hpp",
                "openssl/LICENSE.txt", "tomlplusplus/LICENSE", "doctest/LICENSE.txt", "zlib/LICENSE",
                "musl/COPYRIGHT", "libstdcxx/COPYING3", "libstdcxx/COPYING.RUNTIME", "cacert/NOTICE")


def check_fingerprints(fingerprints: list[str]) -> None:
    policy = json.loads(KEYS.read_bytes())
    roles = ("primary", "rotation")
    if (not isinstance(policy, dict) or set(policy) != set(roles)
            or any(not isinstance(values, list) or any(not isinstance(v, str) or not re.fullmatch("[0-9a-f]{64}", v)
                                                       for v in values) for values in policy.values())):
        raise ValueError("invalid SHA-256 fingerprint policy in config/package-keys.json")
    if (not isinstance(fingerprints, list) or not 1 <= len(fingerprints) <= 2
            or any(not isinstance(value, str) for value in fingerprints)
            or len({value[:16] for value in fingerprints}) != len(fingerprints)):
        raise ValueError("expected distinct primary and optional rotation key IDs")
    for role, fingerprint in zip(roles, fingerprints):
        if not policy[role]:
            raise ValueError(f"no {role} package key approved: add the reviewed {role} public key SHA-256 "
                             "fingerprint to config/package-keys.json before building a product")
        if fingerprint not in policy[role]:
            raise ValueError(f"unapproved {role} package key in config/package-keys.json")


def product_keys(trusted: list[str]) -> list[str]:
    if not isinstance(trusted, list) or any(not isinstance(key, str) or not re.fullmatch("[0-9a-f]{64}", key)
                                            for key in trusted):
        raise ValueError("invalid package public key")
    fingerprints = [hashlib.sha256(bytes.fromhex(key)).hexdigest() for key in trusted]
    check_fingerprints(fingerprints)
    return fingerprints


def copyright_text(xml: bytes, name: str) -> bytes:
    blocks = ET.fromstring(xml).findall("copyright")
    if not blocks or any(not block.text for block in blocks):
        raise SystemExit(f"missing protocol copyright: {name}")
    return ("\n".join(block.text.strip() for block in blocks) + "\n").encode()


def store_name(filename: str) -> str | None:
    from build_store import RECIPES
    if not filename.endswith(oap.EXTENSION):
        return None
    for name in RECIPES:
        prefix = name + "-"
        if filename.startswith(prefix) and oap.VERSION.fullmatch(filename[len(prefix):].removesuffix(oap.EXTENSION)):
            return name
    return None


def recipe(filename: str, descriptors: dict, blob: bytes | None = None, *, stage=None, set_pin=None) -> dict:
    """Bind each shipped package identity to its builder and static inputs."""
    from build_store import RECIPES
    store = store_name(filename)
    embedded = {}
    if store and filename == oap.package_filename(store, descriptors[store]["version"]):
        builder, license, direct = "build_store", descriptors[store]["license"], [store]
        embedded = {name: name for name in (*RECIPES[store].notices, "musl/COPYRIGHT")}
    elif filename == oap.package_filename("python", descriptors["python"]["version"]):
        builder, license, direct = "build_python", descriptors["python"]["license"], ["python"]
        embedded = {name: "python/" + leaf for name, leaf in PYTHON_NOTICES.items()}
    elif "pace" in descriptors and filename == oap.package_filename("pace", descriptors["pace"]["version"]):
        builder, license, direct = "build_pace", descriptors["pace"]["license"], ["pace"]
        embedded = {name: name for name in PACE_NOTICES}
    elif filename == oap.package_filename("wayland-bridge", "1.0"):
        from build_compositor import PORT_NAMES
        builder, license, direct = "build_compositor", "GPL-3.0-only", list(PORT_NAMES)
    elif filename in (oap.package_filename("greet", "1.0"), oap.package_filename("greet", "2.0")):
        builder, license, direct = "build_packages", "GPL-3.0-only", []
    else:
        raise ValueError(f"no reviewed package recipe for {filename}")
    if stage is not None:
        if builder != "build_compositor":
            raise ValueError("only the bridge can declare Wayland stage inputs")
        wayland_stage.check_record(stage)
    if set_pin is None:
        recipe_path = f"tools/{builder}.py"
        recipe_hash = ports.digest(ROOT / recipe_path)
    else:
        import ports_set
        if builder != "build_store" or not re.fullmatch("[a-f0-9]{64}", set_pin):
            raise ValueError("expected a pinned Ports store recipe")
        reviewed = ports_set.policy()[store]
        recipe_path = f"packages/{store}/recipe.py"
        recipe_hash = reviewed["recipe_sha256"]
        if blob is not None:
            info = oap.parse(blob)
            if (info["layout"] != "store" or info["exports"] != ["bin/" + cmd for cmd in reviewed["exports"]]
                    or oap.package_filename(info["name"], info["version"]) != filename):
                raise ValueError(f"unexpected Ports package identity or exports for {filename}")
    closure = sorted(ports.order(descriptors, ["musl", *direct]))
    notices = {"ObfuscationOS/LICENSE": ports.digest(ROOT / "LICENSE")}
    for name in closure:
        if name in NOTICES:
            notices[f"{name}/NOTICES"] = ports.digest(ROOT / "ports" / name / "NOTICES")
        # Upstream notice hashes come from the builder and are checked against the pinned archives.
        for path in PROTOCOLS.get(name, ()):
            notices[f"{name}/{Path(path).name}.txt"] = None
    if stage:
        notices.update(wayland_stage.policy()["xml"])
        for name in set(direct).intersection(NOTICES):
            if notices[f"{name}/NOTICES"] != wayland_stage.policy()["inputs"][f"packages/wayland/notices/{name}"]:
                raise ValueError(f"changed Wayland stage notice: {name}")
    notices.update(dict.fromkeys(embedded))
    if store:
        for name, source in RECIPES[store].notices.items():
            if isinstance(source, Path):
                notices[name] = ports.digest(source)
    if embedded and blob is not None:
        offered = RECIPES[store].offered if store else oap.ARCHES
        for name, value in embedded_notices(blob, embedded, offered).items():
            if notices[name] is not None and notices[name] != value:
                raise ValueError(f"changed package notice: {name}")
            notices[name] = value
    return {**({"wayland_stage": stage} if stage else {}), **({"ports_set_sha256": set_pin} if set_pin else {}),
            "recipe": recipe_path, "recipe_sha256": recipe_hash, "license": license,
            "ports": {name: descriptors[name]["sha256"] for name in closure}, "notices": notices}


def embedded_notices(blob: bytes, paths: dict, offered=oap.ARCHES) -> dict:
    info = oap.parse(blob)
    if info["arch"] not in offered:
        raise ValueError(f"{info['name']} is not offered on {info['arch']}")
    entries = {e["path"]: e["data"] for e in info["entries"] if e["kind"] == "file"}
    result = {}
    for name, leaf in paths.items():
        data = entries.get("share/licenses/" + leaf, b"")
        if not data.strip():
            raise ValueError(f"missing package notice: {leaf}")
        result[name] = hashlib.sha256(data).hexdigest()
    return result


def check_embedded_recipe(filename: str, blob: bytes, record: dict) -> None:
    if "wayland_stage" in record:
        expected = recipe(filename, ports.load(), blob, stage=record["wayland_stage"])
        if record != {**expected, "sha256": record["sha256"], "build_roots": record["build_roots"]}:
            raise ValueError("bridge producer differs from the reviewed stage recipe")
    if store_name(filename) or (filename.startswith(("python-", "pace-")) and "recipe" in record):
        expected = recipe(filename, ports.load(), blob, set_pin=record.get("ports_set_sha256"))
        if record != {**expected, "sha256": record["sha256"], "build_roots": record["build_roots"]}:
            raise ValueError(f"producer differs from package recipe for {filename}")


def profile_roots(profile: dict) -> list:
    roots = [flag.removeprefix("-ffile-prefix-map=").rsplit("=", 1)[0] for flag in profile["prefix_maps"]]
    roots.extend(Path(path).parent for path in profile.get("supplements", []))
    return roots


def producer(package: Path, profile: dict, archives: dict, *extra: Path, trees=None, library=None) -> dict:
    roots = profile_roots(profile)
    blob = package.read_bytes()
    item = recipe(package.name, ports.load(), blob, stage=library.record() if library else None)
    if item["ports"] != archives:
        raise ValueError(f"builder archives differ from recipe for {package.name}")
    for name in archives:
        for path in PROTOCOLS.get(name, ()):
            if library:
                key = f"{name}/{Path(path).name}.txt"
                if library.manifest["files"]["stage/share/licenses/" + key]["sha256"] != item["notices"][key]:
                    raise ValueError(f"unexpected staged XML copyright: {key}")
                continue
            if not trees or name not in trees:
                raise ValueError(f"missing protocol sources for {name}")
            text = copyright_text((trees[name] / path).read_bytes(), path)
            item["notices"][f"{name}/{Path(path).name}.txt"] = hashlib.sha256(text).hexdigest()
    return {**oap.producer_record(blob, [*roots, *extra]), **item}


def source_inventory(catalogue: dict) -> dict:
    """Reconstruct the public inputs without the producer's local paths."""
    if not isinstance(catalogue, dict) or set(catalogue) != {"track", "minimum_abi", "packages"}:
        raise ValueError("bad package catalogue")
    for label in ("track", "minimum_abi"):
        if not isinstance(catalogue[label], str) or not re.fullmatch("[A-Za-z0-9._+-]{1,64}", catalogue[label]):
            raise ValueError(f"bad {label}")
    packages = catalogue["packages"]
    if not isinstance(packages, dict) or not packages:
        raise ValueError("missing package sources")
    descriptors = ports.load()
    names, inputs, local = set(), set(), set()
    for filename, item in packages.items():
        if not isinstance(item, dict) or not isinstance(item.get("notices"), dict):
            raise ValueError(f"missing package producer notices for {filename}")
        expected = recipe(filename, descriptors, stage=item.get("wayland_stage"), set_pin=item.get("ports_set_sha256"))
        if "wayland_stage" in expected:
            inputs.update(wayland_stage.SOURCES)
        for name, digest in expected["notices"].items():
            if digest is None:
                value = item["notices"].get(name)
                if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{64}", value):
                    raise ValueError(f"missing package notice {name}")
                expected["notices"][name] = value
        digest = item.get("sha256")
        if not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest) or item != {**expected, "sha256": digest}:
            raise ValueError(f"package source inventory differs from builder for {filename}")
        names.update(item["ports"])
        if "ports_set_sha256" in item:
            import ports_set
            inputs.update((ports_set.POLICY, Path(ports_set.__file__)))
            continue
        local.update(item["ports"])
        inputs.add(ROOT / item["recipe"])
        store = store_name(filename)
        if store:
            from build_store import RECIPES
            inputs.update((ROOT / "tools/build_python.py", *RECIPES[store].inputs))
            inputs.update(path for path in RECIPES[store].notices.values() if isinstance(path, Path))
    if "pace" in names:
        from build_pace import recipe_files
        inputs.update(recipe_files())
    for name in names:
        port = descriptors[name]
        if (not re.fullmatch("[0-9a-f]{64}", port["sha256"]) or not port["archive"] or not port["version"]
                or port["license"] in ("", "review")):
            raise ValueError(f"missing source or license pin for {name}")
        if name not in local:
            # The OS descriptor supplies review policy. Recipe files live in the pinned Git export.
            inputs.add(ROOT / "ports" / name / "port.json")
            continue
        build = port["build"]
        if build.get("config"):
            inputs.add(ROOT / "ports" / name / build["config"])
        if build.get("builder"):
            inputs.add(ROOT / build["builder"])
    return {"catalogue": catalogue, "ports": sorted(names), "inputs": ports.source_hashes(inputs, local)}


def public_catalogue(catalogue: dict) -> dict:
    public = {name: {k: v for k, v in item.items() if k != "build_roots"}
              for name, item in catalogue["packages"].items()}
    return {**catalogue, "packages": public}


def inspect(repo: Path, trusted: list[str], arch: str, catalogue: dict) -> dict:
    fingerprints = product_keys(trusted)
    if repo.is_symlink() or any(p.is_symlink() or not p.is_file() for p in repo.iterdir()):
        raise ValueError("seed requires regular files")
    keys = {oap.key_id(bytes.fromhex(key)): bytes.fromhex(key) for key in trusted}
    signer = (repo / "INDEX.sig").read_bytes()[8:24].decode("ascii")
    if signer not in keys:
        raise ValueError("seed not signed by this release track")
    packages = catalogue.get("packages") if isinstance(catalogue, dict) else None
    if not isinstance(packages, dict) or not packages:
        raise ValueError("missing package producers")
    rows = oap.verify_repo(repo, keys[signer], packages)
    index = (repo / "INDEX").read_text().splitlines()
    if index[1] != f"arch {arch}" or any(row["layout"] != "store" for row in rows):
        raise ValueError("seed requires store packages for this architecture")
    files = {row["file"] for row in rows}
    if {p.name for p in repo.iterdir()} != files | {"INDEX", "INDEX.sig"}:
        raise ValueError("unexpected seed inventory")
    sources = source_inventory(public_catalogue(catalogue))
    return {"serial": int(index[2][7:]), "signer": signer, "index_sha256": ports.digest(repo / "INDEX"),
            "fingerprints": fingerprints, "sources": sources,
            "build_roots": {name: item["build_roots"] for name, item in packages.items()}}


def stage(repo: Path, destination: Path, trusted: list[str], arch: str, catalogue: Path) -> dict:
    records = json.loads(catalogue.read_bytes())
    seed = inspect(repo, trusted, arch, records)
    destination.mkdir(parents=True)
    for name in ("INDEX", "INDEX.sig", *records["packages"]):
        shutil.copyfile(repo / name, destination / name)
        (destination / name).chmod(0o644)
    if inspect(destination, trusted, arch, records) != seed:
        raise ValueError("seed changed while staging")
    return seed
