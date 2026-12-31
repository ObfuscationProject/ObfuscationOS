import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from image_stage import read_stage  # noqa: E402


def write_stage(directory, files, manifest):
    inventory = {}
    for name, source in files.items():
        target = directory / "stage" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        data = source.read_bytes()
        target.write_bytes(data)
        mode = 0o755 if name.startswith("bin/") and "kind" not in manifest else 0o644
        target.chmod(mode)
        inventory["stage/" + name] = dict(size=len(data), mode=mode, sha256=hashlib.sha256(data).hexdigest())
    raw = (json.dumps(dict(manifest, files=inventory), sort_keys=True, indent=2) + "\n").encode()
    (directory / "manifest.json").write_bytes(raw)
    return hashlib.sha256(raw).hexdigest()


class StageTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.stage = self.work / "vim"
        self.profile = dict(name="vim", version="9.2.1617", architecture="arm32", mode="release",
                            sdk_sha256="a" * 64, sources={"vim.tar.gz": "b" * 64})
        self.inspect = Mock()
        self.binary = self.work / "program"
        self.binary.write_bytes(b"ELF fixture")
        self.pin = self.write({"bin/vim": self.binary, "usr/share/vim/vimrc": self.binary})
        self.path = self.stage / "manifest.json"
        self.program = self.stage / "stage/bin/vim"

    def write(self, files):
        return write_stage(self.stage, files, dict(self.profile, schema_version=1,
                                                  inputs={"packages/vim/recipe.py": "c" * 64}))

    def read(self, **kwargs):
        return read_stage(self.stage, self.pin, inspect_elf=self.inspect, **(self.profile | kwargs))

    def test_roundtrip(self):
        manifest = self.read()
        self.inspect.assert_called_once_with(self.binary.read_bytes(), "arm32")
        self.assertEqual(manifest["files"]["stage/bin/vim"]["mode"], 0o755)
        self.assertEqual(manifest["files"]["stage/usr/share/vim/vimrc"]["mode"], 0o644)
        self.assertNotIn(str(self.work), self.path.read_text())
        self.assertEqual(self.path.read_text(), json.dumps(manifest, sort_keys=True, indent=2) + "\n")
        self.inspect.side_effect = ValueError("wrong ELF")
        with self.assertRaisesRegex(ValueError, "wrong ELF"):
            self.read()

    def test_profile_and_pins(self):
        for key, value in dict(name="busybox", version="1", mode="debug", architecture="ppc",
                               sources={"vim.tar.gz": "d" * 64}, sdk_sha256="e" * 64).items():
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.read(**{key: value})
        self.path.write_bytes(self.path.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "hash"):
            self.read()

    def test_invalid_inventory_even_if_pinned(self):
        original = self.path.read_text()
        self.reject(original.rstrip())
        for bad in ['"schema_version": true', '"schema_version": 2', '"schema_version": 1, "schema_version": 1']:
            self.reject(original.replace('"schema_version": 1', bad))
        for name in ["../bin/vim", "/bin/vim", "stage//bin/vim", "stage/bin/./vim", "stage/bin/vi"]:
            self.reject(original.replace("stage/bin/vim", name))
        for value in ['"size": 0', '"size": true', '"size": 11.0']:
            self.reject(original.replace('"size": 11', value))

    def reject(self, text):
        self.path.write_text(text)
        self.pin = hashlib.sha256(self.path.read_bytes()).hexdigest()
        with self.assertRaises(ValueError):
            self.read()

    def test_changed_or_missing_file(self):
        self.program.chmod(0o644)
        with self.assertRaises(ValueError):
            self.read()
        self.program.chmod(0o755)
        self.program.write_bytes(b"elf fixture")
        with self.assertRaises(ValueError):
            self.read()
        self.program.unlink()
        with self.assertRaises(ValueError):
            self.read()

    def test_extra_and_linked_files(self):
        extra = self.program.parent / "view"
        extra.touch()
        with self.assertRaises(ValueError):
            self.read()
        extra.unlink()
        self.program.unlink()
        self.binary.chmod(0o755)
        self.program.hardlink_to(self.binary)
        with self.assertRaises(ValueError):
            self.read()
        self.program.unlink()
        self.program.symlink_to(self.binary)
        with self.assertRaises(ValueError):
            self.read()
        self.program.unlink()
        self.program.write_bytes(self.binary.read_bytes())
        self.program.chmod(0o755)
        self.program.parent.rename(self.work / "bin")
        self.program.parent.symlink_to(self.work / "bin")
        with self.assertRaises(ValueError):
            self.read()

    def test_busybox_policy(self):
        self.stage = self.work / "busybox"
        self.profile.update(name="busybox", version="1.37.0", sources={"busybox.tar.bz2": "b" * 64})
        applets = self.work / "applets"
        applets.write_text("sh\nvi\n")
        self.pin = self.write({"bin/busybox": self.binary, "share/busybox/applets": applets})
        with self.assertRaises(ValueError):
            self.read()
        policy = dict(expected_applets=["sh", "vi"], store_exports=["vim"])
        self.assertEqual(self.read(**policy)["applets"], ["sh", "vi"])
        for bad in [dict(expected_applets=["sh"]), dict(store_exports=["vi"]), dict(store_exports=["busybox"])]:
            with self.assertRaises(ValueError):
                self.read(**(policy | bad))


class LibraryStageTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.stage = root / "wayland"
        self.profile = dict(name="wayland", version="1.26.0", architecture="ppc", mode="release",
                            sdk_sha256="a" * 64, sources={"wayland.tar.xz": "b" * 64})
        self.archive = root / "client.a"
        self.archive.write_bytes(b"!<arch>\n")
        self.header = root / "client.h"
        self.header.write_text("#define WL 1\n")
        self.header.chmod(0o755)
        self.files = {"lib/libclient.a": self.archive, "include/client.h": self.header,
                      "generated/wayland-protocol.c": self.header, "share/licenses/wayland/COPYING": self.header}

    def write(self):
        return write_stage(self.stage, self.files, dict(self.profile, schema_version=1, kind="library",
                           inputs={"packages/wayland/recipe.py": "c" * 64}))

    def test_kind_and_profile_are_trusted_inputs(self):
        pin = self.write()
        manifest = read_stage(self.stage, pin, kind="library", **self.profile)
        self.assertEqual(manifest["kind"], "library")
        self.assertEqual(set(manifest["files"]), {"stage/" + k for k in self.files})
        self.assertTrue(all(entry["mode"] == 0o644 for entry in manifest["files"].values()))
        inspect = Mock()
        for kwargs in ({}, {"kind": "other"}, {"kind": "library", "architecture": "arm32"},
                       {"kind": "library", "sources": {"wayland.tar.xz": "d" * 64}}):
            with self.subTest(kwargs=kwargs), self.assertRaises(ValueError):
                read_stage(self.stage, pin, inspect_elf=inspect, **(self.profile | kwargs))
        inspect.assert_not_called()
        del manifest["kind"]
        with self.assertRaises(ValueError):
            self.read_modified(manifest)

    def read_modified(self, manifest):
        data = (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode()
        (self.stage / "manifest.json").write_bytes(data)
        read_stage(self.stage, hashlib.sha256(data).hexdigest(), kind="library", **self.profile)

    def test_tampering_and_executable_mode(self):
        pin = self.write()
        path = self.stage / "stage/include/client.h"
        path.write_text("#define WL 2\n")
        with self.assertRaisesRegex(ValueError, "file mismatch"):
            read_stage(self.stage, pin, kind="library", **self.profile)
        path.write_bytes(self.header.read_bytes())
        path.chmod(0o755)
        manifest = json.loads((self.stage / "manifest.json").read_bytes())
        manifest["files"]["stage/include/client.h"]["mode"] = 0o755
        with self.assertRaisesRegex(ValueError, "mode"):
            self.read_modified(manifest)

    def test_no_program_or_host_tool(self):
        self.files["bin/wayland"] = self.header
        with self.assertRaises(ValueError):
            read_stage(self.stage, self.write(), kind="library", **self.profile)

    def test_no_elf_in_data(self):
        self.header.write_bytes(b"\x7fELF")
        with self.assertRaises(ValueError):
            read_stage(self.stage, self.write(), kind="library", **self.profile)

    def test_archive_required(self):
        del self.files["lib/libclient.a"]
        with self.assertRaisesRegex(ValueError, "missing static archive"):
            read_stage(self.stage, self.write(), kind="library", **self.profile)

    def test_thin_archive(self):
        self.archive.write_bytes(b"!<thin>\n")
        with self.assertRaisesRegex(ValueError, "regular static archive"):
            read_stage(self.stage, self.write(), kind="library", **self.profile)


if __name__ == "__main__":
    unittest.main()
