"""Build and stage a public-only package input with disposable test credentials."""
import json
from pathlib import Path
import tempfile
import unittest

from test_package_manager import ARCH, GREET, build_repo, minimal_exec
import build_packages
import build_compositor as wl
from musl_source import inspect_elf
import okpkg
import package_seed
import ports
import stage_rootfs


def make_seed(base, arch=ARCH):
    secret = bytes(range(32))
    public = base / "key.pub"
    public.write_text(okpkg.public_key(secret).hex())
    rotation = base / "next.pub"
    rotation.write_text(okpkg.public_key(bytes(32)).hex())
    repo = build_repo(base / "seed", secret, 7, GREET, arch=arch)
    catalogue = base / "catalogue.json"
    catalogue.write_text(json.dumps({"track": "test", "minimum_abi": "test-1", "packages": {
        path.name: {"sha256": ports.digest(path), "license": "GPL-3.0-only", "notice": "LICENSE",
                    "recipe": "tools/build_packages.py", "ports": []} for path in repo.glob("*.okpkg")}}))
    return public, rotation, repo, catalogue


def product_input(base, arch=ARCH):
    public, rotation, repo, catalogue = make_seed(base, arch)
    build = base / "packages"
    (build / "stage/etc/pkg/keys").mkdir(parents=True)
    (build / "stage/bin").mkdir()
    (build / "stage/bin/pkg").write_bytes(minimal_exec(arch=arch))
    key, _ = build_packages.trust(build, public, rotation)
    seed = package_seed.stage(repo, build / "stage/var/pkg/repo", key["trusted"], arch, catalogue)
    files = {p.relative_to(build).as_posix(): ports.digest(p) for p in (build / "stage").rglob("*") if p.is_file()}
    return {"schema_version": 1, "name": "packages", "architecture": arch, "mode": "release",
            "key": key, "files": files, "seed": seed, "repositories": [], "status": "built-not-executed",
            "elf": {"pkg": inspect_elf(build / "stage/bin/pkg", arch)},
            "personality": {"elf_osabi": 3}, **build_packages.build_inputs()}


class PackageSeed(unittest.TestCase):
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
                            "package": {"name": package.name, "sha256": ports.digest(package)}}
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
                catalogue = {"track": "test", "minimum_abi": "test-1", "packages": wl.bridge_catalogue(package)}
                seed = package_seed.inspect(repo, [okpkg.public_key(secret).hex()], arch, catalogue)
                self.assertEqual(set(seed["sources"]["ports"]), {"musl", "wayland", "wayland-protocols",
                                                                 "pixman", "libxkbcommon", "xkeyboard-config"})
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
                    package_seed.inspect(repo, [key.read_text()], arch, records)
            records["packages"].pop("greet-1.0.okpkg")
            with self.assertRaisesRegex(ValueError, "source inventory"):
                package_seed.inspect(repo, [public.read_text()], ARCH, records)
            records["packages"]["greet-2.0.okpkg"]["ports"] = ["e2fsprogs"]
            self.assertEqual(package_seed.source_inventory(records)["ports"], ["e2fsprogs", "musl"])
