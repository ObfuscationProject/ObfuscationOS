"""Pinned set selection, store provenance and the offline signing boundary."""
from argparse import Namespace
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import image_inputs
import oap
import package_seed
import ports
import ports_set
import wayland_stage
from test_package_manager import make_tree
from test_package_seed import approved_keys


class PortsSet(unittest.TestCase):
    def setUp(self):
        self.base = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.root = self.base / "set"
        repo = self.root / "repo"
        repo.mkdir(parents=True)
        descriptors = ports.load()
        stages, packages = {}, {}
        for name in ports_set.STAGES:
            directory = self.root / "stages" / name
            directory.mkdir(parents=True)
            (directory / "manifest.json").write_text(name)
            stages[name] = ports.digest(directory / "manifest.json")
        reviewed = ports_set.policy()
        for name, notice in (("tree", "tree/LICENSE"), ("lua", "lua/readme.html")):
            files = {"bin/" + cmd: b"program" for cmd in reviewed[name]["exports"]}
            tree = make_tree(self.base / name, {**files, "share/licenses/" + notice: b"licence",
                                               "share/licenses/musl/COPYRIGHT": b"musl"})
            version = descriptors[name]["version"]
            filename = oap.package_filename(name, version)
            path = repo / filename
            path.write_bytes(oap.pack(name, version, "mips", "store", tree, list(files)))
            packages[filename] = dict(sha256=ports.digest(path), recipe_sha256=reviewed[name]["recipe_sha256"])
        sources = {descriptors[n]["archive"]: descriptors[n]["sha256"] for n in ("busybox", "vim", "ncurses", "tree", "lua")}
        self.data = dict(schema_version=1, architecture="mips", mode="release", name="release-small",
                         commit="c" * 40, source_sha256="d" * 64, sdk_sha256="e" * 64, stages=stages,
                         packages=packages, not_offered=["tcc"], sources=sources | wayland_stage.sources())
        self.write()

    def write(self):
        path = self.root / "manifest.json"
        path.write_bytes(ports_set.encoded(self.data))
        self.args = Namespace(arch="mips", mode="release", ports_set=self.root,
                              ports_set_manifest_sha256=ports.digest(path))

    def test_selection(self):
        self.assertIsNone(ports_set.select(Namespace()))
        self.assertEqual(ports_set.select(self.args), self.data)
        self.assertEqual(self.args.stage_app_sdk_manifest_sha256, self.data["sdk_sha256"])
        self.assertEqual(self.args.vim_stage, self.root / "stages/vim")
        self.assertEqual(self.args.wayland_stage_manifest_sha256, self.data["stages"]["wayland"])
        with self.assertRaisesRegex(ValueError, "individual stages"):
            ports_set.select(self.args)

    def test_pins_and_profile(self):
        for field, value in (("ports_set_manifest_sha256", None), ("ports_set_manifest_sha256", "0" * 64),
                             ("ports_set", None), ("arch", "arm32"), ("mode", "debug"),
                             ("stage_app_sdk_manifest_sha256", "0" * 64)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                ports_set.select(Namespace(**(vars(self.args) | {field: value})))
        self.data["sources"].clear()
        self.write()
        with self.assertRaisesRegex(ValueError, "source pins"):
            ports_set.select(self.args)

    def test_missing_or_changed_member(self):
        name = next(iter(self.data["packages"]))
        path = self.root / "repo" / name
        path.write_bytes(b"other")
        with self.assertRaisesRegex(ValueError, "package mismatch"):
            ports_set.select(self.args)
        path.unlink()
        with self.assertRaisesRegex(ValueError, "inventory"):
            ports_set.select(self.args)
        del self.data["packages"][name]
        self.write()
        with self.assertRaisesRegex(ValueError, "store members"):
            ports_set.select(self.args)
        del self.data["stages"]["vim"]
        self.write()
        with self.assertRaisesRegex(ValueError, "incomplete"):
            ports_set.select(self.args)

    def test_signed_seed(self):
        approved_keys(self, self.base)
        args = self.args
        args.sdk = args.stage_app_sdk = args.stage_toolchain = args.stage_musl_build = self.base
        args.track, args.minimum_abi, args.serial, args.out = "trial", "111", 1, self.base / "out"
        with patch.object(image_inputs, "admit_sdk", return_value=("a" * 64, {})), \
                patch.object(image_inputs, "admit_image") as images, patch.object(wayland_stage, "admit") as libraries:
            catalogue = ports_set.seed(args)
        self.assertEqual(images.call_count, 2)
        libraries.assert_called_once()
        secret = bytes(range(32))
        key = self.base / "test.key"
        key.write_text(secret.hex())
        repo = args.out / "repo"
        oap.sign_index(repo, key, catalogue)
        seed = package_seed.inspect(repo, [oap.public_key(secret).hex()], args.arch, json.loads(catalogue.read_bytes()))
        public = seed["sources"]["catalogue"]
        self.assertTrue(all(p["recipe"].startswith("packages/") for p in public["packages"].values()))
        self.assertNotIn(str(self.base), json.dumps(public))
        self.assertNotIn("tools/build_store.py", seed["sources"]["inputs"])
        self.assertIn("config/ports-store.json", seed["sources"]["inputs"])
        ports_set.check_seed(self.data, args.ports_set_manifest_sha256, public)
        for manifest in (self.data, None):
            with self.assertRaisesRegex(ValueError, "Ports set"):
                ports_set.check_seed(manifest, "b" * 64, public)

    def test_git_archive_must_match(self):
        with self.assertRaisesRegex(ValueError, "Git export"):
            ports_set.check_export(b"wrong revision", self.data)
