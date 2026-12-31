#!/usr/bin/env python3
"""Build the WT3.4 package manager and its gate repositories for one profile;
never execute target code.

  build_packages.py --arch ARCH --mode MODE --musl-build DIR --toolchain DIR
                    [--ppc-clang FILE] [--softfp-build DIR --softfp-manifest-sha256 HEX]
                    [--public-key FILE [--next-public-key FILE] --seed DIR --catalogue FILE
                     | --bridge-build DIR --bridge-manifest-sha256 HEX] --out NEW_DIR

`pkg` (apps/pkg/pkg.c over lib/oap and the HTTP and DNS client) and the
demonstration program `greet` (two versions) are static musl C programs for
the Linux personality (decision 0001), compiled through tools/musl_cc.py like
the network programs. The output holds:

  stage/bin/pkg                     the package manager
  stage/etc/pkg/keys/<id>.pub       the trusted repository key
  stage/srv/repo1                   serial 1: greet 1.0
  stage/srv/repo2                   serial 2: greet 1.0 and 2.0
  stage/srv/badhash                 repo2 with a modified greet 2.0 (index unchanged)
  stage/srv/badsig                  repo2 with a modified index (signature unchanged)
  stage/srv/bridge                  optional signed Wayland bridge fixture
  manifest.json                     inputs, commands, ELF identities, file hashes

Product builds take public keys only. Without --public-key this produces
qualification fixtures with a new disposable signing key, also used by the
recovery fixture. No release signer is an image build input.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import oap  # noqa: E402
import startup_flags  # noqa: E402
import ports  # noqa: E402
import wayland_stage  # noqa: E402
import package_seed  # noqa: E402
from static_elf import inspect_static_elf  # noqa: E402

HEADERS = [ROOT / "apps/net/net.h", ROOT / "tests/packages/oap_cli.c", ROOT / "lib/oap/include/oap/oap.h", ROOT / "lib/netproto/include/netproto/netproto.h"]
PKG = ROOT / "apps/pkg/pkg.c"
GREET = ROOT / "apps/pkg/greet.c"
STORE_PEER = ROOT / "tests/store/peer.c"
GREET_VERSIONS = ("1.0", "2.0")
CFLAGS = ["-std=c11", "-D_GNU_SOURCE", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-stack-protector",
          "-I" + str(ROOT / "lib/oap/include"), "-I" + str(ROOT / "lib/netproto/include")]
REPOSITORIES = ("repo1", "repo2", "badhash", "badsig")
SCHEMA = 1


def digest(path: Path) -> str:
    from musl_source import digest as sha256
    return sha256(path)


def package_tree(tree: Path, program: Path, version: str) -> list[str]:
    """greet's package root; 2.0 adds an exported alias. Returns the exports."""
    (tree / "bin").mkdir(parents=True)
    (tree / "share/greet").mkdir(parents=True)
    for directory in (tree, tree / "bin", tree / "share", tree / "share/greet"):
        directory.chmod(0o755)
    shutil.copyfile(program, tree / "bin/greet")
    (tree / "bin/greet").chmod(0o755)
    (tree / "share/greet/VERSION").write_text(version + "\n")
    (tree / "share/greet/VERSION").chmod(0o644)
    exports = ["bin/greet"]
    if version != GREET_VERSIONS[0]:
        (tree / "bin/greet-extra").symlink_to("greet")
        exports.append("bin/greet-extra")
    return exports


def repositories(stage: Path, packages: dict[str, Path], arch: str, secret: bytes) -> None:
    srv = stage / "srv"
    for name in REPOSITORIES:
        (srv / name).mkdir(parents=True)
    shutil.copyfile(packages["1.0"], srv / "repo1" / packages["1.0"].name)
    oap.write_index(srv / "repo1", arch, 1, secret)
    for version in GREET_VERSIONS:
        for name in ("repo2", "badhash", "badsig"):
            shutil.copyfile(packages[version], srv / name / packages[version].name)
    oap.write_index(srv / "repo2", arch, 2, secret)
    for name in ("badhash", "badsig"):
        for item in ("INDEX", "INDEX.sig"):
            shutil.copyfile(srv / "repo2" / item, srv / name / item)
    # A modified payload byte: the package no longer matches the signed index.
    target = srv / "badhash" / packages["2.0"].name
    data = bytearray(target.read_bytes())
    data[-1] ^= 0x01
    target.write_bytes(bytes(data))
    # A modified index: the signature no longer verifies.
    index = srv / "badsig" / "INDEX"
    index.write_text(index.read_text().replace("serial 2\n", "serial 3\n"))
    for path in srv.rglob("*"):
        path.chmod(0o755 if path.is_dir() else 0o644)
    srv.chmod(0o755)


