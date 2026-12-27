"""Failed image generation must not destroy an existing persistent disk."""
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

source = Path(__file__).resolve().parents[2] / 'tools/mkext4.py'
spec = importlib.util.spec_from_file_location('mkext4', source)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class Ext4PackagingTests(unittest.TestCase):
    def test_failed_generation_preserves_existing_image(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output = root / 'old.img'
            output.write_bytes(b'precious image')
            args = ['mkext4', '--root', str(root), '--out', str(output)]
            with patch('sys.argv', args), patch.object(module, 'require', side_effect=lambda name: name), \
                 patch.object(module.subprocess, 'check_call', side_effect=RuntimeError('mkfs failed')):
                with self.assertRaises(RuntimeError):
                    module.main()
            self.assertEqual(output.read_bytes(), b'precious image')

    def test_missing_root_is_rejected_before_touching_output(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output = root / 'old.img'
            output.write_bytes(b'precious image')
            with patch('sys.argv', ['mkext4', '--root', str(root / 'missing'), '--out', str(output)]):
                with self.assertRaises(SystemExit):
                    module.main()
            self.assertEqual(output.read_bytes(), b'precious image')


@unittest.skipUnless(all(__import__('shutil').which(t) for t in ('mke2fs', 'e2fsck', 'debugfs', 'dumpe2fs')),
                     'e2fsprogs required')
class JournalledImageTests(unittest.TestCase):
    """The default rootfs-ext4 format: durable profile with guest-root metadata."""

    def test_journalled_image_has_the_durable_features_and_root_metadata(self):
        import os
        import subprocess
        import sys
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            root = work / 'root'
            (root / 'bin').mkdir(parents=True)
            (root / 'etc').mkdir()
            (root / 'home').mkdir()
            (root / 'bin' / 'tool').write_bytes(b'\x7fELF tool')
            os.chmod(root / 'bin' / 'tool', 0o755)
            (root / 'etc' / 'motd').write_text('durable\n')
            os.symlink('motd', root / 'etc' / 'link')
            image = work / 'root.img'
            subprocess.run([sys.executable, '-B', str(source), '--root', str(root), '--out', str(image),
                            '--format', 'journalled'], check=True, capture_output=True)
            header = subprocess.run(['dumpe2fs', '-h', str(image)], check=True, capture_output=True,
                                    text=True).stdout
            features = header.split('Filesystem features:')[1].splitlines()[0].split()
            self.assertEqual(sorted(features), sorted(['has_journal', 'dir_index', 'filetype', 'extent',
                                                       'sparse_super', 'large_file', 'metadata_csum']))
            self.assertIn('Block size:               4096', header)
            subprocess.run(['e2fsck', '-fn', str(image)], check=True, capture_output=True)
            for path, mode in (('/bin/tool', '0755'), ('/etc/motd', '0644'), ('/home', '0700')):
                stat = subprocess.run(['debugfs', '-R', 'stat ' + path, str(image)], check=True,
                                      capture_output=True, text=True).stdout
                self.assertRegex(stat, r'Mode:\s+' + mode)
                self.assertRegex(stat, r'User:\s+0\s+Group:\s+0')
            dumped = subprocess.run(['debugfs', '-R', 'cat /etc/motd', str(image)], check=True,
                                    capture_output=True).stdout
            self.assertEqual(dumped, b'durable\n')

    def test_fixed_product_metadata_and_offline_report_switch(self):
        import os
        import shutil
        import subprocess
        import sys
        sys.path.insert(0, str(source.parents[1] / "scripts"))
        import desktop_session
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            root = work / "root"
            (root / "etc").mkdir(parents=True)
            (root / "etc/file").write_text("same")
            for i in (1, 2):
                os.utime(root / "etc/file", (i, i))
                subprocess.run([sys.executable, "-B", str(source), "--root", str(root), "--out", str(work / str(i)),
                                "--format", "journalled", "--identity", "product", "--source-date-epoch", "1767225600"],
                               check=True, capture_output=True)
            self.assertEqual((work / "1").read_bytes(), (work / "2").read_bytes())
            status = subprocess.check_output(["debugfs", "-R", "stat /etc/file", str(work / "1")])
            self.assertEqual(status.count(b"0x6955b900:00000000"), 4)
            disk = work / "copy"
            shutil.copy2(work / "1", disk)
            desktop_session.enable_reports(disk)
            self.assertNotEqual(disk.read_bytes(), (work / "1").read_bytes())
            self.assertEqual((work / "1").read_bytes(), (work / "2").read_bytes())
            subprocess.run(["e2fsck", "-fn", str(disk)], check=True, capture_output=True)

    def test_legacy_format_stays_nonjournalled(self):
        import subprocess
        import sys
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            root = work / 'root'
            (root / 'etc').mkdir(parents=True)
            (root / 'etc' / 'motd').write_text('legacy\n')
            image = work / 'root.img'
            subprocess.run([sys.executable, '-B', str(source), '--root', str(root), '--out', str(image),
                            '--format', 'legacy'], check=True, capture_output=True)
            header = subprocess.run(['dumpe2fs', '-h', str(image)], check=True, capture_output=True,
                                    text=True).stdout
            self.assertNotIn('has_journal', header)
            self.assertNotIn('metadata_csum', header)


class E2fsprogsAdmissionTests(unittest.TestCase):
    """A pinned host build is admitted only through its manifest hash."""

    def setUp(self):
        spec = importlib.util.spec_from_file_location('e2fsprogs', source.with_name('e2fsprogs.py'))
        self.tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.tool)

    def fake_build(self, root: Path) -> str:
        import hashlib
        import json
        (root / 'bin').mkdir(parents=True)
        (root / 'etc').mkdir()
        programs = {}
        for name in self.tool.PROGRAMS:
            (root / 'bin' / name).write_bytes(name.encode())
            programs[name] = {'path': 'bin/' + name, 'sha256': hashlib.sha256(name.encode()).hexdigest(),
                              'version': name + ' 1.47.2 (1-Jan-2025)'}
        (root / 'etc' / 'mke2fs.conf').write_text('[defaults]\n')
        port = self.tool.pin()
        manifest = {'schema': 1, 'status': 'built', 'version': '1.47.2', 'archive_sha256': port['sha256'],
                    'programs': programs,
                    'mke2fs_conf_sha256': hashlib.sha256(b'[defaults]\n').hexdigest()}
        (root / 'manifest.json').write_text(json.dumps(manifest))
        return hashlib.sha256((root / 'manifest.json').read_bytes()).hexdigest()

    def test_port_and_ledger_pin_the_same_archive(self):
        port = self.tool.pin()
        self.assertEqual(port['version'], '1.47.2')
        self.assertEqual(port['state'], 'planned')

    def test_admit_checks_manifest_and_programs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            digest = self.fake_build(root)
            admitted = self.tool.admit(root, digest)
            self.assertEqual(Path(admitted['mke2fs']), (root / 'bin/mke2fs').resolve())
            with self.assertRaises(ValueError):
                self.tool.admit(root, '0' * 64)
            (root / 'bin' / 'e2fsck').write_bytes(b'tampered')
            with self.assertRaises(ValueError):
                self.tool.admit(root, digest)
