"""Build and stage a public-only package input with disposable test credentials."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from test_package_manager import ARCH, GREET, build_repo, minimal_exec
import build_packages
import build_compositor as wl
from musl_source import inspect_elf
import okpkg
import package_seed
import ports
import stage_rootfs


# In two pieces: the source archive of a release is searched for this very path.
BUILD_ROOT = "/opt/ci/" + "repo-build-17"
PROFILE = {"prefix_maps": [f"-ffile-prefix-map={BUILD_ROOT}=/usr/src/build"]}


def producer(path, *names):
    descriptors = ports.load()
    archives = {name: descriptors[name]["sha256"] for name in ("musl", *names)}
    return package_seed.producer(path, PROFILE, archives)


def approved_keys(test, base, primary=bytes(range(32))):
    policy = base / "keys.json"
    policy.write_text(json.dumps({role: [hashlib.sha256(okpkg.public_key(secret)).hexdigest()]
                                  for role, secret in (("primary", primary), ("rotation", bytes(32)))}))
    mock = patch.object(package_seed, "KEYS", policy)
    mock.start()
    test.addCleanup(mock.stop)
    return policy


def make_seed(base, arch=ARCH):
    secret = bytes(range(32))
    public = base / "key.pub"
    public.write_text(okpkg.public_text(okpkg.public_key(secret)))
    rotation = base / "next.pub"
    rotation.write_text(okpkg.public_text(okpkg.public_key(bytes(32))))
    repo = build_repo(base / "seed", secret, 7, GREET, arch=arch)
    catalogue = base / "catalogue.json"
    catalogue.write_text(json.dumps({"track": "test", "minimum_abi": "test-1", "packages": {
        path.name: producer(path) for path in repo.glob("*.okpkg")}}))
    return public, rotation, repo, catalogue


def bridge_producer(base, package):
    descriptors = ports.load()
    pins = {name: descriptors[name]["sha256"] for name in ("musl", *wl.PORT_NAMES)}
    trees = {}
    for name, paths in package_seed.PROTOCOLS.items():
        trees[name] = base / name
        for path in paths:
            source = trees[name] / path
            source.parent.mkdir(parents=True, exist_ok=True)
            source.write_text("<protocol><copyright>notice</copyright></protocol>")
    return package_seed.producer(package, PROFILE, pins, trees=trees)


def product_input(base, arch=ARCH):
    public, rotation, repo, catalogue = make_seed(base, arch)
    build = base / "packages"
    (build / "stage/etc/pkg/keys").mkdir(parents=True)
    (build / "stage/bin").mkdir()
    (build / "stage/bin/pkg").write_bytes(minimal_exec(arch=arch))
    key, _ = build_packages.trust(build, public, rotation)
    build_packages.stage_keys(build, key["trusted"])
    seed = package_seed.stage(repo, build / "stage/var/pkg/repo", key["trusted"], arch, catalogue)
    files = {p.relative_to(build).as_posix(): ports.digest(p) for p in (build / "stage").rglob("*") if p.is_file()}
    return {"schema_version": 1, "name": "packages", "architecture": arch, "mode": "release",
            "key": key, "files": files, "seed": seed, "repositories": [], "status": "built-not-executed",
            "elf": {"pkg": inspect_elf(build / "stage/bin/pkg", arch)},
            "personality": {"elf_osabi": 3}, **build_packages.build_inputs()}


class PackageSeed(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.base = Path(directory.name)
        self.policy = approved_keys(self, self.base)

    def test_host_key_files_and_private_pack_record(self):
        def run(*args, expected=0):
            result = subprocess.run([sys.executable, "-B", okpkg.__file__, *args], capture_output=True)
            self.assertEqual(result.returncode, expected, result.stderr)
            return result

        key, repo = self.base / "key", self.base / "repo"
        tree, record, catalogue = self.base / "tree", self.base / "record", self.base / "catalogue"
        tree.mkdir()
        repo.mkdir()
        (tree / "file").write_bytes(b"payload")
        run("keygen", "--out", key)
        public = key / "signing.pub"
        self.assertRegex(public.read_bytes(), rb"^okpkg-ed25519-public [a-f0-9]{64}\n$")
        run("pack", "--name", "item", "--version", "1", "--arch", ARCH, "--layout", "store",
            "--root", tree, "--out", repo / "item-1.okpkg", "--record", record, "--build-root", "/opt/producer")
        producer = json.loads(record.read_bytes())
        self.assertIn("/opt/producer", producer["build_roots"])
        catalogue.write_text(json.dumps({"packages": {"item-1.okpkg": producer}}))
        run("index", "--repo", repo, "--arch", ARCH, "--serial", "1")
        run("sign", "--repo", repo, "--key", key / "signing.key", "--catalogue", catalogue)
        run("verify", "--repo", repo, "--pub", public)
        raw = self.base / "guest.pub"
        raw.write_text(okpkg.read_public(public).hex() + "\n")
        for path in (key / "signing.key", raw):
            self.assertIn(b"public key", run("verify", "--repo", repo, "--pub", path, expected=1).stderr)
        for path in repo.iterdir():
            self.assertNotIn(b"/opt/producer", path.read_bytes())

    def test_public_files_and_key_roles(self):
        public, rotation, repo, catalogue = make_seed(self.base)
        out = self.base / "out"
        generated = okpkg.keygen(self.base / "fixture")
        fixture = self.base / "fixture/signing.pub"
        secret = fixture.with_suffix(".key")
        self.assertEqual(okpkg.read_public(fixture), generated)
        with self.assertRaisesRegex(ValueError, "public key"):
            okpkg.read_public(secret)
        args = SimpleNamespace(out=out, arch=ARCH, mode="release", seed=repo, catalogue=catalogue,
                               musl_build=self.base, toolchain=self.base, ppc_clang=None,
                               softfp_build=None, softfp_manifest_sha256=None, bridge_build=None,
                               bridge_manifest_sha256=None)
        tools = {"mode": "release", "tool_sha256": {"gcc": "compiler"}}
        with patch("build_musl_probe.admit_musl_build", return_value=tools), \
                patch.object(ports, "fallback_toolchain", return_value=tools), \
                patch.object(ports, "driver_profile", return_value=PROFILE):
            for pair in ((secret, rotation), (public, secret), (rotation, public),
                         (fixture, rotation), (public, fixture), (public, public)):
                args.public_key, args.next_public_key = pair
                with self.subTest(pair=pair), self.assertRaises(ValueError):
                    build_packages.build(args)
                self.assertFalse(out.exists())
            args.public_key, args.next_public_key = public, rotation
            okpkg.write_index(repo, ARCH, 8, bytes([5]) * 32)
            with self.assertRaisesRegex(ValueError, "not signed"):
                build_packages.build(args)
            self.assertFalse(out.exists())
        self.policy.write_text('{"primary": [], "rotation": []}')
        with self.assertRaisesRegex(ValueError, "add .*fingerprint to config/package-keys.json"):
            build_packages.trust(out, public, rotation)
        with self.assertRaisesRegex(ValueError, "no primary"):
            package_seed.stage(repo, out, [okpkg.read_public(public).hex()], ARCH, catalogue)
        self.assertFalse(out.exists())
        key, disposable = build_packages.trust(out, None, None)
        self.assertEqual(key["source"], "generated")
        self.assertIsNotNone(disposable)
        with self.assertRaisesRegex(SystemExit, "public-only"):
            stage_rootfs.stage_packages(out, out, {"key": key}, fixtures=False)

    def test_rotation_can_sign_and_guest_keys_remain_hex(self):
        public, rotation, repo, catalogue = make_seed(self.base)
        key, _ = build_packages.trust(self.base, public, rotation)
        okpkg.write_index(repo, ARCH, 8, bytes(32))
        seed = package_seed.stage(repo, self.base / "staged", key["trusted"], ARCH, catalogue)
        self.assertEqual(seed["signer"], okpkg.key_id(okpkg.read_public(rotation)))
        directory = self.base / "stage/etc/pkg/keys"
        directory.mkdir(parents=True)
        build_packages.stage_keys(self.base, key["trusted"])
        for path in (public, rotation):
            value = okpkg.read_public(path)
            self.assertEqual((directory / f"{okpkg.key_id(value)}.pub").read_bytes(), value.hex().encode() + b"\n")

    def test_key_policy_rechecked_on_admission(self):
        manifest = product_input(self.base)
        build = self.base / "packages"
        path = build / "manifest.json"
        path.write_text(json.dumps(manifest))
        policy = json.loads(self.policy.read_bytes())
        for role in policy:
            self.policy.write_text(json.dumps({**policy, role: ["a" * 64]}))
            with self.subTest(role=role), self.assertRaisesRegex(ValueError, "unapproved " + role):
                build_packages.admit(build, ports.digest(path), ARCH, "release")

    def test_producer_roots_at_signing_and_admission(self):
        secret = bytes(range(32))
        key = self.base / "signing.key"
        key.write_text(secret.hex())
        public = [okpkg.public_key(secret).hex()]
        repo = build_repo(self.base / "repo", secret, 7, {"1.0": {
            "files": {"share/source": f"data\0{BUILD_ROOT}/hello.c\0".encode()}}})
        package = repo / "greet-1.0.okpkg"
        item = producer(package)
        catalogue = self.base / "catalogue.json"
        sig = repo / "INDEX.sig"
        retained = sig.read_bytes()
        for roots in (item["build_roots"], [], ["relative"]):
            records = {"track": "test", "minimum_abi": "1",
                       "packages": {package.name: {**item, "build_roots": roots}}}
            catalogue.write_text(json.dumps(records))
            sig.unlink()
            with self.assertRaisesRegex(ValueError, "build directory|build roots"):
                okpkg.sign_index(repo, key, catalogue)
            self.assertFalse(sig.exists())
            sig.write_bytes(retained)
            with self.assertRaisesRegex(ValueError, "build directory|build roots"):
                package_seed.inspect(repo, public, ARCH, records)

    def test_python_recipe_requires_all_sources_and_notices(self):
        version = ports.load()["python"]["version"]
        secret = bytes(range(32))
        public = [okpkg.public_key(secret).hex()]
        files = {"share/licenses/python/" + name: "notice " + name for name in package_seed.PYTHON_NOTICES.values()}
        repo = build_repo(self.base / "repo", secret, 7, {version: {"files": files}}, "python")
        package = repo / okpkg.package_filename("python", version)
        with self.assertRaisesRegex(ValueError, "builder archives"):
            producer(package, "python")
        item = producer(package, "python", "zlib")
        records = {"track": "test", "minimum_abi": "1", "packages": {package.name: item}}
        seed = package_seed.inspect(repo, public, ARCH, records)
        self.assertEqual(seed["sources"]["ports"], ["musl", "python", "zlib"])
        self.assertNotIn("build_roots", json.dumps(seed["sources"]))
        for field, value in (("ports", []), ("ports", {"musl": item["ports"]["musl"]}),
                             ("notices", {"LICENSE": ports.digest(package_seed.ROOT / "LICENSE")}),
                             ("notices", {**item["notices"], "zlib/LICENSE": "a" * 64}),
                             ("recipe", "tools/build_packages.py"), ("recipe_sha256", "0" * 64)):
            with self.subTest(field=field), patch.dict(item, {field: value}), self.assertRaises(ValueError):
                package_seed.inspect(repo, public, ARCH, records)
        for field in ("ports", "notices", "build_roots"):
            with self.subTest(field=field), patch.dict(item), self.assertRaises(ValueError):
                del item[field]
                package_seed.inspect(repo, public, ARCH, records)

    def test_neovim_recipe_and_embedded_notices(self):
        import build_neovim

        descriptors = ports.load()
        names = ports.order(descriptors, ["neovim"])
        version = descriptors["neovim"]["version"]
        secret = bytes(range(32))
        public = [okpkg.public_key(secret).hex()]
        files = {"share/licenses/" + name: "notice " + name
                 for name in (*build_neovim.NOTICES, "musl/COPYRIGHT")}
        repo = build_repo(self.base / "repo", secret, 7, {version: {"files": files}}, "neovim")
        package = repo / okpkg.package_filename("neovim", version)
        with self.assertRaisesRegex(ValueError, "builder archives"):
            producer(package, *(name for name in names if name != "lua51"))
        item = producer(package, *names)
        records = {"track": "test", "minimum_abi": "1", "packages": {package.name: item}}
        sources = package_seed.inspect(repo, public, ARCH, records)["sources"]
        self.assertEqual(sources["ports"], sorted(names))
        for path in (*build_neovim.INPUTS, *build_neovim.PORT.glob("patches/*.patch")):
            self.assertIn(path.relative_to(package_seed.ROOT).as_posix(), sources["inputs"])
        with patch.dict(item["notices"], {"neovim/xdiff": "0" * 64}), self.assertRaisesRegex(
                ValueError, "producer differs from package recipe"):
            package_seed.inspect(repo, public, ARCH, records)
        with patch.dict(item["notices"]), self.assertRaisesRegex(ValueError, "producer differs from package recipe"):
            del item["notices"]["tree-sitter-lua/LICENSE"]
            package_seed.inspect(repo, public, ARCH, records)

    def test_bridge_recipe_tracks_the_builder(self):
        package = self.base / "wayland-bridge-1.0.okpkg"
        package.write_bytes(b"bridge")
        item = bridge_producer(self.base, package)
        item.pop("build_roots")
        records = {"track": "test", "minimum_abi": "1", "packages": {package.name: item}}
        self.assertEqual(package_seed.source_inventory(records)["ports"], sorted(("musl", *wl.PORT_NAMES)))
        self.assertIn("wayland/NOTICES", item["notices"])
        del item["notices"]["wayland-protocols/xdg-shell.xml.txt"]
        with self.assertRaisesRegex(ValueError, "missing package notice"):
            package_seed.source_inventory(records)

    def test_bridge_fixture(self):
        from test_package_manager import make_tree
        secret = bytes(range(32))
        for arch in okpkg.ARCHES:
            with self.subTest(arch=arch), tempfile.TemporaryDirectory() as work:
                base = Path(work)
                build = base / "bridge"
                stage = base / "stage"
                (stage / "srv").mkdir(parents=True)
                files = {name: b"fixture" for name in wl.bridge_files(arch)}
                files["bin/wayland-bridge"] = minimal_exec(arch=arch)
                tree = make_tree(build / "stage", files)
                package = wl.bridge_package(build, arch)
                manifest = {"name": "wayland-bridge", "architecture": arch, "mode": "debug",
                            "status": "built-not-executed", **wl.bridge_inputs(),
                            "files": {"stage/" + name: ports.digest(tree / name) for name in files},
                            "package": {"name": package.name, "sha256": ports.digest(package),
                                        "producer": bridge_producer(base, package)}}
                path = build / "manifest.json"
                path.write_text(json.dumps(manifest))
                pin = ports.digest(path)
                for wrong_pin, mode in ((pin, "release"), ("0" * 64, "debug")):
                    with self.assertRaises(ValueError):
                        build_packages.bridge_repository(stage, build, wrong_pin, arch, mode, secret)
                result = build_packages.bridge_repository(stage, build, pin, arch, "debug", secret)
                repo = stage / "srv/bridge"
                self.assertEqual(result["sha256"], ports.digest(repo / package.name))
                self.assertEqual(result["exports"], ["bin/wayland-bridge"])
                catalogue = {"track": "test", "minimum_abi": "test-1", "packages": {package.name: manifest["package"]["producer"]}}
                seed = package_seed.inspect(repo, [okpkg.public_key(secret).hex()], arch, catalogue)
                self.assertEqual(set(seed["sources"]["ports"]), {"musl", *wl.PORT_NAMES})
                package.write_bytes(b"changed")
                with self.assertRaisesRegex(ValueError, "differs"):
                    build_packages.bridge_repository(stage, build, pin, arch, "debug", secret)

    def test_manager_elf_admission(self):
        for arch in okpkg.ARCHES:
            with self.subTest(arch=arch), tempfile.TemporaryDirectory() as work:
                base = Path(work)
                manifest = product_input(base, arch)
                build = base / "packages"
                path = build / "manifest.json"

                def admit():
                    path.write_text(json.dumps(manifest))
                    build_packages.admit(build, ports.digest(path), arch, "release")

                admit()
                manifest["elf"]["pkg"]["machine"] = 0
                with self.assertRaisesRegex(ValueError, "ELF description"):
                    admit()
                program = build / "stage/bin/pkg"
                original = program.read_bytes()
                wide = original[4] == 2
                for defect in ("abi", "entry", "flags", "bounds"):
                    data = bytearray(original)
                    if defect == "abi":
                        data[8] ^= 1
                    elif defect == "entry":
                        data[24:28] = bytes(4)
                        if wide:
                            data[28:32] = bytes(4)
                    elif defect == "flags":
                        offset = 68 if wide else 76
                        data[offset:offset + 4] = bytes(4)
                    else:
                        offset = 96 if wide else 68
                        data[offset:offset + 4] = bytes([255]) * 4
                    program.write_bytes(data)
                    manifest["files"]["stage/bin/pkg"] = ports.digest(program)
                    manifest["elf"]["pkg"] = inspect_elf(program, arch)
                    with self.subTest(defect=defect), self.assertRaisesRegex(ValueError, "ELF"):
                        admit()
                wrong = "arm32" if arch == ARCH else ARCH
                program.write_bytes(minimal_exec(arch=wrong))
                manifest["files"]["stage/bin/pkg"] = ports.digest(program)
                manifest["elf"]["pkg"] = inspect_elf(program, wrong)
                with self.assertRaisesRegex(ValueError, "ELF|architecture"):
                    admit()

    def test_store_archive_name(self):
        self.assertIsNone(package_seed.store_name("lua-1"))
        with patch.object(okpkg, "EXTENSION", ".pkg"):
            self.assertEqual(package_seed.store_name("lua-1.pkg"), "lua")
            self.assertIsNone(package_seed.store_name("lua-1.okpkg"))

    def test_product_staging(self):
        with tempfile.TemporaryDirectory() as work:
            base = Path(work)
            manifest = product_input(base)
            build, root = base / "packages", base / "root"
            path = build / "manifest.json"
            path.write_text(json.dumps(manifest))
            build_packages.admit(build, ports.digest(path), ARCH, "release")
            (root / "bin").mkdir(parents=True)
            (root / "etc").mkdir()
            stage_rootfs.stage_packages(root, build, manifest, fixtures=False)
            self.assertEqual((root / "var/pkg/serial").read_text(), "7\n")
            self.assertEqual(len(list((root / "etc/pkg/keys").iterdir())), 2)
            self.assertEqual(len(list((root / "var/pkg/repo").iterdir())), 4)
            import release_records
            release_records.product_seed(root, manifest)
            labels = (root / "etc/pkg/licenses").read_text().splitlines()
            self.assertEqual(len(labels), 2)
            for archive in (root / "var/pkg/repo").glob("*.okpkg"):
                _, header, data = archive.read_bytes().split(b"\n", 2)
                digest = hashlib.sha256(data[:int(header.split()[1])]).hexdigest()
                self.assertIn(f"{digest} GPL-3.0-only", labels)
            (root / "etc/pkg/licenses").write_text("changed")
            with self.assertRaisesRegex(SystemExit, "package inventory"):
                release_records.product_seed(root, manifest)
            self.assertFalse((root / "srv").exists())
            self.assertFalse(list(root.rglob("*.key")))
            (build / "stage/var/pkg/repo/INDEX").write_text("wrong")
            with self.assertRaises(ValueError):
                build_packages.admit(build, ports.digest(path), ARCH, "release")

    def test_wrong_track_arch_and_source_refusals(self):
        with tempfile.TemporaryDirectory() as work:
            public, other, repo, path = make_seed(Path(work))
            records = json.loads(path.read_bytes())
            for key, arch in ((other, ARCH), (public, "mips64")):
                with self.assertRaises(ValueError):
                    package_seed.inspect(repo, [okpkg.read_public(key).hex()], arch, records)
            records["packages"].pop("greet-1.0.okpkg")
            with self.assertRaisesRegex(ValueError, "source inventory"):
                package_seed.inspect(repo, [okpkg.read_public(public).hex()], ARCH, records)