def bridge_repository(stage: Path, build: Path, pin: str, arch: str, mode: str, secret: bytes, stage_pin=None) -> dict:
    """Sign only the pinned store package for this fixture's profile."""
    import build_compositor as wl
    path = build / "manifest.json"
    record = path.read_bytes()
    if hashlib.sha256(record).hexdigest() != pin:
        raise ValueError("bridge manifest differs from its pin")
    manifest = json.loads(record)
    if (manifest.get("name") != "wayland-bridge" or manifest.get("architecture") != arch
            or manifest.get("mode") != mode or manifest.get("status") != "built-not-executed"):
        raise ValueError("expected a completed bridge build for this profile")
    wayland_stage.check_pin(manifest, stage_pin)
    ports.check_inputs(manifest, wl.bridge_inputs(stage_pin))
    name = oap.package_filename("wayland-bridge", "1.0")
    package = build / name
    blob = package.read_bytes()
    sha256 = hashlib.sha256(blob).hexdigest()
    listed = manifest.get("package")
    if package.is_symlink() or not isinstance(listed, dict) or (listed.get("name"), listed.get("sha256")) != (name, sha256):
        raise ValueError("bridge package differs from its manifest")
    oap.check_producer(name, blob, listed.get("producer"))
    library = listed["producer"].get("wayland_stage")
    if (library or {}).get("manifest_sha256") != stage_pin:
        raise ValueError("bridge producer Wayland stage mismatch")
    if library and (manifest["stage_sdk_sha256"] != library["sdk_sha256"] or
                    manifest["consumed_libraries"] != {n: library["libraries"][n] for n in wayland_stage.SERVER}):
        raise ValueError("bridge archive provenance mismatch")
    info = oap.parse(blob)
    files = {entry["path"]: entry for entry in info["entries"] if entry["kind"] == "file"}
    if (info["name"] != "wayland-bridge" or info["version"] != "1.0" or info["arch"] != arch or info["layout"] != "store"
            or info["exports"] != ["bin/wayland-bridge"] or set(files) != wl.bridge_files(arch)
            or any(entry["kind"] == "symlink" for entry in info["entries"])
            or {f"stage/{key}": entry["sha256"] for key, entry in files.items()} != manifest.get("files")):
        raise ValueError("inconsistent bridge package inventory")
    inspect_static_elf(files["bin/wayland-bridge"]["data"], arch)
    repo = stage / "srv/bridge"
    repo.mkdir()
    (repo / name).write_bytes(blob)
    oap.write_index(repo, arch, 1, secret)
    oap.verify_repo(repo, oap.public_key(secret))
    return {"sha256": sha256, "exports": info["exports"], "manifest_sha256": pin}


def library_sources() -> list[Path]:
    return (ports.tree_files(ROOT / "lib/oap/src", "*.c") + ports.tree_files(ROOT / "lib/netproto/src", "*.c")
            + [ROOT / "apps/net/net.c", ROOT / "apps/net/download.c"])


def build_inputs(library=None) -> dict:
    files = [Path(__file__).resolve(), ROOT / "tools/package_seed.py", ROOT / "tools/release_paths.py",
             ROOT / "tools/static_elf.py", *(library or library_sources()), *HEADERS, *startup_flags.INPUTS, PKG, GREET, STORE_PEER]
    return {**ports.target_inputs(ports.source_hashes(files)), "startup_trace": startup_flags.enabled(), "oap_sha256": digest(ROOT / "tools/oap.py")}


