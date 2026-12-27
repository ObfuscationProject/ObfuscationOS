"""The files of a release (tools/build_release.py). No QEMU runs here."""
import hashlib
import io
import json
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
import build_release as release  # noqa: E402

KERNEL, SYSTEM = "a" * 40, "b" * 40


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.base = Path(directory.name)
        self.archives = self.base / "archives"
        self.archives.mkdir()
        self.records = {}
        for name in release.PORTS:
            record = json.loads((ROOT / "ports" / name / "port.json").read_text())
            data = io.BytesIO()
            with tarfile.open(fileobj=data, mode="w") as archive:
                entry = tarfile.TarInfo(f"{name}-1/COPYING")
                text = f"licence of {name}".encode()
                entry.size = len(text)
                archive.addfile(entry, io.BytesIO(text))
            (self.archives / record["archive"]).write_bytes(data.getvalue())
            self.records[name] = record | {"sha256": hashlib.sha256(data.getvalue()).hexdigest()}
        patcher = patch.object(release, "port", self.records.__getitem__)
        patcher.start()
        self.addCleanup(patcher.stop)
        (self.base / "kernel").write_bytes(b"kernel" * 100)
        (self.base / "disk").write_bytes(b"disk" * 1000)

    def run_tool(self, *arguments):
        with patch.object(sys, "argv", ["build_release", *map(str, arguments)]):
            return release.main()

    def package(self, arch, out):
        self.run_tool("package", "--arch", arch, "--kernel", self.base / "kernel", "--rootfs", self.base / "disk",
                      "--qemu-version", "10.2.0", "--archives", self.archives, "--kernel-commit", KERNEL,
                      "--os-commit", SYSTEM, "--out", self.base / out)
        return self.base / out / f"ObfuscationOS-{release.VERSION}-{arch}.zip"

    def test_a_package_holds_what_starting_and_the_licences_need(self):
        made = self.package("x86_64", "one")
        self.assertEqual(made.read_bytes(), self.package("x86_64", "two").read_bytes())
        top = f"ObfuscationOS-{release.VERSION}-x86_64/"
        with zipfile.ZipFile(made) as archive:
            files = {name.removeprefix(top): archive.read(name) for name in archive.namelist()}
            modes = {name.removeprefix(top): archive.getinfo(name).external_attr >> 16 & 0o777 for name in archive.namelist()}
        self.assertEqual({name for name in files if "/" not in name},
                         {"README.txt", "SOURCES.txt", "start.sh", "start.cmd", "kernel.bin", "disk.img"})
        self.assertEqual({name for name, mode in modes.items() if mode != 0o644}, {"start.sh"})
        self.assertEqual({name.split("/")[1] for name in files if "/" in name}, {"ObfuscationOS", *release.PORTS})
        self.assertEqual(files["LICENSES/musl/COPYING"], b"licence of musl")
        self.assertIn(KERNEL.encode(), files["README.txt"])
        for name in release.PORTS:
            self.assertIn(self.records[name]["sha256"].encode(), files["SOURCES.txt"])

    def test_the_scripts_start_the_tested_machine_on_every_architecture(self):
        from qemu_desktop import desktop_command
        for arch, qemu in release.ARCHES.items():
            with self.subTest(arch=arch):
                tested = desktop_command(Path("q"), arch, Path("kernel.bin"), Path("disk.img"), network="user", restart=True)
                differing = [item for item in release.machine(arch, True)[1:] if item not in tested]
                self.assertEqual(differing, ["rng-builtin,id=entropy0"])
                script, batch = release.start_sh(arch), release.start_cmd(arch)
                self.assertEqual(subprocess.run(["sh", "-n"], input=script, text=True).returncode, 0)
                self.assertIn(f"QEMU=${{QEMU:-qemu-system-{qemu}}}", script)
                self.assertIn(" ".join(release.machine(arch, True)[1:]), batch)
                self.assertNotIn("/dev/", (script + batch).replace("/dev/null", ""))

    def test_start_sh_leaves_the_network_out_when_qemu_has_none(self):
        work = self.base / "with space"
        work.mkdir()
        (work / "start.sh").write_text(release.start_sh("aarch64"))
        for has in (True, False):
            qemu = work / "qemu"
            qemu.write_text(f'#!/bin/sh\n[ "$2" = help ] && {{ echo Available; {"echo user" if has else ":"}; exit; }}\n'
                            'pwd; echo "$@"\n')
            qemu.chmod(0o755)
            done = subprocess.run(["sh", str(work / "start.sh"), "-extra"], env={"PATH": "/usr/bin:/bin", "QEMU": str(qemu)},
                                  stdout=subprocess.PIPE, text=True, check=True)
            self.assertIn(str(work), done.stdout)
            self.assertEqual("user,id=net0" in done.stdout, has)
            self.assertTrue(done.stdout.endswith("-extra\n"))

    def test_a_changed_archive_or_a_missing_licence_is_refused(self):
        broken = self.archives / self.records["pixman"]["archive"]
        kept = broken.read_bytes()
        broken.write_bytes(kept + b"x")
        with self.assertRaisesRegex(SystemExit, "pixman"):
            self.package("rv64", "out")
        data = io.BytesIO()
        tarfile.open(fileobj=data, mode="w").close()
        broken.write_bytes(data.getvalue())
        self.records["pixman"]["sha256"] = hashlib.sha256(data.getvalue()).hexdigest()
        with self.assertRaisesRegex(SystemExit, "no licence.*pixman"):
            self.package("rv64", "out")

    @unittest.skipUnless(shutil.which("git"), "needs git")
    def test_sources_and_sums_cover_the_release(self):
        self.package("ppc", "out")
        head = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
        if not head:
            self.skipTest("not a git checkout")
        self.run_tool("sources", "--archives", self.archives, "--kernel-repo", ROOT, "--kernel-commit", head,
                      "--os-commit", head, "--out", self.base / "out")
        self.run_tool("sums", "--out", self.base / "out")
        with tarfile.open(self.base / "out" / f"ObfuscationOS-{release.VERSION}-sources.tar") as archive:
            names = {Path(name).name for name in archive.getnames()}
        self.assertEqual(names, {f"ObfuscationKernel-{head[:12]}.tar", f"ObfuscationOS-{head[:12]}.tar",
                                 *(record["archive"] for record in self.records.values())})
        subprocess.run(["sha256sum", "-c", "--quiet", "SHA256SUMS"], cwd=self.base / "out", check=True)


if __name__ == "__main__":
    unittest.main()
