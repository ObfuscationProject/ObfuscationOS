"""Admit a signed offline store snapshot and its release source inventory."""
from __future__ import annotations

import json
from pathlib import Path
import re
import shutil

import okpkg
import ports

ROOT = Path(__file__).resolve().parents[1]


def source_inventory(catalogue: dict) -> dict:
    """Resolve build inputs against this OS revision, including static dependencies."""
    names = {"musl"}
    inputs = set()
    if not isinstance(catalogue, dict) or set(catalogue) != {"track", "minimum_abi", "packages"}:
        raise ValueError("bad package catalogue")
    for label in ("track", "minimum_abi"):
        if not re.fullmatch("[A-Za-z0-9._+-]{1,64}", str(catalogue[label])) or not isinstance(catalogue[label], str):
            raise ValueError(f"bad {label}")
    packages = catalogue["packages"]
    if not isinstance(packages, dict) or not packages:
        raise ValueError("missing package sources")
    for filename, item in packages.items():
        if (not isinstance(item, dict) or set(item) != {"sha256", "license", "notice", "recipe", "ports"}
                or not re.fullmatch("[0-9a-f]{64}", item["sha256"])
                or not re.fullmatch("[A-Za-z0-9.+() -]+", item["license"]) or not item["license"].strip()
                or item["license"] in ("review", "NOASSERTION", "NONE")
                or not isinstance(item["ports"], list)):
            raise ValueError(f"bad package source record for {filename}")
        names.update(item["ports"])
        for field in ("recipe", "notice"):
            path = ROOT / item[field]
            if (not path.is_file() or path.is_symlink() or path.resolve() != path
                    or not path.is_relative_to(ROOT) or not path.stat().st_size
                    or path.relative_to(ROOT).parts[0] not in ("LICENSE", "ports", "apps", "tools", "docs", "config")):
                raise ValueError(f"bad package {field} for {filename}")
            inputs.add(path)
    descriptors = ports.load()
    closure = sorted(ports.order(descriptors, sorted(names)))
    for name in closure:
        port = descriptors[name]
        if (not re.fullmatch("[0-9a-f]{64}", port["sha256"]) or not port["archive"] or not port["version"]
                or port["license"] in ("", "review")):
            raise ValueError(f"missing source or license pin for {name}")
        recipe = port["build"]
        if recipe.get("config"):
            inputs.add(ROOT / "ports" / name / recipe["config"])
        if recipe.get("builder"):
            inputs.add(ROOT / recipe["builder"])
    return {"catalogue": catalogue, "ports": closure, "inputs": ports.source_hashes(inputs, closure)}


def inspect(repo: Path, trusted: list[str], arch: str, catalogue: dict) -> dict:
    if repo.is_symlink() or any(p.is_symlink() or not p.is_file() for p in repo.iterdir()):
        raise ValueError("seed requires regular files")
    keys = {okpkg.key_id(bytes.fromhex(key)): bytes.fromhex(key) for key in trusted}
    signer = (repo / "INDEX.sig").read_bytes()[8:24].decode("ascii")
    if signer not in keys:
        raise ValueError("seed not signed by this release track")
    rows = okpkg.verify_repo(repo, keys[signer])
    index = (repo / "INDEX").read_text().splitlines()
    if index[1] != f"arch {arch}" or any(row["layout"] != "store" for row in rows):
        raise ValueError("seed requires store packages for this architecture")
    files = {row["file"] for row in rows}
    if {p.name for p in repo.iterdir()} != files | {"INDEX", "INDEX.sig"}:
        raise ValueError("unexpected seed inventory")
    sources = source_inventory(catalogue)
    packages = catalogue["packages"]
    if set(packages) != files or any(ports.digest(repo / name) != packages[name]["sha256"] for name in files):
        raise ValueError("package source inventory differs from signed seed")
    return {"serial": int(index[2][7:]), "signer": signer, "index_sha256": ports.digest(repo / "INDEX"),
            "sources": sources}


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
