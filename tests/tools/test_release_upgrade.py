"""Host power cuts on small journalled images. No guest execution is inferred here."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_release  # noqa: E402
import oap  # noqa: E402
import upgrade  # noqa: E402
from rootfs_policy import Ext4  # noqa: E402
from test_account_store import ACTIVE_A  # noqa: E402
from test_native_user_registry import record, registry  # noqa: E402


def file(root, name, contents, mode=0o644):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(contents)
    path.chmod(mode)
    return path


def image(folder, name, version):
    root = folder / name
    file(root, "init", version.encode(), 0o755)
    file(root, "bin/tool", b"tool " + version.encode(), 0o755)
    file(root, "etc/os-release", f"VERSION_ID={version}\n".encode())
    file(root, "etc/hosts", version.encode())
    file(root, "etc/accounts.db", b"OKACCOUNTS 1\nstate unconfigured\n", 0o600)
    (root / "rescue").mkdir()
    if version == upgrade.NEW:
        # New releases hold their mount points, an imported disk gets them from the kernel.
        (root / "sys").mkdir()
        (root / "proc").mkdir()
    if version == upgrade.OLD:
        file(root, "usr/share/gone/item", b"obsolete")
        file(root, "etc/obsolete", b"remove")
        file(root, "etc/users.db", registry(record(name=b"ann")))
        file(root, "home/ann/notes", "我的文档".encode())
        file(root, "home/ann/.config/okgui/settings.conf", b"locale = zh\n")
        file(root, "etc/okgui/settings.conf", b"locale = en\n")
        file(root, "var/pkg/serial", b"23\n")
        app = root / "var/pkg/store/greet/1.0/files"
        file(app, "bin/greet", b"#!/bin/sh\necho hello\n", 0o755)
        blob = oap.pack("greet", "1.0", "x86_64", "store", app, ["bin/greet"])
        repo = file(root, "var/pkg/repo/greet-1.0.oap", blob).parent
        secret = os.urandom(32)
        key = oap.public_key(secret)
        oap.write_index(repo, "x86_64", 23, secret)
        oap.verify_repo(repo, key)
        file(root, f"etc/pkg/keys/{oap.key_id(key)}.pub", oap.public_text(key).encode())
        header, rest = blob[len(oap.MAGIC):].split(b"\n", 1)
        file(root, "var/pkg/store/greet/1.0/info", rest[:int(header.split()[1])])
        (app.parent.parent / "cur").symlink_to("1.0")
        (root / "usr/pkg/bin").mkdir(parents=True)
        (root / "usr/pkg/bin/greet").symlink_to("../../../var/pkg/store/greet/cur/files/bin/greet")
    else:
        file(root, "usr/share/added/item", b"new")
        (root / "bin/extra").symlink_to("tool")
        file(root, "var/pkg/serial", b"1\n")
        file(root, "etc/pkg/keys/other.pub", b"other")
    disk = folder / f"{name}.img"
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/mkext4.py"), "--root", str(root),
                    "--out", str(disk), "--format", "journalled", "--size", "16M"], check=True, capture_output=True)
    return disk


def change(disk, commands):
    result = subprocess.run(["debugfs", "-w", "-f", "-", str(disk)], input=commands, cwd=disk.parent,
                            capture_output=True, check=True, text=True)
    if result.stderr.splitlines()[1:]:
        raise AssertionError(result.stderr)


def snapshot(disk):
    fs = Ext4(disk.read_bytes(), journalled=True)
    result = {}
    for path, number in fs.paths().items():
        info = fs.metadata(number)
        data = None if info["mode"] >> 12 == 4 else fs.contents(number)
        result[path] = (info["mode"], info["uid"], info["gid"], data)
    return result


@unittest.skipUnless(hasattr(os, "fork") and all(shutil.which(name) for name in ("mke2fs", "debugfs", "e2fsck")),
                     "needs POSIX and e2fsprogs")
class UpgradeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        root = Path(tmp.name)
        cls.fixture = root / "release"
        cls.fixture.mkdir()
        old = image(root, "source", upgrade.OLD)
        base = dict(upgrade.baseline(old.read_bytes()), arch="x86_64")
        file(root, "local", b"local")
        file(root, "active", ACTIVE_A)
        change(old, """rm /etc/accounts.db
