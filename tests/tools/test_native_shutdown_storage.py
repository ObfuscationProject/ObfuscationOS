"""Actual OS storage callbacks with exported SDK types and hosted owner seams."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class NativeShutdownStorageTests(unittest.TestCase):
    def test_actual_storage_action_ownership_and_consumption_policy(self):
        self.assertTrue(os.environ.get('OK_TEST_KERNEL_SDK'),
                      'Set OK_TEST_KERNEL_SDK to an explicit exported SDK')
        sdk = Path(os.environ['OK_TEST_KERNEL_SDK']).resolve()
        for header in ('ok/core/shutdown_storage.hpp',):
            self.assertTrue((sdk / 'include' / header).is_file())
        with tempfile.TemporaryDirectory(prefix='native-storage-policy-') as directory:
            temporary = Path(directory)
            # Substitute only service boundaries. Status, power/ticket/barrier,
            # and architecture declarations come from the SDK.
            include = temporary / 'include/ok/fs'
            include.mkdir(parents=True)
            seam = ROOT / 'tests/hosted/native_shutdown_storage_seams.hpp'
            for header in ('vfs.hpp', 'ext4/layout.hpp', 'ext4_mounted_common_profile.hpp', 'fat_fs.hpp', 'devfs.hpp',
                           'sysfs.hpp', 'procfs.hpp'):
                (include / header).parent.mkdir(parents=True, exist_ok=True)
                (include / header).write_text(f'#include "{seam}"\n')
            driver = temporary / 'include/ok/driver'
            driver.mkdir()
            (driver / 'driver.hpp').write_text(f'#include "{seam}"\n')
            core = temporary / 'include/ok/core'
            core.mkdir()
            (core / 'module.hpp').write_text('namespace ok { struct ModuleImageInfo; namespace sched { using ProcessId = u32; } }\n')
            gui = temporary / 'include/ok/gui'
            gui.mkdir()
            (gui / 'gui.hpp').write_text('namespace ok::gui { using SurfaceId = u32; }\n')
            (core / 'kernel.hpp').write_text('// No kernel services used by storage.\n')
            binary = temporary / 'storage-policy'
            subprocess.run(['c++', '-std=c++23', '-DOS_RECOVERY_TARGET', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            '-I', str(temporary / 'include'), '-I', str(sdk / 'include'),
                            str(ROOT / 'tests/native_shutdown_storage_tests.cpp'), '-o', str(binary)], check=True)
            sys.path.insert(0, str(ROOT / "tools"))
            from partition_image import pack
            blank, root = temporary / "blank", temporary / "root"
            blank.write_bytes(bytes(4096))
            root.write_bytes(bytes(1080) + b"\x53\xef" + bytes(4096 - 1082))
            images = []
            for scheme, sector in (("mbr", 512), ("gpt", 4096)):
                image = temporary / scheme
                pack(image, [blank, root], scheme, sector)
                images.append(image)
            result = subprocess.run([str(binary), *images], capture_output=True, timeout=8)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(b'ordering and sticky failure controls passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
