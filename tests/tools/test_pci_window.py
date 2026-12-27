"""Runs the hosted model of the PCI window check. It is a model: the guest
evidence is a boot with a 256 MiB VGA BAR (docs/VIRTIO_BLOCK.md)."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = os.environ.get('OK_TEST_KERNEL_SDK')


@unittest.skipUnless(SDK, 'requires OK_TEST_KERNEL_SDK')
class PciWindowTests(unittest.TestCase):
    def test_a_window_covered_by_firmware_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            model = Path(directory) / 'model'
            subprocess.run(['g++', '-std=c++23', '-O1', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', f'-I{SDK}/include',
                            str(ROOT / 'tests/tools/pci_window_model.cpp'), '-o', str(model)], check=True)
            result = subprocess.run([str(model)], capture_output=True, text=True, timeout=30,
                                    env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
        self.assertEqual((result.returncode, result.stdout), (0, 'OK_HOST pci_window=pass scope=model\n'))

    def test_configuration_access_is_shared(self):
        drivers = ROOT / 'drivers'
        for path in drivers.rglob('*.[ch]pp'):
            text = path.read_text()
            self.assertNotRegex(text, r'(?i)0x(?:cf8|cfc|e000800[04]|bbe00(?:000|cf8|cfc)|20000000)\b', path)
            if 'configure_window(' in text and path.name != 'config.hpp':
                self.assertIn('private pci::Configuration', text, path)
                self.assertIn('update_command(0x400, 0)', text, path)
                self.assertNotRegex(text, r'config16\(4,.*config32', path)

    def test_every_driver_that_places_bars_asks_first(self):
        config = (ROOT / 'drivers/pci/config.hpp').read_text()
        self.assertLess(config.index('slot_window('), config.index('update_command(7, 0)'))
        self.assertLess(config.index('update_command(7, 0)'), config.index('attach(BarWindow'))
        placing = [path for path in (ROOT / 'drivers').rglob('*.[ch]pp')
                   if 'space.place(size)' in path.read_text()]
        self.assertEqual(placing, [ROOT / "drivers/pci/config.hpp"])
        for path in placing:
            text = path.read_text()
            self.assertLess(text.index('configure_window('), text.index('space.place(size)'), path)
            self.assertNotIn('pci_driver_slot(slot_', text, path)


if __name__ == '__main__':
    unittest.main()