write active /etc/accounts.db
set_inode_field /etc/accounts.db mode 0100600
set_inode_field /home/ann uid 1000
set_inode_field /home/ann gid 1000
set_inode_field /home/ann mode 040700
rm /etc/hosts
write local /etc/hosts
set_inode_field /etc/hosts mode 0100600
set_inode_field /etc/users.db mode 0100600
set_inode_field /home/ann/notes uid 1000
set_inode_field /home/ann/notes gid 1000
""")
        cls.before = snapshot(old)
        cls.original = upgrade.digest(old)
        old.rename(cls.fixture / "alpha2.img")
        image(root, "fresh", upgrade.NEW).rename(cls.fixture / "disk.img")
        file(cls.fixture, "kernel.bin", b"new kernel")
        images = {name: upgrade.digest(cls.fixture / name) for name in ("kernel.bin", "disk.img")}
        record = dict(arch="x86_64", images=images, version=upgrade.NEW)
        file(root, "config/upgrade/x86_64.json", upgrade.encode(base))
        with patch.object(build_release, "UPGRADE_BASES", root / "config/upgrade"):
            files = build_release.upgrade_files(record, (cls.fixture / "disk.img").read_bytes())
        for name, data in files.items():
            build_release.check_paths(name, data)
            file(cls.fixture, name, data)
        cls.pin = upgrade.sha(files["SYSTEM.json"])
        file(cls.fixture, "start.sh", build_release.start_sh("x86_64", cls.pin).encode())

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name) / "new release"
        shutil.copytree(self.fixture, self.folder)
        self.old = self.folder / "alpha2.img"

    def prepare(self):
        return upgrade.prepare(self.folder, "x86_64", self.pin)

    def check_upgrade(self, active):
        current = snapshot(active / "disk.img")
        for path, data in self.before.items():
            if path.startswith(("/home/", "/var/", "/etc/pkg/", "/etc/okgui/", "/usr/pkg/")) or path in (
                    "/etc/accounts.db", "/etc/users.db", "/etc/hosts"):
                self.assertEqual(data, current[path], path)
        self.assertNotIn("/etc/pkg/keys/other.pub", current)
        self.assertNotIn("/usr/share/gone", current)
        self.assertNotIn("/etc/obsolete", current)
        self.assertEqual(current["/etc/hosts.new"][-1], upgrade.NEW.encode())
        self.assertEqual(current["/usr/share/added/item"][-1], b"new")
        self.assertEqual(current["/bin/extra"][-1], b"tool")
        self.assertEqual(current["/init"][-1], upgrade.NEW.encode())
        self.assertEqual(upgrade.digest(active.parent / "alpha2.img"), self.original)

    def test_cuts(self):
        for point in upgrade.CUTS:
            with self.subTest(point=point), tempfile.TemporaryDirectory() as directory:
                work = Path(directory) / "release"
                shutil.copytree(self.fixture, work)
                pid = os.fork()
                if not pid:
                    try:
                        upgrade.prepare(work, "x86_64", self.pin, lambda step: os._exit(77) if step == point else None)
                    finally:
                        os._exit(1)
                self.assertEqual(os.waitpid(pid, 0)[1], 77 << 8)
                self.assertEqual(upgrade.digest(work / "alpha2.img"), self.original)
                self.assertEqual((work / "upgraded").exists(), point in ("renamed", "published"))
                self.check_upgrade(upgrade.prepare(work, "x86_64", self.pin))

    def test_launcher_and_retry(self):
        qemu = file(self.folder, "qemu", b"""#!/bin/sh
case "$1" in
--version) echo 'QEMU emulator version 10.2.0' ;;
-display) if [ "$2" = help ]; then echo gtk; else pwd; fi ;;
esac
""", 0o755)

        def start():
            return subprocess.run(["sh", str(self.folder / "start.sh")], capture_output=True, text=True,
                                  env=dict(os.environ, QEMU=str(qemu)))

        launched = start()
        self.assertEqual(launched.returncode, 0, launched.stderr)
        self.assertIn("正在升级", launched.stdout)
        active = self.folder / "upgraded"
        self.assertEqual(launched.stdout.splitlines()[-1], str(active))
        self.check_upgrade(active)
        change(active / "disk.img", "set_inode_field /home/ann/notes mode 0100600\n")
        before = upgrade.digest(active / "disk.img")
        self.assertEqual(start().returncode, 0)
        self.assertEqual(upgrade.digest(active / "disk.img"), before)
        # A changed system file and a journal that waits for the guest do not stop later starts.
        change(active / "disk.img", "rm /bin/tool\nfeature needs_recovery\n")
        self.assertEqual(start().returncode, 0)
        with (active / "kernel.bin").open("ab") as stream:
            stream.write(b"!")
        self.assertNotEqual(start().returncode, 0)
        self.assertEqual(upgrade.digest(active.parent / "alpha2.img"), self.original)

    def test_missing_defaults_and_retired_local_files(self):
        file(self.folder, "personal", b"keep")
        change(self.old, "rm /etc/hosts\nrm /etc/obsolete\nwrite personal /etc/obsolete\n")
        current = snapshot(self.prepare() / "disk.img")
        self.assertNotIn("/etc/hosts", current)
        self.assertEqual(current["/etc/hosts.new"][-1], upgrade.NEW.encode())
        self.assertEqual(current["/etc/obsolete"][-1], b"keep")

    def test_publish_failure(self):
        with patch.object(upgrade, "sync", side_effect=OSError("write failed")), self.assertRaises(OSError):
            self.prepare()
        self.assertFalse((self.folder / "upgraded").exists())
        self.assertEqual(upgrade.digest(self.old), self.original)

    def test_reject_mismatch(self):
        with self.assertRaisesRegex(ValueError, "unsupported upgrade"):
            upgrade.prepare(self.folder, "arm32", self.pin)
        for name in ("disk.img", "kernel.bin", "SYSTEM.json"):
            with self.subTest(name=name):
                item = self.folder / name
                with item.open("ab") as stream:
                    stream.write(b"!")
                with self.assertRaisesRegex(ValueError, "hash mismatch|fresh alpha"):
                    self.prepare()
                shutil.copyfile(self.fixture / name, item)
        self.assertFalse((self.folder / "upgraded").exists())

    def test_refuse_collisions_and_unknown_formats(self):
        file(self.folder, "bad", b"OKUSERS 99\n")
        file(self.folder, "future", b"VERSION_ID=0.1.0-alpha.4\n")
        for commands in ("rm /etc/os-release\nwrite future /etc/os-release",
                         "write bad /etc/hosts.new", "rm /bin/tool", "write bad /var/pkg/txn",
                         "rm /etc/users.db\nwrite bad /etc/users.db\nset_inode_field /etc/users.db mode 0100600",
                         "symlink /etc/.users.next /init"):
            with self.subTest(commands=commands):
                shutil.copyfile(self.fixture / "alpha2.img", self.old)
                change(self.old, commands + "\n")
                before = upgrade.digest(self.old)
                with self.assertRaises(ValueError):
                    self.prepare()
                self.assertEqual(upgrade.digest(self.old), before)
                self.assertFalse((self.folder / "upgraded").exists())
