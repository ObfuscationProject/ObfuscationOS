"""The memory-size runner's judgement and command lines, without a guest."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
import test_memory_sizes as sizes  # noqa: E402

GOOD = '\r\n'.join((
    'OK_BOOT_MEMORY_RANGE base=0x0000000006000000 size=0x000000003a000000',
    'OK_DRIVER_MODULE name=virtio-blk state=loaded', 'OK_DRIVER_MODULE name=virtio-rng state=loaded',
    'OK_DRIVER_MODULE name=virtio-net state=loaded',
    'OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered',
    'oksh> ' + sizes.COMMANDS[0], 'oksh> ' + sizes.COMMANDS[1], 'sized', ''))
EXCLUDED = 'OK_BOOT_MEMORY_EXCLUDED base=0x0000000040000000 size=0x0000000040000000 reason=unmapped\r\n'
LIMIT = ('OK_BOOT_MEMORY_LIMIT found_mib=2047 ignored_mib=1024 window=0x0000000000000000..0x0000000040000000 '
         'message=this profile uses only the RAM inside its window, the rest is ignored\r\n')


class MemorySizeTests(unittest.TestCase):
    def test_a_good_boot_and_each_defect(self):
        self.assertEqual(sizes.judge(GOOD), [])
        self.assertEqual(sizes.judge(EXCLUDED + LIMIT + GOOD), [])
        self.assertEqual(sizes.judge(GOOD.replace('virtio-blk state=loaded', 'virtio-blk state=failed')),
                         ['driver virtio-blk did not load'])
        self.assertEqual(sizes.judge(GOOD.replace('\r\nsized', '\r\n')),
                         ['the shell did not write and read a file'])
        self.assertEqual(sizes.judge(GOOD.replace('OK_STORAGE', 'OK_NOTHING')), ['the root is not on the virtio disk'])

    def test_unused_ram_must_be_named_and_only_then(self):
        mismatch = ['ignored RAM and OK_BOOT_MEMORY_LIMIT do not match']
        self.assertEqual(sizes.judge(EXCLUDED + GOOD), mismatch)
        self.assertEqual(sizes.judge(LIMIT + GOOD), mismatch)
        self.assertEqual(sizes.judge(EXCLUDED.replace('unmapped', 'reserved') + GOOD), [])

    def test_the_size_replaces_the_default_on_every_profile(self):
        for arch in ('i386', 'x86_64', 'aarch64', 'arm32', 'rv64', 'rv32', 'loongarch64', 'mips', 'mips64', 'ppc'):
            command = sizes.command(Path('/qemu'), arch, Path('/kernel.bin'), Path('/disk.img'), '3G', 1)
            self.assertEqual(command.count('-m'), 1, arch)
            self.assertEqual(command[command.index('-m') + 1], '3G', arch)
            self.assertEqual(sum('virtio-net-' in word for word in command), 1, arch)

    def test_drivers_take_their_window_from_the_kernel(self):
        # Five BAR allocators once held the same literal address, inside RAM.
        for source in (*(ROOT / 'drivers').rglob('*.hpp'), *(ROOT / 'drivers').rglob('*.cpp')):
            self.assertNotIn('uptr next = 0x', source.read_text(), source)


if __name__ == '__main__':
    unittest.main()
