"""Target library selection, link inputs and package provenance."""
from argparse import Namespace
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import build_compositor as wl
import build_desktop
import package_seed
import ports
import wayland_stage as stage


class WaylandStage(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.pin = "b" * 64
        self.sdk = "a" * 64
        files = {"stage/lib/" + name: {"sha256": str(i) * 64}
                 for i, name in enumerate(stage.SERVER + stage.CLIENT)}
        files.update({"stage/share/licenses/" + name: {"sha256": pin}
                      for name, pin in stage.policy()["xml"].items()})
        self.library = stage.Library(self.root, self.pin, dict(sdk_sha256=self.sdk, files=files))

    def test_explicit_selection_and_review(self):
        self.assertIsNone(stage.admit(Namespace()))
        for args in (Namespace(wayland_stage=self.root), Namespace(wayland_stage_manifest_sha256=self.pin)):
            with self.assertRaisesRegex(ValueError, "together"):
                stage.admit(args)
        args = Namespace(wayland_stage=self.root, wayland_stage_manifest_sha256=self.pin, backend="native")
        with self.assertRaisesRegex(ValueError, "native"):
            stage.admit(args, builder=True)
        descriptors = ports.load()
        stage.check_sources(descriptors)
        descriptors["wayland"]["version"] = "changed"
        with self.assertRaisesRegex(ValueError, "disagree"):
            stage.check_sources(descriptors)

    def test_reviewed_file_set_and_notices(self):
        spec = stage.policy()
        args = Namespace(wayland_stage=self.root, wayland_stage_manifest_sha256=self.pin, arch="x86_64",
                         mode="debug", stage_app_sdk_manifest_sha256=self.sdk)
        manifest = self.library.manifest | {"inputs": spec["inputs"]}
        files = manifest["files"]
        for name in spec["archives"].keys() - {"wayland-protocols"}:
            files[f"stage/share/licenses/{name}/NOTICES"] = {"sha256": ports.digest(ports.PORTS / name / "NOTICES")}
        names = sorted(name.removeprefix("stage/") for name in files if not name.startswith("stage/lib/"))
        spec["inventory_sha256"] = hashlib.sha256(("\n".join(names) + "\n").encode()).hexdigest()
        with patch.object(stage, "policy", return_value=spec), \
                patch.object(stage.image_stage, "read_stage", return_value=manifest) as read:
            self.assertEqual(stage.admit(args).pin, self.pin)
            self.assertEqual(read.call_args.kwargs["kind"], "library")
            self.assertEqual(len(read.call_args.kwargs["sources"]), 6)
            with patch.dict(manifest, {"inputs": {}}), self.assertRaisesRegex(ValueError, "recipe"):
                stage.admit(args)
            for extra in ("stage/lib/extra.a", "stage/include/moved.h"):
                with patch.dict(files, {extra: {}}), self.assertRaisesRegex(ValueError, "inventory"):
                    stage.admit(args)
            notice = "stage/share/licenses/wayland/wayland.xml.txt"
            with patch.dict(files, {notice: {"sha256": "0" * 64}}), self.assertRaisesRegex(ValueError, "notice"):
                stage.admit(args)

    def test_pin_and_archive_identity(self):
        for inputs in [wl.bridge_inputs, wl.build_inputs, build_desktop.build_inputs]:
            staged = inputs(stage_pin=self.pin)
            stage.check_pin(staged, self.pin)
            self.assertIn("tools/image_stage.py", staged["sources"])
            self.assertNotIn("ports/freetype/port.json", staged["sources"])
            for manifest, pin in [(staged, None), (staged, "e" * 64), (inputs(), self.pin)]:
                with self.assertRaisesRegex(ValueError, "pin"):
                    stage.check_pin(manifest, pin)
        server = self.library.consumed(stage.SERVER)
        manifest = dict(wayland_stage_sha256=self.pin, stage_sdk_sha256=self.sdk, consumed_libraries=server)
        self.library.check_build(manifest, stage.SERVER)
        for change in [dict(stage_sdk_sha256=self.pin), dict(consumed_libraries={})]:
            with self.assertRaisesRegex(ValueError, "archives or SDK"):
                self.library.check_build(manifest | change, stage.SERVER)

    def test_link_order_and_extensions(self):
        local = self.root / "local"
        generated = self.root / "generated"
        for bridge in (True, False):
            builder = Mock(host=False)
            builder.objects.return_value = []
            libs = self.library.archives(stage.SERVER if bridge else stage.SERVER + stage.CLIENT)
            wl.link_stack(builder, local, generated, None if bridge else wl.SEAT0_BACKEND, [], [], libs)
            sources = [p for call in builder.objects.call_args_list for p in call.args[1]]
            self.assertIn(generated / "xdg-shell-protocol.c", sources)
            self.assertIn(generated / "text-input-unstable-v3-protocol.c", sources)
            self.assertEqual(local / "ok-shell-v1-protocol.c" in sources, not bridge)
            links = {call.args[0]: [p.name for p in call.args[2]] for call in builder.link.call_args_list}
            if bridge:
                self.assertEqual(links, {"wayland-bridge": list(stage.SERVER)})
                self.assertIn("-Wl,--gc-sections", builder.link.call_args.args[3])
            else:
                self.assertEqual(links["compositor"], [*stage.SERVER, "libfreetype.a"])
                self.assertEqual(links["wlprobe"], ["libwayland-client.a", "libxkbcommon.a"])
                for name in ("wlgrow", "wlshell", "text_client"):
                    self.assertEqual(links[name], ["libwayland-client.a"])

    def test_bridge_provenance(self):
        path = self.root / "wayland-bridge-1.0.oap"
        path.write_bytes(b"fixture")
        archives = {name: port["sha256"] for name, port in stage.policy()["archives"].items()}
        archives["musl"] = ports.load()["musl"]["sha256"]
        item = package_seed.producer(path, {"prefix_maps": []}, archives, self.root, library=self.library)
        self.assertIn(str(self.root), item.pop("build_roots"))
        catalogue = dict(track="stable", minimum_abi="1", packages={path.name: item})
        inventory = package_seed.source_inventory(catalogue)
        self.assertEqual(set(inventory["ports"]), set(archives))
        self.assertIn("tools/image_stage.py", inventory["inputs"])
        item["notices"][next(iter(stage.policy()["xml"]))] = "0" * 64
        with self.assertRaisesRegex(ValueError, "inventory"):
            package_seed.source_inventory(catalogue)


if __name__ == "__main__":
    unittest.main()
