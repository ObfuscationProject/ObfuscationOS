"""Exercise the product record, publication and launchers without running QEMU."""
import hashlib
import io
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "scripts")]
from test_package_seed import BUILD_ROOT, approved_keys, producer, product_input  # noqa: E402
import stage_rootfs  # noqa: E402
import build_release as release  # noqa: E402
import release_records as records  # noqa: E402

KERNEL, SYSTEM = "a" * 40, "b" * 40


class SourceTests(unittest.TestCase):
    def test_neovim_vendored_notices(self):
        from build_neovim import NOTICES

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "neovim.tar.gz"
            expected = {}
            with tarfile.open(path, "w:gz") as archive:
                for key, source in NOTICES.items():
                    if not key.startswith("neovim/"):
                        continue
                    data = expected[key] = f"notice {key}".encode()
                    if source.endswith(".c"):
                        expected[key] = b"/* Permission is hereby granted " + data + b" */\n"
                        data = expected[key] + b"int omitted;\n"
                    entry = tarfile.TarInfo("neovim-1/" + source)
                    entry.size = len(data)
                    archive.addfile(entry, io.BytesIO(data))
            pin = {"archive": path.name, "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}
            notices = release.licences(path.parent, {"neovim": pin})
            for key, data in expected.items():
                self.assertEqual(notices[key], data)

    @unittest.skipUnless(shutil.which("git") and (ROOT / ".git").exists(), "needs a Git checkout")
    def test_snapshot_exports_head_without_local_edits(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "export"
            head = subprocess.check_output(["git", "-C", str(ROOT), "rev-parse", "HEAD"], text=True).strip()
            from types import SimpleNamespace
            release.snapshot(SimpleNamespace(repo=ROOT, out=out))
            self.assertEqual(records.revision(out), head)
            expected = subprocess.check_output(["git", "-C", str(ROOT), "ls-tree", "-r", "--name-only", "-z", head])
            self.assertEqual({str(p.relative_to(out)) for p in out.rglob("*") if p.is_file()},
                             {os.fsdecode(p) for p in expected.split(b"\0") if p} | {".head"})
            self.assertEqual((out / "config/start.sh.in").read_bytes(),
                             subprocess.check_output(["git", "-C", str(ROOT), "show", f"{head}:config/start.sh.in"]))

    def test_sdk_head_is_only_for_a_snapshot(self):
        with tempfile.TemporaryDirectory() as directory, patch.object(records, "validate_sdk", return_value={
                "arch": "ppc", "mode": "release", "abi_version": 100}):
            repo = Path(directory)
            sdk = repo / "build/sdk/ppc/release"
            sdk.mkdir(parents=True)
            (sdk / "manifest.json").touch()
            (repo / ".head").write_text(KERNEL)
            self.assertEqual(records.sdk_identity(sdk, "ppc")["kernel"], KERNEL)
            (repo / ".git").touch()
            with self.assertRaisesRegex(SystemExit, "missing SDK revision"):
                records.sdk_identity(sdk, "ppc")

    def test_clean_diff_does_not_hide_untracked_release_inputs(self):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)
            (repo / ".git").touch()
            with patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 0)), \
                    patch.object(subprocess, "check_output", side_effect=[SYSTEM, b"config/hosts\0"]), \
                    self.assertRaisesRegex(SystemExit, "config/hosts"):
                records.revision(repo)


class ReleaseTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.inputs = {name: builder() for name, builder in records.BUILDERS.items()}

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.base = Path(directory.name)
        approved_keys(self, self.base)
        self.mapped = f"/builder/{self.base.name}"
        self.archives = self.base / "archives"
        self.archives.mkdir()
        self.records = release.pins()
        for name, record in self.records.items():
            data = io.BytesIO()
            with tarfile.open(fileobj=data, mode="w") as archive:
                files = {"COPYING": f"licence of {name}".encode()}
                if name == "vim":
                    files = {"LICENSE": b"VIM LICENSE"}
                if name == "freetype":
                    files["docs/FTL.TXT"] = b"FTL"
                if name == release.SOFTFP:
                    files.update({"COPYING3": b"GPL3", "COPYING.RUNTIME": b"exception", "COPYING.LIB": b"LGPL2.1"})
                    for source in release.SOFTFP_SOURCES:
                        files[source] = f"/* Copyright and permissions for {source} */\nbody".encode()
                for path in release.PROTOCOLS.get(name, ()):
                    files[path] = f"<protocol><copyright>Notice {path}</copyright></protocol>".encode()
                for path, text in files.items():
                    entry = tarfile.TarInfo(f"{name}-1/{path}")
                    entry.size = len(text)
                    archive.addfile(entry, io.BytesIO(text))
            (self.archives / record["archive"]).write_bytes(data.getvalue())
            record["sha256"] = hashlib.sha256(data.getvalue()).hexdigest()
        # These fixtures use a four-byte stand-in disk unless a test supplies an ext4 product.
        for mock in (patch.object(release, "UPGRADE_BASES", self.base / "baselines"),
                     patch.object(records, "port", self.records.__getitem__),
                     patch.dict(records.BUILDERS, {k: (lambda v=v: v) for k, v in self.inputs.items()}),
                     patch.object(records, "revision", return_value=SYSTEM),
                     patch.object(records, "validate_sdk", side_effect=lambda sdk, arch, mode:
                                  {"arch": arch, "mode": mode, "abi_version": 100, "kernel_commit": KERNEL})):
            mock.start()
            self.addCleanup(mock.stop)
        self.sdk = self.base / "sdk"
        self.sdk.mkdir()
        (self.sdk / "manifest.json").write_text("sdk")
        self.record = self.base / "product.json"
        (self.base / "distro").mkdir()
        boot = self.base / "product-boot"
        (boot / "lib/modules").mkdir(parents=True)
        (boot / "lib/modules/disk.okmod").write_bytes(b"driver")
        self.embed(boot)
        root = self.base / "rootfs-product"
        (root / "bin").mkdir(parents=True)
        (root / "bin/wldesktop").touch()
        (root / "etc").mkdir()
        shutil.copyfile(ROOT / "config/netd-product.conf", root / "etc/netd.conf")
        shutil.copyfile(ROOT / "config/services-desktop.conf", root / "etc/services.conf")
        self.build_record()

    def embed(self, boot):
        archive = records.pack(boot)
        (self.base / "distro/kernel.bin").write_bytes(b"kernel " + archive)
        (self.base / "boot.product.okar").write_bytes(archive)

    def run_tool(self, *arguments):
        with patch.object(sys, "argv", ["build_release", *map(str, arguments)]):
            return release.main()

    def build_record(self, arch="x86_64", *, packages=True, changed=False, versions=None, compositor="compositor",
                     desktop="wayland", services=None, stages=False):
        inputs = []
        programs = ["busybox", "vim", "desktop-apps", compositor, "net-services"]
        (self.base / "rootfs-product/etc/services.conf").write_bytes(stage_rootfs.desktop_service_config(
            (ROOT / "config/services-desktop.conf").read_bytes(), True, services or desktop))
        if packages:
            programs.append("packages")
            base = self.base / ("seed-" + arch)
            if not base.exists():
                base.mkdir()
                manifest = product_input(base, arch)
                (base / "input.json").write_text(json.dumps(manifest))
            manifest = json.loads((base / "input.json").read_text())
            if getattr(self, "staged_arch", None) != arch:
                root = self.base / "rootfs-product"
                if (root / "etc/pkg").exists():
                    shutil.rmtree(root / "etc/pkg")
                    shutil.rmtree(root / "var/pkg")
                stage_rootfs.stage_packages(root, base / "packages", manifest, fixtures=False)
                self.staged_arch = arch
        if stages:
            inputs.extend(("--stage-musl-build", self.base / "musl", "--stage-app-sdk", self.base / "sdk",
                           "--stage-app-sdk-manifest-sha256", "a" * 64, "--stage-toolchain", self.base / "tools"))
        for name in programs:
            if stages and name in ("busybox", "vim"):
                inputs.extend((f"--{name}-stage", self.base / name, f"--{name}-stage-manifest-sha256", "b" * 64))
                continue
            folder = (base if name == "packages" else self.base) / name
            folder.mkdir(exist_ok=True)
            native = name == "desktop-apps" and desktop == "native"
            data = {**self.inputs["native-desktop-apps" if native else name], **({"backend": "native"} if native else {}),
                    "name": name, "architecture": arch, "mode": "release", "musl_build": str(self.base / "musl"),
                    "toolchain": {"version": (versions or {}).get(name, "15.1.2")},
                    "kernel_sdk_manifest_sha256": release.digest(self.sdk / "manifest.json"),
                    "driver_sha256": release.digest(ROOT / "tools/musl_cc.py")}
            if name == "packages":
                data.update(manifest)
            if stages:
                data["musl_manifest_sha256"] = "c" * 64
                data["toolchain"]["tool_sha256"] = {"gcc": "d" * 64}
            (folder / "manifest.json").write_text(json.dumps(data))
            profile = folder / ("driver/profile.json" if name == "busybox" else "driver.json")
            profile.parent.mkdir(exist_ok=True)
            profile.write_text(json.dumps({"prefix_maps": [f"-ffile-prefix-map={self.mapped}=/usr/src/os"]}))
            inputs.extend(("--input", folder, release.digest(folder / "manifest.json")))
        if changed:
            (folder / "manifest.json").write_text("{}")

        def mkfs(command):
            self.assertIn("--source-date-epoch", command)
            self.assertIn("--e2fsprogs", command)
            self.assertIn("f" * 64, command)
            Path(command[command.index("--out") + 1]).write_bytes(b"disk")

        with patch.object(records, "make_disk", side_effect=mkfs):
            self.run_tool("product", "--arch", arch, "--sdk", self.sdk, "--build", self.base, "--mode", "release",
                          "--e2fsprogs", self.base / "tools", "--e2fsprogs-manifest-sha256", "f" * 64, *inputs)

    def package(self, arch="x86_64", out="out", *extra):
        self.run_tool("package", "--arch", arch, "--record", self.record, "--qemu-version", "10.2.0",
                      "--archives", self.archives, "--out", self.base / out, *extra)
        return self.base / out / f"{release.PREFIX}-{arch}.zip"

    def sources(self, *extra):
        self.run_tool("sources", "--record", self.record, "--archives", self.archives,
                      "--kernel-repo", ROOT, "--out", self.base / "out", *extra)

    @unittest.skipUnless(all(shutil.which(n) for n in ("mke2fs", "debugfs", "e2fsck")), "needs e2fsprogs")
    def test_alpha3_upgrade_package(self):
        from test_release_upgrade import image
        import upgrade

        release.UPGRADE_BASES.mkdir()
        shutil.copyfile(ROOT / "config/upgrade/x86_64.json", release.UPGRADE_BASES / "x86_64.json")
        disk = image(self.base, "alpha3", upgrade.NEW)
        record = json.loads(self.record.read_bytes())
        record["version"] = upgrade.NEW
        record["images"]["disk.img"] = upgrade.digest(disk)
        self.record.write_bytes(records.encoded(record))
        disk.replace(self.base / "rootfs.product.img")
        with patch.object(records, "VERSION", upgrade.NEW), patch.object(release, "VERSION", upgrade.NEW), \
                patch.object(release, "PREFIX", f"ObfuscationOS-{upgrade.NEW}"):
            made = self.package()
            with zipfile.ZipFile(made) as archive:
                manifest = archive.read(f"{made.stem}/SYSTEM.json")
                self.assertEqual(json.loads(manifest)["images"], record["images"])
                self.assertIn(upgrade.sha(manifest).encode(), archive.read(f"{made.stem}/start.sh"))
                self.assertIn(f"{made.stem}/upgrade.pyz", archive.namelist())
            (made.parent / f"{release.PREFIX}-sources.tar").touch()
            with patch.object(release, "source_files"), patch.object(release, "verify_sources"):
                sums = release.sums(made.parent, ROOT, self.archives, ["x86_64"])
            self.assertIn(upgrade.digest(made), sums.read_text())

    def test_a_package_holds_what_starting_and_the_licences_need(self):
        made = self.package()
        self.assertEqual(made.read_bytes(), self.package(out="two").read_bytes())
        top = f"{release.PREFIX}-x86_64/"
        with zipfile.ZipFile(made) as archive:
            files = {name.removeprefix(top): archive.read(name) for name in archive.namelist()}
            modes = {name.removeprefix(top): archive.getinfo(name).external_attr >> 16 & 0o777 for name in archive.namelist()}
        self.assertEqual({name for name in files if "/" not in name},
                         {"README.txt", "SOURCES.txt", "BUILD.json", "start.sh", "start.cmd", "kernel.bin", "disk.img"})
        self.assertEqual({name for name, mode in modes.items() if mode != 0o644}, {"start.sh"})
        self.assertEqual({name.split("/")[1] for name in files if "/" in name},
                         {"ObfuscationOS", "wlroots", "packages", *self.records})
        self.assertIn(b"greet-2.0.oap", files["SOURCES.txt"])
        self.assertIn((ROOT / "LICENSE").read_bytes(), files["LICENSES/packages/greet-1.0.oap.txt"])
        self.assertIn(BUILD_ROOT, json.loads(self.record.read_bytes())["local"]["paths"])
        self.assertNotIn(b"build_roots", files["BUILD.json"])
        self.assertNotIn(BUILD_ROOT.encode(), files["BUILD.json"])
        self.assertIn("vim", json.loads(files["BUILD.json"])["inputs"])
        self.assertEqual(files["LICENSES/vim/LICENSE"], b"VIM LICENSE")
        self.assertEqual(files["LICENSES/ncurses/COPYING"], b"licence of ncurses")
        self.assertEqual(files["LICENSES/musl/COPYING"], b"licence of musl")
        self.assertEqual(files["LICENSES/gcc-mips64-softfp/COPYING.RUNTIME"], b"exception")
        self.assertEqual(files["LICENSES/gcc-mips64-softfp/COPYING.LIB"], b"LGPL2.1")
        headers = files["LICENSES/gcc-mips64-softfp/NOTICES"]
        for source in ("libgcc/soft-fp/addtf3.c", "libgcc/soft-fp/soft-fp.h", "include/longlong.h",
                       "libgcc/config/mips/sfp-machine.h"):
            self.assertIn(f"/* Copyright and permissions for {source} */".encode(), headers)
        self.assertNotIn(b"body", headers)
        self.assertIn(b"LGPL-2.1-or-later", files["SOURCES.txt"])
        self.assertIn(b"sfp-machine.h uses GPL-3.0-or-later WITH GCC-exception-3.1", files["SOURCES.txt"])
        self.assertIn(b"BSD-labelled", files["SOURCES.txt"])
        self.assertEqual(files["LICENSES/xkeyboard-config/NOTICES"].count(b"Roland Kaufmann"), 2)
        self.assertEqual(files["LICENSES/freetype/FTL.TXT"], b"FTL")
        self.assertIn(b"Purism", files["LICENSES/wlroots/input-method-unstable-v2.xml.txt"])
        for name in release.protocols(self.records):
            self.assertIn(name.encode(), files["SOURCES.txt"])
            self.assertIn(b"Permission", files[f"LICENSES/wlroots/{name}.txt"])
        for name, paths in release.PROTOCOLS.items():
            for path in paths:
                self.assertIn(path.encode(), files[f"LICENSES/{name}/{Path(path).name}.txt"])
        self.assertIn(KERNEL.encode(), files["README.txt"])
        self.assertNotIn(str(self.base).encode(), files["BUILD.json"])
        self.assertIn(b"14.3.0", files["SOURCES.txt"])
        self.assertIn(b"libgcc from GCC 15.1.2 (GPL-3.0-or-later WITH GCC-exception-3.1)", files["SOURCES.txt"])
        self.assertIn(b"https://ftp.gnu.org/gnu/gcc/gcc-15.1.2/gcc-15.1.2.tar.xz", files["SOURCES.txt"])
        self.assertIn(b"source not included", files["SOURCES.txt"])
        self.assertNotIn(b"complete source", files["README.txt"])
        self.assertIn(b"libgcc", files["README.txt"])
        self.assertEqual(json.loads(files["BUILD.json"])["compiler_runtime"]["version"], "15.1.2")
        self.assertEqual(json.loads(files["BUILD.json"])["qemu_version"], "10.2.0")
        for name in release.NOTICES:
            self.assertEqual(files[f"LICENSES/{name}/NOTICES"], (ROOT / "ports" / name / "NOTICES").read_bytes())
        for pin in self.records.values():
            self.assertIn(pin["sha256"].encode(), files["SOURCES.txt"])

    def test_a_native_image_names_no_wayland_source(self):
        self.build_record(compositor="window-compositor", desktop="native")
        with zipfile.ZipFile(self.package()) as archive:
            top = f"{release.PREFIX}-x86_64/"
            files = {name.removeprefix(top): archive.read(name) for name in archive.namelist()}
        record = json.loads(files["BUILD.json"])
        self.assertEqual((record["protocols"], set(record["inputs"]) - records.SHARED_INPUTS), ({}, {"window-compositor"}))
        unused = {name for name in records.WAYLAND_PORTS if name not in record["seed"]["sources"]["ports"]}
        self.assertTrue(unused)
        self.assertFalse(unused & set(record["pins"]))
        self.assertFalse(unused & {name.split("/")[1] for name in files if "/" in name})
        if "xkeyboard-config" in unused:
            self.assertNotIn(b"BSD-labelled", files["SOURCES.txt"])
        self.assertIn(b"harfbuzz", files["SOURCES.txt"])
        with patch.object(release, "git_archive", return_value=b"export"):
            self.sources()
        with tarfile.open(self.base / f"out/{release.PREFIX}-sources.tar") as archive:
            members = {name.split("/")[-1] for name in archive.getnames()}
        self.assertFalse({self.records[name]["archive"] for name in unused} & members)
        self.assertTrue({"vim-9.2.1617.tar.gz", "ncurses-6.5.tar.gz"} <= members)

    def test_one_backend_in_an_image(self):
        for change, message in (
                ({"compositor": "window-compositor"}, "different backends"),
                ({"desktop": "native"}, "different backends"),
                ({"compositor": "window-compositor", "desktop": "native", "services": "wayland"}, "product desktop root")):
            with self.subTest(change=change), self.assertRaisesRegex(SystemExit, message):
                self.build_record(**change)
        with self.assertRaisesRegex(SystemExit, "incomplete"):
            records.backend([*records.SHARED_INPUTS, "compositor", "window-compositor"])

    def test_runtime_must_match_across_inputs_and_have_a_valid_source(self):
        for version in ("14.2.0", "", "14.2.0/local"):
            with self.subTest(version=version), self.assertRaisesRegex(SystemExit, "GCC toolchain"):
                self.build_record(versions={"net-services": version})
        record = json.loads(self.record.read_bytes())
        record["compiler_runtime"]["url"] = "wrong"
        self.record.write_bytes(release.encoded(record))
        with self.assertRaisesRegex(SystemExit, "compiler runtime"):
            self.package()

    def test_wrong_record_images_revisions_and_sdk_fail_both_commands(self):
        original = self.record.read_bytes()
        for field, wrong in (("mode", "debug"), ("arch", "arm32"), ("profile", "maintenance"),
                             ("pins", {}), ("protocols", {}), ("sdk", {}), ("version", "0"),
                             ("inputs", {}), ("source_date_epoch", 0)):
            self.record.write_text(json.dumps(json.loads(original) | {field: wrong}))
            for action in (self.package, self.sources):
                with self.subTest(field=field), self.assertRaises(SystemExit):
                    action()
        self.record.write_bytes(original)
        for option, value in (("--kernel", self.base / "rootfs.product.img"), ("--rootfs", self.base / "distro/kernel.bin"),
                              ("--os-commit", KERNEL), ("--kernel-commit", SYSTEM)):
            for action in (lambda: self.package("x86_64", "out", option, value), lambda: self.sources(option, value)):
                with self.assertRaises(SystemExit):
                    action()
        (self.sdk / "manifest.json").write_text("new sdk")
        for action in (self.package, self.sources):
            with self.assertRaisesRegex(SystemExit, "SDK"):
                action()
        self.assertFalse((self.base / "out").exists())

    def test_a_renamed_image_still_cannot_contain_a_build_path(self):
        for key, name, prefix in (("kernel.bin", "distro/kernel.bin", str(self.base / "desktop-apps/work/src")),
                                  ("disk.img", "rootfs.product.img", f"{self.mapped}/lib/gui/report.c")):
            path = self.base / name
            original = path.read_bytes()
            path.write_bytes(original + prefix.encode())
            record = json.loads(self.record.read_bytes())
            record["images"][key] = release.digest(path)
            self.record.write_text(json.dumps(record))
            with self.assertRaisesRegex(SystemExit, "build directory"):
                self.package()
            path.write_bytes(original)
            self.build_record()

    def test_vim_examples_only_in_the_disk(self):
        for literal in (b"/home/wiki/Configuration#%E5%8C%85%E5%90%AB\n", b"C:/bar directory,", br"g:\)\=\h\w*"):
            release.check_paths("disk.img", b" " + literal)
            with self.assertRaisesRegex(SystemExit, "kernel.bin"):
                release.check_paths("kernel.bin", b" " + literal)
        for path in (b"/home/wiki/build", b"C:/bar/build", br"g:\build"):
            with self.assertRaisesRegex(SystemExit, "disk.img"):
                release.check_paths("disk.img", path)
        # A pointer to 0x402f3a58 in a table.
        release.check_paths("git.oap", b"\0\0\0\0\x58\x3a\x2f\x40\0\0\0\0")

    def test_guest_literals_do_not_admit_host_paths(self):
        release.check_paths("kernel.bin", b"/home/user\0")
        release.check_paths("disk.img", b"/home/\0" b"/home/notes.txt\0")
        release.check_paths("disk.img", b"/home/live\0/media/\0/media/.changes\0/media/%s\0/media/usb0.")
        for path in (b"/home/live/src\0", b"/media/data1/src\0"):
            with self.assertRaisesRegex(SystemExit, "disk.img"):
                release.check_paths("disk.img", path)
        for prefix in ("/home/", "/media/", "/Users/", "C:" + "\\", "d:" + "/"):
            for name in ("kernel.bin", "disk.img", "BUILD.json", "LICENSES/test"):
                with self.subTest(name=name, prefix=prefix), self.assertRaisesRegex(SystemExit, name):
                    release.check_paths(name, b"\0" + prefix.encode() + b"user/build/libgcc.c\0")
        with self.assertRaisesRegex(SystemExit, "kernel.bin"):
            release.check_paths("kernel.bin", b"/home/user" + b"/src\0")
        with self.assertRaisesRegex(SystemExit, "disk.img"):
            release.check_paths("disk.img", b"/home/notes.txt" + b"/src\0")
        with self.assertRaisesRegex(SystemExit, "README"):
            release.check_paths("README", os.fsencode(ROOT))

    def test_package_checks_generated_files_and_archive_bytes(self):
        with self.assertRaisesRegex(SystemExit, "QEMU version"):
            self.package("x86_64", "out", "--qemu-version", f"10.2 at {self.mapped}/qemu")
        with patch.object(release, "start_sh", return_value="/Users/" + "builder/src"), \
                self.assertRaisesRegex(SystemExit, "start.sh"):
            self.package()
        notices = release.licences(self.archives, self.records)
        with patch.object(release, "licences", return_value={**notices, "upstream": b"/media/" + b"worker/file"}), \
                self.assertRaisesRegex(SystemExit, "LICENSES/upstream"):
            self.package()
        self.assertEqual(list((self.base / "out").iterdir()), [])
        made = self.package()
        with zipfile.ZipFile(made, "a") as archive:
            archive.comment = b"/home/" + b"build/work"
        with self.assertRaisesRegex(SystemExit, "zip contains"):
            release.verify_package(made, {}, {})

    def test_compressed_bytes_are_not_read_as_text(self):
        # Like two packages of alpha 1: a drive letter in deflated data.
        chance = b'\xa2\tM:/Lab"\xc53'
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "package.zip"
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr("one", chance)
                archive.writestr("two", b"plain" * 100, compress_type=zipfile.ZIP_DEFLATED)
            with self.assertRaises(SystemExit):
                release.check_paths(path.name, path.read_bytes())
            metadata = release.zip_metadata(path)
            self.assertEqual(len(metadata), path.stat().st_size)
            release.check_paths(path.name, metadata)
            for change in ("name", "comment"):
                with self.subTest(change=change):
                    with zipfile.ZipFile(path, "w") as archive:
                        archive.writestr("/home/user/build" if change == "name" else "one", b"text")
                        archive.comment = b"/home/user/build" if change == "comment" else b""
                    with self.assertRaises(SystemExit):
                        release.check_paths(path.name, release.zip_metadata(path))

    def test_source_archive_rejects_host_paths_in_repository_exports(self):
        release.check_paths("sources.tar", b"/home/user/work /media/Guest", source=True)
        for path in (f"{self.mapped}/src".encode(), os.fsencode(Path.home() / "src"), os.fsencode(ROOT)):
            with patch.object(release, "git_archive", return_value=path), self.assertRaisesRegex(SystemExit, "tar contains"):
                self.sources()
        self.assertEqual(list((self.base / "out").iterdir()), [])

    def test_checksums_reject_a_matching_but_leaking_image(self):
        made = self.package()
        (made.parent / f"{release.PREFIX}-sources.tar").touch()
        with zipfile.ZipFile(made) as archive:
            members = {entry: archive.read(entry) for entry in archive.infolist()}
        entries = {Path(entry.filename).name: entry for entry in members}
        members[entries["kernel.bin"]] += b"\0-I" + b"Z:" + b"\\src\\build\0"
        record = json.loads(members[entries["BUILD.json"]])
        record["images"]["kernel.bin"] = release.sha(members[entries["kernel.bin"]])
        members[entries["BUILD.json"]] = release.encoded(record)
        with zipfile.ZipFile(made, "w") as archive:
            for entry, data in members.items():
                archive.writestr(entry, data)
        with patch.object(release, "source_files"), patch.object(release, "verify_sources"), \
                self.assertRaisesRegex(SystemExit, "kernel.bin contains"):
            release.sums(made.parent, ROOT, self.archives, ["x86_64"])
        self.assertFalse((made.parent / "SHA256SUMS").exists())

    @unittest.skipUnless(os.environ.get("RELEASE_ARCHIVES"), "needs pinned Python and zlib archives")
    def test_python_sources_and_notices(self):
        from test_package_manager import build_repo
        import package_seed
        import ports
        descriptors = ports.load()
        for name in ("python", "zlib"):
            self.records[name] = descriptors[name]
            archive = self.records[name]["archive"]
            (self.archives / archive).symlink_to(Path(os.environ["RELEASE_ARCHIVES"]).resolve() / archive)
        notices = release.licences(self.archives, {name: self.records[name] for name in ("python", "zlib")})
        files = {"share/licenses/python/" + leaf: notices[name] for name, leaf in package_seed.PYTHON_NOTICES.items()}
        version = descriptors["python"]["version"]
        repo = build_repo(self.base / "python", bytes(range(32)), 1, {version: {"files": files}}, "python")
        package = repo / f"python-{version}.oap"
        item = producer(package, "python", "zlib")
        record = json.loads(self.record.read_bytes())
        seed = record["seed"]
        catalogue = seed["sources"]["catalogue"]
        catalogue["packages"] = {package.name: item}
        seed.update(package_seed.inspect(repo, [package_seed.oap.public_key(bytes(range(32))).hex()],
                                         "x86_64", catalogue))
        seed.pop("build_roots")
        seed["catalogue_sha256"] = release.sha(release.encoded(seed["sources"]["catalogue"]))
        record["pins"] = release.pins(seed["sources"]["ports"])
        self.record.write_text(json.dumps(record))
        made = self.package()
        with zipfile.ZipFile(made) as archive:
            combined = archive.read(f"{made.stem}/LICENSES/packages/{package.name}.txt")
            for name in package_seed.PYTHON_NOTICES:
                self.assertIn(notices[name], combined)
        with patch.object(release, "git_archive", return_value=b"export"):
            self.sources()
        source = made.parent / f"{release.PREFIX}-sources.tar"
        with tarfile.open(source) as archive:
            for name in ("python", "zlib"):
                pin = descriptors[name]
                data = archive.extractfile(f"{source.stem}/ports/{pin['archive']}").read()
                self.assertEqual(release.sha(data), pin["sha256"])
        notices = release.licences(self.archives, record["pins"])
        notices["zlib/LICENSE"] = b"unrelated"
        with self.assertRaisesRegex(SystemExit, "package notice"):
            release.package_notices(seed["sources"]["catalogue"], notices)

    def test_pace_release_needs_vendored_notices_and_root_policy(self):
        import package_seed
        import ports
        records = {name: ports.load()[name] for name in ("pace", "cacert")}
        for name, pin in records.items():
            path = self.archives / pin["archive"]
            if name == "cacert":
                path.write_bytes(b"root bundle")
            else:
                with tarfile.open(path, "w:gz") as tar:
                    for leaf in ("LICENSE", "src/crypto/vendor/bearssl/LICENSE.txt",
                                 "src/crypto/vendor/blake3/LICENSE-CC0", "src/gateway/content_hash.hpp"):
                        info = tarfile.TarInfo("PACE-1.3.11/" + leaf)
                        info.size = len(leaf)
                        tar.addfile(info, io.BytesIO(leaf.encode()))
            pin["sha256"] = release.digest(path)
        notices = release.licences(self.archives, records)
        self.assertEqual(notices["cacert/NOTICE"], (ROOT / "ports/cacert/NOTICE").read_bytes())
        for name in package_seed.PACE_NOTICES:
            if name.startswith("pace/"):
                self.assertTrue(notices[name].endswith(Path(name).name.encode()))

    def test_package_source_closure_and_record_mismatch(self):
        record = json.loads(self.record.read_bytes())
        extra = {"name": "library", "archive": "library.tar", "sha256": hashlib.sha256(b"lib").hexdigest()}
        (self.archives / extra["archive"]).write_bytes(b"lib")
        with patch.object(release, "git_archive", return_value=b"export"):
            sources = release.source_files(record["commits"], ROOT, self.archives,
                                           {**record["pins"], "library": extra})
            self.assertEqual(sources["ports/library.tar"], b"lib")
            (self.archives / extra["archive"]).write_bytes(b"changed")
            with self.assertRaisesRegex(SystemExit, "source pin"):
                release.source_files(record["commits"], ROOT, self.archives, {"library": extra})
        record["seed"]["sources"]["inputs"] = {}
        self.record.write_text(json.dumps(record))
        with self.assertRaisesRegex(SystemExit, "source inventory"):
            self.package()

    def test_catalogue_cannot_drop_a_package_with_shared_sources(self):
        record = json.loads(self.record.read_bytes())
        del record["seed"]["sources"]["catalogue"]["packages"]["greet-1.0.oap"]
        self.record.write_text(json.dumps(record))
        with self.assertRaisesRegex(SystemExit, "source inventory"):
            self.package()

    def test_record_requires_pinned_packages_and_seed(self):
        with self.assertRaisesRegex(SystemExit, "after staging"):
            self.build_record(changed=True)
        with self.assertRaisesRegex(SystemExit, "incomplete product inputs"):
            self.build_record(packages=False)
        binary = self.base / "rootfs-product/bin/pkg"
        saved = binary.read_bytes()
        binary.unlink()
        with self.assertRaisesRegex(SystemExit, "package inventory"):
            self.build_record()
        binary.write_bytes(saved)
        binary.chmod(0o755)
        self.build_record(packages=True)
        self.assertIn("packages", json.loads(self.record.read_bytes())["inputs"])
        self.package()

    def test_wrong_architecture_and_stale_archive_are_refused(self):
        with self.assertRaisesRegex(SystemExit, "architecture"):
            self.package("rv64")
        (self.base / "boot.product.okar").write_bytes(b"OKAR new")
        with self.assertRaisesRegex(SystemExit, "boot archive"):
            self.build_record()
        boot = self.base / "product-boot"
        (boot / "init").touch()
        self.embed(boot)
        with self.assertRaisesRegex(SystemExit, "boot archive"):
            self.build_record()

    def test_sdk_record_binds_the_export_and_refuses_conflicting_revisions(self):
        export = ("sdk-record", "--arch", "x86_64", "--sdk", self.sdk, "--kernel-repo", ROOT)
        with self.assertRaisesRegex(SystemExit, "revision"):
            self.run_tool(*export)
        records.validate_sdk.side_effect = None
        manifest = {"arch": "x86_64", "mode": "release", "abi_version": 100}
        records.validate_sdk.return_value = manifest
        with self.assertRaisesRegex(SystemExit, "missing SDK"):
            self.build_record()
        self.run_tool(*export)
        self.build_record()
        self.assertEqual(json.loads(self.record.read_bytes())["commits"]["kernel"], SYSTEM)
        manifest["kernel_commit"] = KERNEL
        with self.assertRaisesRegex(SystemExit, "conflicting"):
            self.package()
        del manifest["kernel_commit"]
        (self.sdk / "manifest.json").write_bytes(b"replacement")
        with self.assertRaisesRegex(SystemExit, "export"):
            self.package()

    def test_protocol_references_require_their_own_port_and_notice(self):
        record = json.loads(self.record.read_bytes())
        record["qemu_version"] = "10.2.0"
        for name in release.PROTOCOLS:
            record["pins"] = release.pins([name], backend="native")
            notices = release.licences(self.archives, record["pins"])
            files = release.package_files(record, notices)
            for port, paths in release.PROTOCOLS.items():
                for path in paths:
                    reference = f"LICENSES/{port}/{Path(path).name}.txt"
                    self.assertEqual(reference.encode() in files["SOURCES.txt"], port == name)
                    self.assertEqual(reference in files, port == name)
            del notices[f"{name}/{Path(release.PROTOCOLS[name][0]).name}.txt"]
            with self.assertRaisesRegex(SystemExit, "missing licence reference"):
                release.package_files(record, notices)

    def test_minimum_qemu_at_package_and_sums(self):
        for arch in release.ARCHES:
            major, minor = {"ppc": (10, 2), "loongarch64": (9, 1)}.get(arch, (8, 2))
            with self.subTest(arch=arch):
                release.check_qemu_version(arch, f"{major}.{minor}")
                release.check_qemu_version(arch, f"{major + 1}.0.0")
                with self.assertRaisesRegex(SystemExit, "QEMU version"):
                    release.check_qemu_version(arch, f"{major}.{minor - 1}.99")
        self.build_record("ppc")
        for version in ("8.2.2", "10.1.99", "10", "10.2.0rc1", "unknown"):
            with self.subTest(version=version), self.assertRaisesRegex(SystemExit, "QEMU version"):
                self.package("ppc", "out", "--qemu-version", version)
        made = self.package("ppc")
        (made.parent / f"{release.PREFIX}-sources.tar").touch()
        with zipfile.ZipFile(made) as archive:
            members = {entry: archive.read(entry) for entry in archive.infolist()}
        with zipfile.ZipFile(made, "w") as archive:
            for entry, data in members.items():
                if entry.filename.endswith(("/BUILD.json", "/README.txt")):
                    data = data.replace(b"10.2.0", b"8.2.2")
                archive.writestr(entry, data)
        with patch.object(release, "source_files"), patch.object(release, "verify_sources"), \
                self.assertRaisesRegex(SystemExit, "QEMU version"):
            release.sums(made.parent, ROOT, self.archives, ["ppc"])
        self.assertFalse((made.parent / "SHA256SUMS").exists())

    def test_package_requires_a_qualified_version(self):
        with self.assertRaisesRegex(SystemExit, "QEMU version"):
            self.package("x86_64", "out", "--qemu-version", " ")

    def test_the_scripts_start_the_tested_machine_on_every_architecture(self):
        from qemu_desktop import desktop_command
        for arch, qemu in release.ARCHES.items():
            with self.subTest(arch=arch):
                tested = desktop_command(Path("q"), arch, Path("kernel.bin"), Path("disk.img"), network="user", restart=True)
                at = tested.index("-display")
                del tested[at:at + 2]
                self.assertEqual(release.machine(arch, True)[1:], tested[1:])
                self.assertIn("rng-builtin,id=entropy0", tested)
                if arch in ("x86_64", "i386"):
                    self.assertIn("file=kernel.bin,format=raw,if=ide,snapshot=on", tested)
                script, batch = release.start_sh(arch), release.start_cmd(arch)
                self.assertEqual(subprocess.run(["sh", "-n"], input=script, text=True).returncode, 0)
                self.assertIn(f"QEMU=${{QEMU:-qemu-system-{qemu}}}", script)
                for network in (True, False):
                    self.assertIn(" ".join(release.machine(arch, network)[1:]), batch)
                for launcher, flag in ((script, "$sound"), (batch, "%sound%")):
                    bus = "device" if arch in ("arm32", "aarch64", "rv32", "rv64") else "pci"
                    self.assertIn(f"virtio-sound-{bus},audiodev=a0", launcher)
                    self.assertIn("out.frequency=48000,out.channels=2,out.format=s16", launcher)
                    self.assertIn("driver=none", launcher)
                    self.assertIn("-machine none -nodefaults", launcher)
                    for online in (True, False):
                        command = " ".join(release.machine(arch, online)[1:])
                        line, = [line for line in launcher.splitlines() if command in line and ("-netdev user," in line) == online]
                        self.assertEqual(flag in line, not online or arch not in ("rv32", "rv64"))
                self.assertNotIn("/dev/", (script + batch).replace("/dev/null", ""))
                self.assertNotIn("\r", script)
                self.assertNotIn("\n", batch.replace("\r\n", ""))
                for token in ("setlocal EnableExtensions DisableDelayedExpansion", 'pushd "%~dp0" || exit /b 1',
                              "popd", 'set "rc=%errorlevel%"', "exit /b %rc%", "-netdev help", "-display help",
                              "gtk sdl cocoa", "-display %display%", "goto old", "goto missing", "goto writable",
                              "goto graphical", "-snapshot", "Starting offline"):
                    self.assertIn(token, batch)
                self.assertNotIn("pause", batch)
                text = release.readme(arch, {"kernel": KERNEL, "os": SYSTEM}, "10.2.0")
                minimum = {"ppc": "10.2", "loongarch64": "9.1"}.get(arch, "8.2")
                self.assertIn(f"requires QEMU {minimum} or newer", text)
                self.assertIn("Windows PowerShell   .\\start.cmd", text)
                self.assertIn("Command Prompt       start.cmd", text)
                reserved = re.findall(r'OK_FIXED_USER\(\w+, "(\w+)"', (ROOT / "apps/login/system_users.def").read_text())
                self.assertIn(f"{', '.join(reserved[:-1])} and {reserved[-1]} are reserved", text)
                names = {row.split("\t")[0]: row.split("\t")[-1]
                         for row in (ROOT / "apps/gui/names/names.tsv").read_text().splitlines() if "\t" in row}
                for entry in (ROOT / "apps/gui/entries").glob("*.desktop"):
                    key = re.search(r"^NAME_KEY=(\w+)$", entry.read_text(), re.M)[1]
                    self.assertIn(names[key], " ".join(text.split()))
                ram = "2 GiB" if arch == "loongarch64" else "256 MiB" if arch in ("mips", "mips64", "ppc") else "512 MiB"
                for word in (ram, "sh ./start.sh", ".\\start.cmd", "sntp SERVER", "redacted", "several minutes"):
                    self.assertIn(word, text)

    def test_batch_probes_parse_files_after_a_single_expansion(self):
        # Model the two expansion boundaries that matter here, without invoking cmd.exe.
        qemu = r"C:\Emulators\%OS%\QEMU 10 & !\qemu.exe"
        env = {"QEMU": qemu, "OS": "Windows_NT", "probe": r"C:\A & B\%OS%\probe"}

        def expand(line):
            return re.sub(r"%([a-zA-Z]+)%", lambda m: env.get(m[1], m[0]), line)

        for arch, minimum in (("ppc", (10, 2)), ("loongarch64", (9, 1)), ("i386", (8, 2))):
            lines = release.start_cmd(arch).splitlines()
            probes = [expand(line) for line in lines if line.startswith('"%QEMU%"')]
            self.assertEqual(len(probes), 7)
            self.assertTrue(all(line.startswith(f'"{qemu}" ') for line in probes))
            reads = [line for line in lines if line.startswith("for /f")]
            self.assertEqual(len(reads), 3)
            for line, probe, option in zip(reads, [probes[0], probes[1], probes[4]], ("--version", "-display help", "-netdev help")):
                self.assertIn("usebackq", line)
                self.assertNotIn("%QEMU%", line)
                path = re.search(r'in \("([^"]+)"\)', expand(line))[1]
                self.assertTrue(probe.startswith(f'"{qemu}" {option} >"{path}" 2>&1'))
            self.assertIn("tokens=1-5 delims=. ", reads[0])
            self.assertIn('if "%%A %%B %%C"=="QEMU emulator version"', reads[0])
            self.assertIn("if not defined major goto old", lines)
            self.assertIn("if not defined minor goto old", lines)
            script = "\n".join(lines)
            fields = re.findall(r'set "(?:major|minor)=%%([A-E])"', script)
            limits = re.search(r"if %major% LSS (\d+) goto old\nif %major% EQU \1 if %minor% LSS (\d+) goto old", script)
            major, minor = minimum
            for version, allowed in (((major - 1, 9), False), ((major, minor - 1), False),
                                     (minimum, True), ((major + 1, 0), True)):
                banner = f"QEMU emulator version {version[0]}.{version[1]}.0 (host)"
                tokens = dict(zip("ABCDE", re.split(r"[. ]+", banner)))
                parsed = tuple(int(tokens[key]) for key in fields)
                self.assertEqual(parsed >= tuple(map(int, limits.groups())), allowed)
            self.assertIn('if "%~1"=="-snapshot" goto display', lines)
            self.assertIn('if "%%B"=="user" goto online', reads[2])
            for network, backend in (("user", "gtk"), ("socket", "sdl"), ("user", "cocoa")):
                self.assertIn(backend, re.search(r"%%B in \(([^)]+)\)", reads[1])[1].split())
                online = network == "user"
                branch = lines.index(":online") + 1 if online else lines.index(":offline") + 2
                machine = " ".join(release.machine(arch, online)[1:])
                self.assertEqual(expand(lines[branch]), f'"{qemu}" -display %display% {machine} %sound% %*')
                self.assertEqual(lines[branch + 1:branch + 3], ['set "rc=%errorlevel%"', "goto done"])
            self.assertIn('mkdir "%probe%" || goto tempfailed', lines)
            self.assertIn("|| goto missing", probes[0])
            for failure in ("missing", "old", "images", "writable", "graphical"):
                self.assertIn(lines[lines.index(":" + failure) + 2], ("goto done", ":done"))
            self.assertLess(lines.index(":done"), lines.index('del /q "%probe%\\*" >nul 2>&1'))
            self.assertLess(lines.index('rd "%probe%"'), lines.index(":tempfailed"))
            self.assertLess(lines.index('rd "%probe%"'), lines.index("popd"))

    def test_start_sh_probes_and_preserves_arguments_and_status(self):
        work = self.base / "with space,中文\n"
        work.mkdir()
        script = work / "start.sh"
        script.write_text(release.start_sh("ppc"))
        qemu = work / "test qemu"
        qemu.write_text("""#!/bin/sh
case "$1" in
--version) echo "QEMU emulator version $VERSION (build)"; exit ;;
-display) if [ "$2" = help ]; then echo Available; echo "$BACKEND" >&2; exit; fi ;;
-device) echo 'name "'$DEVICE'", bus PCI' ; exit ;;
-audiodev) echo "$AUDIO"; exit ;;
-machine) exit "$INIT" ;;
-netdev) echo Available; echo "$NETWORK" >&2; exit ;;
esac
pwd
printf '<%s>\\n' "$@"
exit 37
""")
        qemu.chmod(0o755)

        def run(*args, shell="sh", **env):
            settings = {"PATH": "/usr/bin:/bin", "QEMU": str(qemu), "VERSION": "10.2.0", "BACKEND": "gtk",
                        "NETWORK": "user", **env}
            return subprocess.run([shell, str(script), *args], env=settings, capture_output=True, text=True)

        self.assertIn("Cannot read", run().stderr)
        for file in ("disk.img", "kernel.bin"):
            (work / file).touch()
        self.assertIn("Cannot run", run(QEMU=str(work / "absent")).stderr)
        self.assertIn("too old", run(VERSION="10.1.9").stderr)
        self.assertIn("identify", run(VERSION="unknown").stderr)
        self.assertIn("graphical", run(BACKEND="vnc").stderr)
        for shell in ("sh", "bash"):
            for backend, network in (("gtk", "user"), ("sdl", "socket"), ("cocoa", "user")):
                done = run("-extra", "a b", shell=shell, BACKEND=backend, NETWORK=network)
                self.assertEqual(done.returncode, 37, done.stderr)
                self.assertTrue(done.stdout.startswith(str(work) + "\n"))
                self.assertIn(f"<-display>\n<{backend}>", done.stdout)
                self.assertEqual("user,id=net0" in done.stdout, network == "user")
                self.assertEqual("offline" in done.stderr, network != "user")
                self.assertTrue(done.stdout.endswith("<-extra>\n<a b>\n"))
        sound = dict(DEVICE="virtio-sound-pci", AUDIO="sdl", INIT="0")
        self.assertIn("<sdl,id=a0,", run(**sound).stdout)
        for change in ({"INIT": "1"}, {"AUDIO": "wav"}):
            self.assertIn("<none,id=a0,", run(**(sound | change)).stdout)
        self.assertNotIn("virtio-sound", run().stdout)
        script.write_text(release.start_sh("rv64"))
        sound["DEVICE"] = "virtio-sound-device"
        self.assertNotIn("virtio-sound", run(**sound).stdout)
        offline = run(OK_OFFLINE="1", **sound)
        self.assertIn("virtio-sound-device,audiodev=a0", offline.stdout)
        self.assertNotIn("user,id=net0", offline.stdout)
        (work / "disk.img").chmod(0o444)
        if not os.access(work / "disk.img", os.W_OK):
            self.assertIn("writable", run().stderr)
        self.assertIn("<-snapshot>", run("-snapshot").stdout)

    def test_processor_option_is_profile_specific(self):
        work = self.base / "launch"
        work.mkdir()
        for file in ("kernel.bin", "disk.img"):
            (work / file).touch()
        script = work / "start.sh"
        qemu = work / "qemu"
        qemu.write_text("""#!/bin/sh
case "$1:$2" in
--version:) echo "QEMU emulator version 10.2.0" ;;
-display:help) echo gtk ;;
-netdev:help) echo "$NETWORK" ;;
*) printf '%s\\n' "$@" ;;
esac
""")
        qemu.chmod(0o755)

        def run(*args, network="user"):
            return subprocess.run(["sh", str(script), *args], capture_output=True, text=True,
                                  env={"PATH": "/usr/bin:/bin", "QEMU": str(qemu), "NETWORK": network})

        for arch in release.ARCHES:
            script.write_text(release.start_sh(arch))
            batch = release.start_cmd(arch)
            multiple = arch in ("aarch64", "rv64", "x86_64")
            with self.subTest(arch=arch):
                default = run()
                self.assertEqual(default.returncode, 0, default.stderr)
                self.assertEqual(default.stdout.splitlines().count("-smp"), int(arch == "ppc"))
                self.assertIn('if "%~1"=="-smp" goto processors', batch)
                self.assertIn('if "%s"=="no" goto single' % ("yes" if multiple else "no"), batch)
                self.assertIn('for %%N in (1 2 4) do if "%~1"=="%%N" goto counted', batch)
                self.assertIn("start.cmd -smp 2" if multiple else "runs with one processor",
                              release.readme(arch, {"kernel": KERNEL, "os": SYSTEM}, "10.2.0"))
                for n in ("1", "2", "4"):
                    for network in ("user", "socket"):
                        extra = ["-snapshot", "-smp", n, "-name", "test machine"]
                        result = run(*extra, network=network)
                        if multiple:
                            self.assertEqual(result.returncode, 0, result.stderr)
                            machine = release.machine(arch, network == "user")[1:]
                            self.assertEqual(result.stdout.splitlines(), ["-display", "gtk", *machine, *extra])
                        else:
                            self.assertNotEqual(result.returncode, 0)
                for args in (("-smp",), ("-smp", "0"), ("-smp", "3"), ("-smp", "2,cores=2"),
                             ("--smp", "8"), ("-smp", "2", "-smp", "4")):
                    self.assertNotEqual(run(*args).returncode, 0)

    def test_every_archive_is_checked_even_with_a_local_notice(self):
        for name in ("pixman", "noto-sans", "noto-sans-mono-cjk", "unihan", "jieba", release.SOFTFP):
            broken = self.archives / self.records[name]["archive"]
            kept = broken.read_bytes()
            broken.write_bytes(kept + b"x")
            with self.subTest(name=name), self.assertRaisesRegex(SystemExit, "source pin"):
                self.package()
            broken.write_bytes(kept)

    def test_missing_licence_is_refused(self):
        broken = self.archives / self.records["pixman"]["archive"]
        with tarfile.open(broken, "w"):
            pass
        self.records["pixman"]["sha256"] = release.digest(broken)
        self.build_record()
        with self.assertRaisesRegex(SystemExit, "no licence.*pixman"):
            self.package()

    def test_interrupted_publication_leaves_no_final_zip_and_retry_works(self):
        with patch.object(zipfile.ZipFile, "writestr", side_effect=OSError("full")), self.assertRaises(SystemExit):
            self.package()
        self.assertEqual(list((self.base / "out").iterdir()), [])
        self.package()
        with self.assertRaises(SystemExit):
            self.package()

    @unittest.skipUnless(shutil.which("git"), "needs git")
    def test_sources_and_sums_cover_the_release(self):
        head = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
        if not head:
            self.skipTest("not a git checkout")
        records.revision.return_value = head
        records.validate_sdk.side_effect = lambda sdk, arch, mode: {"arch": arch, "mode": mode, "abi_version": 100,
                                                                    "kernel_commit": head}
        self.build_record("ppc")
        made = self.package("ppc")
        out = made.parent
        with self.assertRaisesRegex(SystemExit, "incomplete"):
            release.sums(out, ROOT, self.archives, ["ppc"])
        with patch.object(tarfile.TarFile, "addfile", side_effect=OSError("full")), self.assertRaises(SystemExit):
            self.sources()
        self.assertEqual(list(out.iterdir()), [made])
        self.sources()
        (out / f"{made.name}.bak").write_bytes(b"ignore")
        with self.assertRaisesRegex(SystemExit, "incomplete"):
            release.sums(out, ROOT, self.archives)
        self.run_tool("sums", "--archives", self.archives, "--kernel-repo", ROOT, "--arch", "ppc", "--out", out)
        with tarfile.open(out / f"{release.PREFIX}-sources.tar") as archive:
            names = {Path(name).name for name in archive.getnames()}
        self.assertEqual(names, {f"ObfuscationKernel-{head[:12]}.tar", f"ObfuscationOS-{head[:12]}.tar",
                                 *(record["archive"] for record in self.records.values())})
        self.assertTrue({"vim-9.2.1617.tar.gz", "ncurses-6.5.tar.gz"} <= names)
        self.assertEqual(len((out / "SHA256SUMS").read_text().splitlines()), 2)
        subprocess.run(["sha256sum", "-c", "--quiet", "SHA256SUMS"], cwd=out, check=True)
        for arch in release.ARCHES:
            if arch != "ppc":
                self.build_record(arch)
                self.package(arch)
        self.run_tool("sums", "--archives", self.archives, "--kernel-repo", ROOT, "--out", out)
        self.assertEqual(len((out / "SHA256SUMS").read_text().splitlines()), 11)
        subprocess.run(["sha256sum", "-c", "--quiet", "SHA256SUMS"], cwd=out, check=True)
        old = (out / "SHA256SUMS").read_bytes()
        with patch.object(release, "digest", side_effect=OSError("read error")), self.assertRaises(OSError):
            release.sums(out, ROOT, self.archives, ["ppc"])
        self.assertEqual((out / "SHA256SUMS").read_bytes(), old)
        # Damage a repository payload without touching its commit comment.
        source = out / f"{release.PREFIX}-sources.tar"
        payload = source.read_bytes()
        with tarfile.open(source) as archive:
            repo = archive.getmembers()[0]
            with tarfile.open(fileobj=archive.extractfile(repo)) as tree:
                pos = repo.offset_data + next(entry.offset_data for entry in tree if entry.isfile() and entry.size)
        source.write_bytes(payload[:pos] + bytes([payload[pos] ^ 1]) + payload[pos + 1:])
        with self.assertRaisesRegex(SystemExit, "source archive mismatch"):
            release.sums(out, ROOT, self.archives, ["ppc"])
        self.assertEqual((out / "SHA256SUMS").read_bytes(), old)

    def test_a_package_may_be_missing_from_some_profiles(self):
        musl, tcc = {"version": "1"}, {"version": "2"}
        self.assertEqual(release.closure([{"musl": musl}, {"musl": musl, "tcc": tcc}, {"musl": musl}]), {"musl": musl, "tcc": tcc})
        with self.assertRaisesRegex(SystemExit, "source closure: tcc"):
            release.closure([{"tcc": tcc}, {"musl": musl}, {"tcc": musl}])

    def test_sums_rebuilds_every_zip_member(self):
        made = self.package()
        (made.parent / f"{release.PREFIX}-sources.tar").touch()
        with zipfile.ZipFile(made) as archive:
            members = [(entry, archive.read(entry)) for entry in archive.infolist()]
        for target in ("LICENSES/busybox/COPYING", "LICENSES/wayland/NOTICES", "start.sh", "start.cmd",
                       "README.txt", "SOURCES.txt", "disk.img", "extra", "duplicate"):
            with self.subTest(target=target), zipfile.ZipFile(made, "w") as archive:
                for entry, data in members:
                    if entry.filename == f"{made.stem}/{target}":
                        if target.startswith("LICENSES"):
                            continue
                        data += b"old"
                    archive.writestr(entry, data)
                if target == "extra":
                    archive.writestr("extra", b"x")
                if target == "duplicate":
                    with self.assertWarns(UserWarning):
                        archive.writestr(*members[-1])
            with patch.object(release, "source_files"), patch.object(release, "verify_sources"), \
                    self.subTest(target=target), self.assertRaisesRegex(SystemExit, "ZIP"):
                release.sums(made.parent, ROOT, self.archives, ["x86_64"])
        self.assertFalse((made.parent / "SHA256SUMS").exists())

    def test_product_binds_both_image_stages(self):
        policy = records.image_inputs

        def admit(name, *_):
            owners = ("busybox",) if name == "busybox" else ("vim", "ncurses")
            return {"inputs": policy.inputs(name),
                    "sources": {self.records[k]["archive"]: self.records[k]["sha256"] for k in owners}}

        tools = {"version": "15.1.2", "tool_sha256": {"gcc": "d" * 64},
                 "kernel_pin": release.digest(self.sdk / "manifest.json")}
        with patch.object(policy, "admit_sdk", return_value=("c" * 64, tools)), \
                patch.object(policy, "admit_image", side_effect=admit), patch.object(policy, "verify_install") as verify:
            self.build_record(stages=True)
        self.assertEqual(verify.call_count, 2)
        record = json.loads(self.record.read_bytes())
        records.check_record(record, "x86_64")
        for name in ("busybox", "vim"):
            self.assertEqual(record["inputs"][name], "b" * 64)
            with patch.dict(record["image_stages"]["packages"][name], {"sources": {}}), \
                    self.assertRaisesRegex(SystemExit, "stage inputs changed"):
                records.check_record(record, "x86_64")

    def test_product_rechecks_builder_inputs(self):
        native = {"compositor": "window-compositor", "desktop": "native"}
        for name, original in self.inputs.items():
            with self.subTest(name=name), patch.dict(records.BUILDERS, {name: lambda: original | {"sources": {}}}), \
                    self.assertRaisesRegex(SystemExit, "stale"):
                self.build_record(**(native if name in ("native-desktop-apps", "window-compositor") else {}))

    def test_wayland_patches_are_build_inputs(self):
        for name in ("desktop-apps", "compositor"):
            for patch_name in release.pins()["wayland"]["build"]["patches"]:
                path = "ports/wayland/" + patch_name
                self.assertEqual(self.inputs[name]["sources"][path], release.digest(ROOT / path))


if __name__ == "__main__":
    unittest.main()
