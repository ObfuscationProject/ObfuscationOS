"""Exercise distribution admission with small, independently pinned format-1 trees."""
from argparse import Namespace
import hashlib
from pathlib import Path
import json
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import image_inputs as policy
import ports
import stage_rootfs
from test_image_stage import write_stage
from test_rootfs_profiles import static_elf


class ImageInputs(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.app = self.root / "elf"
        self.app.write_bytes(static_elf())
        self.apps = self.root / "apps"
        self.apps.mkdir()
        for name in stage_rootfs.APPS:
            (self.apps / (name + ".elf")).write_text(name)
        self.config = self.root / "config"
        lines = ports.config_lines((ROOT / "ports/busybox/busybox.config").read_text())
        self.config.write_text("\n".join([*lines, 'CONFIG_EXTRA_CFLAGS=""', "CONFIG_DEBUG=y", ""]))
        normalized = self.config.read_bytes().replace(b"CONFIG_DEBUG=y", b"# CONFIG_DEBUG is not set")
        config = patch.object(policy, "CONFIG_PIN", hashlib.sha256(normalized).hexdigest())
        config.start()
        self.addCleanup(config.stop)
        self.files = {"bin/busybox": self.app, "share/busybox/applets": policy.APPLETS,
                      "share/busybox/.config": self.config, "share/busybox/testsuite/runtest": self.config,
                      "share/licenses/busybox/LICENSE": self.config,
                      "share/licenses/busybox/NOTICES": ROOT / "ports/busybox/NOTICES"}
        self.pins = {}
        override = patch.dict(policy.DATA_PINS)
        override.start()
        self.addCleanup(override.stop)
        self.write("busybox", self.files)
        self.vim = {p.removeprefix("stage/"): self.config for p in policy.build_vim.inventory()}
        self.vim["bin/vim"] = self.app
        self.write("vim", self.vim)

    def write(self, name, files):
        descriptors = ports.load()
        sources = {d["archive"]: d["sha256"] for key, d in descriptors.items()
                   if key == name or (name == "vim" and key == "ncurses")}
        directory = self.root / name
        self.pins[name] = write_stage(directory, files, dict(schema_version=1, name=name, architecture="x86_64",
                                      version=descriptors[name]["version"], mode="debug", sdk_sha256="a" * 64,
                                      sources=sources, inputs=policy.inputs(name)))
        data = json.loads((directory / "manifest.json").read_bytes())
        policy.DATA_PINS[name] = policy.data_pin(data["files"])

    def admit(self, name):
        return policy.admit_image(name, self.root / name, self.pins[name], "x86_64", "debug", "a" * 64, "b" * 64)

    def stage(self, *extra):
        args = ["stage_rootfs", "--apps-dir", str(self.apps), "--out", str(self.root / "out"),
                "--arch", "x86_64", "--mode", "debug", *extra]
        with patch.object(sys, "argv", args):
            stage_rootfs.main()

    def selection(self, name):
        return [f"--{name}-stage", str(self.root / name), f"--{name}-stage-manifest-sha256", self.pins[name]]

    def test_selection(self):
        self.assertEqual(policy.selections(Namespace()), {})
        for name in self.pins:
            choice = self.selection(name)
            for flags in [choice[:2], choice[2:], choice[:-1] + ["wrong"]]:
                with self.subTest(flags=flags), self.assertRaisesRegex(SystemExit, "together"):
                    self.stage(*flags)
            prefix = "userland" if name == "busybox" else name
            with self.assertRaisesRegex(SystemExit, "only one"):
                self.stage(*choice, f"--{prefix}-build", "build")
        with self.assertRaisesRegex(SystemExit, "application SDK"):
            self.stage(*self.selection("busybox"))
        with self.assertRaisesRegex(SystemExit, "musl userland"):
            self.stage(*self.selection("vim"))
        with self.assertRaisesRegex(SystemExit, "rescue"):
            self.stage(*self.selection("busybox"), "--profile", "rescue")

    def test_install_and_product_verification(self):
        with patch.object(policy, "admit_sdk", return_value=("b" * 64, {})):
            self.stage(*self.selection("busybox"), *self.selection("vim"), "--stage-app-sdk-manifest-sha256", "a" * 64)
        out = self.root / "out"
        self.assertEqual((out / "rescue/ls").read_text(), "ls")
        self.assertEqual((out / "bin/vi").readlink(), Path("busybox"))
        self.assertEqual((out / "bin/view").readlink(), Path("vim"))
        self.assertEqual((out / "usr/share/busybox/applets").read_bytes(), policy.APPLETS.read_bytes())
        for name in self.pins:
            data = self.admit(name)
            policy.verify_install(out, data)
            (out / "bin" / name).write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "installed"):
                policy.verify_install(out, data)

    def test_reviewed_inventory_and_recipe_even_with_new_manifest_pin(self):
        for name in self.pins:
            with patch.dict(policy.DATA_PINS, {name: "0" * 64}), self.assertRaisesRegex(ValueError, "inventory"):
                self.admit(name)
            with patch.object(policy, "inputs", return_value={}), self.assertRaisesRegex(ValueError, "recipe"):
                self.admit(name)
        self.write("vim", self.vim | {"usr/share/unreviewed": self.app})
        with self.assertRaisesRegex(ValueError, "inventory"):
            self.admit("vim")
        self.config.write_text("CONFIG_ASH=y\n")
        self.write("busybox", self.files)
        with self.assertRaisesRegex(ValueError, "configuration"):
            self.admit("busybox")

    def test_actual_seed_exports(self):
        package = self.root / "payload"
        (package / "bin").mkdir(parents=True)
        program = package / "bin/sh"
        program.write_bytes(self.app.read_bytes())
        program.chmod(0o755)
        repo = self.root / "stage/var/pkg/repo"
        repo.mkdir(parents=True)
        name = "another-shell-1.0.oap"
        (repo / name).write_bytes(policy.oap.pack("another-shell", "1.0", "x86_64", "store", package, ["bin/sh"]))
        manifest = {"seed": {"sources": {"catalogue": {"packages": {name: {}}}}}}
        policy.check_seed(self.root, manifest, ["vi"])
        with self.assertRaisesRegex(ValueError, "shadow.*sh"):
            policy.check_seed(self.root, manifest, policy.APPLETS.read_text().splitlines())

    def test_peers_must_use_the_same_build(self):
        tools = {"kernel_pin": "k", "tool_sha256": {"gcc": "a"}, "frontend_pin": "ppc"}
        peer = dict(name="compositor", kernel_sdk_manifest_sha256="k", musl_manifest_sha256="m",
                    toolchain={"tool_sha256": {"gcc": "a"}}, frontend={"sha256": "ppc"})
        policy.check_peer(peer, "m", tools)
        for key in ("kernel_sdk_manifest_sha256", "musl_manifest_sha256", "frontend", "toolchain"):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "pins differ"):
                policy.check_peer(peer | {key: {}}, "m", tools)

    def test_musl_and_tools(self):
        compiler = {"triple": "x86_64-elf", "version": "14"}
        tools = {**compiler, "tool_sha256": dict.fromkeys(("gcc", "ar", "as", "ld", "ranlib"), "a")}
        files = {"sysroot/usr/lib/libc.a": "b"}
        libc = dict(mode="debug", tool_sha256=tools["tool_sha256"], files=files, compiler=compiler, ldflags=[],
                    cflags=policy.musl_source.FLAGS["x86_64"] + ["-O2", "-g"])
        sdk = dict(toolchain={"sha256": tools["tool_sha256"], "version": "14"}, arch="x86_64", mode="debug",
                   components={"musl": ports.load()["musl"]}, files={
                       **files, "static-exec.ld": ports.digest(ports.LINKER_SCRIPT),
                       "apps/gui/terminal/wlterm.terminfo": ports.digest(policy.build_store.WLTERM)})
        policy.check_sdk(sdk, tools, libc)
        for key, value in [("toolchain", {"sha256": {}}), ("mode", "release"), ("files", {}),
                           ("components", {"musl": {"sha256": "wrong"}})]:
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "SDK"):
                policy.check_sdk(sdk | {key: value}, tools, libc)


if __name__ == "__main__":
    unittest.main()