def trust(out: Path, public: Path | None, next_public: Path | None) -> tuple[dict, bytes | None]:
    if not public and next_public:
        raise ValueError("a rotation key requires a primary public key")
    secret = None
    if public:
        keys = [oap.read_public(path) for path in (public, next_public) if path]
        package_seed.product_keys([key.hex() for key in keys])
    else:
        keys = [oap.keygen(out / "key")]
        secret = oap.read_secret(out / "key/signing.key")
    return {"id": oap.key_id(keys[0]), "public": keys[0].hex(), "source": "public" if public else "generated",
            "trusted": [key.hex() for key in keys]}, secret


def stage_keys(out: Path, trusted: list[str]) -> None:
    for value in trusted:
        path = out / "stage/etc/pkg/keys" / f"{oap.key_id(bytes.fromhex(value))}.pub"
        with path.open("x") as file:
            file.write(value + "\n")
        path.chmod(0o644)


def build(args) -> dict:
    from build_musl_probe import admit_musl_build
    from mips64_softfp import admit as admit_softfp
    from musl_source import inspect_elf, ppc_frontend, validate_build_path
    musl = args.musl_build.resolve()
    musl_manifest = admit_musl_build(musl, args.arch)
    if musl_manifest["mode"] != args.mode:
        raise ValueError("musl build mode differs from the requested mode")
    toolchain = ports.fallback_toolchain(args.toolchain, args.arch)
    if musl_manifest["tool_sha256"]["gcc"] != toolchain["tool_sha256"]["gcc"]:
        raise ValueError("compiler differs from the compiler that built the admitted musl sysroot")
    frontend = ppc_frontend(args.arch, args.ppc_clang, required=True)
    if bool(args.softfp_build) != bool(args.softfp_manifest_sha256):
        raise ValueError("soft-fp build and manifest hash must be supplied together")
    supplements, softfp = [], None
    if args.softfp_build:
        archive, runtime = admit_softfp(args.softfp_build, args.softfp_manifest_sha256, args.arch, args.mode,
                                        Path(toolchain["compiler"]))
        supplements = [str(archive)]
        softfp = {"manifest_sha256": args.softfp_manifest_sha256, "archive_sha256": digest(archive),
                  "profile": runtime["profile"]}
    out = args.out.resolve()
    if out.exists() or out.is_symlink():
        raise ValueError(f"output already exists; choose a new --out directory: {out}")
    validate_build_path(out)
    profile = ports.driver_profile(args.arch, musl, musl_manifest, toolchain, frontend, supplements, out)
    if bool(args.public_key) != bool(args.seed) or bool(args.public_key) != bool(args.catalogue):
        raise ValueError("a product build needs --public-key, --seed and --catalogue together")
    stage_pin = getattr(args, "wayland_stage_manifest_sha256", None)
    if stage_pin is not None and not args.bridge_build:
        raise ValueError("a Wayland stage pin requires a bridge fixture")
    if bool(args.bridge_build) != bool(args.bridge_manifest_sha256) or (args.bridge_build and args.public_key):
        raise ValueError("a bridge fixture requires a build and pin without product keys")
    key, secret = trust(out, args.public_key, args.next_public_key)
    if not secret:
        seed = package_seed.stage(args.seed, out / "stage/var/pkg/repo", key["trusted"], args.arch, args.catalogue)
    for directory in ("objects", "programs", "trees", "stage/bin", "stage/etc/pkg/keys"):
        (out / directory).mkdir(parents=True)
    stage_keys(out, key["trusted"])
    (out / "driver.json").write_text(json.dumps(profile, indent=2) + "\n")
    driver = [sys.executable, "-B", str(ROOT / "tools/musl_cc.py"), str(out / "driver.json")]
    debug = ["-g"] if args.mode == "debug" else []
    flags = CFLAGS + debug + startup_flags.compile_flags(args.mode == "release")
    commands: list[list[str]] = []
    library = library_sources()
    manifest = {"schema_version": SCHEMA, "name": "packages", "architecture": args.arch, "mode": args.mode,
                "programs": ["pkg"], "musl_manifest_sha256": digest(musl / "manifest.json"),
                "musl_build": str(musl), "toolchain": toolchain, "frontend": frontend,
                "compiler_runtime_supplement": softfp, "cflags": flags,
                **build_inputs(library),
                "personality": {"elf_osabi": 3, "name": "linux"}, "qualification": "cross-build-only",
                "key": key,
                "repositories": list(REPOSITORIES) if secret else [], "packages": {}, "commands": commands,
                "status": "building", "executed": False, "files": {}, "elf": {}}
    try:
        with (out / "build.log").open("w") as log:
            def run(command: list[str]) -> None:
                commands.append(command)
                log.write(" ".join(command) + "\n")
                log.flush()
                subprocess.run(command, check=True, stdout=log, stderr=subprocess.STDOUT)

            objects = []
            for source in library:
                obj = out / "objects" / (source.relative_to(ROOT).as_posix().replace("/", "_")[:-2] + ".o")
                run([*driver, *flags, "-c", str(source), "-o", str(obj)])
                objects.append(str(obj))
            pkg_obj = out / "objects/apps_pkg_pkg.o"
            run([*driver, *flags, f'-DOAP_ARCH="{args.arch}"', "-c", str(PKG), "-o", str(pkg_obj)])
            run([*driver, *startup_flags.link_flags(args.mode == "release"), *objects, str(pkg_obj), "-o", str(out / "programs/pkg")])
            # The build tree keeps the debug ELF. The recovery image holds two copies of the staged one.
            run([str(Path(toolchain["bindir"]) / f"{toolchain['triple']}-strip"), "-o", str(out / "stage/bin/pkg"),
                 str(out / "programs/pkg")])
            (out / "stage/bin/pkg").chmod(0o755)
            manifest["elf"]["pkg"] = inspect_static_elf((out / "stage/bin/pkg").read_bytes(), args.arch)
            packages: dict[str, Path] = {}
            (out / "packages").mkdir()
            for version in (GREET_VERSIONS if secret else ()):
                program = out / "programs" / f"greet-{version}"
                obj = out / "objects" / f"greet-{version}.o"
                run([*driver, *CFLAGS, *debug, f'-DGREET_VERSION="{version}"', "-c", str(GREET), "-o", str(obj)])
                run([*driver, str(obj), "-o", str(program)])
                manifest["elf"][f"greet-{version}"] = inspect_elf(program, args.arch)
                tree = out / "trees" / f"greet-{version}"
                exports = package_tree(tree, program, version)
                blob = oap.pack("greet", version, args.arch, "store", tree, exports,
                                  f"package gate demonstration program {version}")
                packages[version] = out / "packages" / oap.package_filename("greet", version)
                packages[version].write_bytes(blob)
                manifest["packages"][f"greet-{version}"] = {
                    "sha256": digest(packages[version]), "exports": exports,
                    "producer": package_seed.producer(packages[version], profile, {"musl": musl_manifest["archive_sha256"]})}
            if secret:
                peer = out / "programs/store-peer"
                run([*driver, *CFLAGS, *debug, str(STORE_PEER), "-o", str(peer)])
                manifest["elf"]["store-peer"] = inspect_static_elf(peer.read_bytes(), args.arch)
                manifest["store_peer_sha256"] = digest(peer)
                repositories(out / "stage", packages, args.arch, secret)
                if args.bridge_build:
                    manifest["packages"]["wayland-bridge-1.0"] = bridge_repository(
                        out / "stage", args.bridge_build, args.bridge_manifest_sha256, args.arch, args.mode, secret, stage_pin)
                    manifest["repositories"].append("bridge")
            else:
                manifest["seed"] = seed
            for directory in ("stage/etc", "stage/etc/pkg", "stage/etc/pkg/keys"):
                (out / directory).chmod(0o755)
        for path in sorted((out / "stage").rglob("*")):
            if path.is_file():
                manifest["files"][path.relative_to(out).as_posix()] = digest(path)
        if secret:
            for repo in ("repo1", "repo2"):
                oap.verify_repo(out / "stage/srv" / repo, bytes.fromhex(key["public"]))
        manifest["status"] = "built-not-executed"
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        manifest["status"] = "build-failed"
        manifest["failure"] = str(exc)
        raise
    finally:
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def admit(build_dir: Path, manifest_sha256: str | None, arch: str, mode: str | None = None) -> dict:
    """Recheck a build: manifest pin (when given), profile, status and every staged file."""
    build_dir = build_dir.resolve()
    path = build_dir / "manifest.json"
    if manifest_sha256 is not None and digest(path) != manifest_sha256:
        raise ValueError("packages manifest differs from the pinned SHA-256")
    manifest = json.loads(path.read_text())
    if manifest.get("schema_version") != SCHEMA or manifest.get("name") != "packages":
        raise ValueError("not a packages build manifest")
    if manifest.get("architecture") != arch or (mode is not None and manifest.get("mode") != mode):
        raise ValueError("packages build profile differs from the image profile")
    if manifest.get("status") != "built-not-executed" or manifest.get("personality", {}).get("elf_osabi") != 3:
        raise ValueError("packages build is not a completed Linux-personality build")
    files = manifest.get("files", {})
    ports.check_inventory(build_dir, files)
    if "stage/bin/pkg" not in files:
        raise ValueError("packages stage differs from its manifest inventory")
    for name, expected in files.items():
        target = build_dir / name
        if target.is_symlink() or digest(target) != expected:
            raise ValueError(f"packages artifact mismatch: {name}")
    key = manifest.get("key", {})
    if files.get(f"stage/etc/pkg/keys/{key.get('id')}.pub") is None or \
            oap.key_id(bytes.fromhex(key.get("public", ""))) != key.get("id"):
        raise ValueError("packages build lacks its trusted key")
    trusted = key.get("trusted", [key["public"]])
    if not 1 <= len(trusted) <= 2 or trusted[0] != key["public"]:
        raise ValueError("bad package trust inventory")
    for item in trusted:
        public = bytes.fromhex(item)
        relative = f"stage/etc/pkg/keys/{oap.key_id(public)}.pub"
        if len(public) != 32 or relative not in files or (build_dir / relative).read_bytes() != public.hex().encode() + b"\n":
            raise ValueError("staged public key mismatch")
    if key["source"] == "public":
        seed = manifest.get("seed", {})
        repo = build_dir / "stage/var/pkg/repo"
        if not isinstance(seed.get("build_roots"), dict) or not seed["build_roots"]:
            raise ValueError("missing seed producer build roots")
        catalogue = seed["sources"]["catalogue"]
        packages = {name: {**item, "build_roots": seed["build_roots"].get(name)}
                    for name, item in catalogue["packages"].items()}
        if package_seed.inspect(repo, trusted, arch, {**catalogue, "packages": packages}) != seed:
            raise ValueError("invalid seed inventory")
        required = {"stage/bin/pkg", *[f"stage/etc/pkg/keys/{oap.key_id(bytes.fromhex(item))}.pub" for item in trusted]}
        required.update(p.relative_to(build_dir).as_posix() for p in repo.iterdir())
        if set(files) != required or manifest.get("repositories") or (build_dir / "key").exists():
            raise ValueError("unexpected product package inventory")
    program = build_dir / "stage/bin/pkg"
    if inspect_static_elf(program.read_bytes(), arch) != manifest.get("elf", {}).get("pkg"):
        raise ValueError("pkg ELF description differs from its manifest")
    ports.check_inputs(manifest, build_inputs())
    return manifest


def main() -> int:
    from kernel_sdk import ARCH_TRIPLES
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", choices=sorted(ARCH_TRIPLES), required=True)
    parser.add_argument("--mode", choices=("debug", "release"), required=True)
    parser.add_argument("--musl-build", type=Path, required=True)
    parser.add_argument("--toolchain", type=Path, required=True)
    parser.add_argument("--ppc-clang", type=Path)
    parser.add_argument("--softfp-build", type=Path)
    parser.add_argument("--softfp-manifest-sha256")
    parser.add_argument("--wayland-stage-manifest-sha256")
    parser.add_argument("--bridge-build", type=Path)
    parser.add_argument("--bridge-manifest-sha256")
    parser.add_argument("--seed", type=Path)
    parser.add_argument("--catalogue", type=Path)
    parser.add_argument("--public-key", type=Path)
    parser.add_argument("--next-public-key", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    manifest = build(args)
    print(f"[packages] {args.arch}/{args.mode}: built pkg; key "
          f"{manifest['key']['id']}; manifest {digest(args.out.resolve() / 'manifest.json')}")
    return 0 if manifest["status"] == "built-not-executed" else 1


if __name__ == "__main__":
    raise SystemExit(main())
