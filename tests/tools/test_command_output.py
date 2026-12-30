"""Hosted small commands on an output that takes nothing; never guest evidence."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(os.environ.get('OK_TEST_KERNEL_SDK'), 'requires OK_TEST_KERNEL_SDK')
class CommandOutputTests(unittest.TestCase):
    def test_a_full_disk_is_reported(self):
        with tempfile.TemporaryDirectory(prefix='ok-command-output-') as temporary:
            work = Path(temporary)
            (work / 'listed').write_text('text\n')
            binary = work / 'command'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', ROOT / 'apps/lib',
                            '-idirafter', ROOT / 'sdk/include', '-idirafter', ROOT / 'lib/okcrt/include',
                            '-idirafter', Path(os.environ['OK_TEST_KERNEL_SDK']) / 'include',
                            ROOT / 'tests/hosted/command_output.c', ROOT / 'apps/lib/commands.c', '-o', binary],
                           check=True)
            for args, text in ((('ls', '.'), 'listed'), (('ls', '.', '.'), 'listed'), (('cat', 'listed'), 'text'),
                               (('stat', 'listed'), 'type=file'), (('pwd',), str(work)), (('whoami',), ''),
                               (('uname',), 'ObfuscationOS'), (('uptime',), 'up 42 seconds'), (('hello',), 'hello'),
                               (('help',), 'list a directory'), (('echo', 'a', 'b'), 'a b')):
                with self.subTest(args=args):
                    result = subprocess.run([binary, *args], cwd=work, capture_output=True, text=True, timeout=10)
                    self.assertEqual((result.returncode, result.stderr), (0, ''))
                    self.assertIn(text, result.stdout)
                    with open('/dev/full', 'wb') as full:
                        result = subprocess.run([binary, *args], cwd=work, stdout=full, stderr=subprocess.PIPE,
                                                text=True, timeout=10)
                    self.assertEqual(result.returncode, 1)
                    self.assertEqual(result.stderr.count('\n'), 1, result.stderr)
                    self.assertIn('No space left on device', result.stderr)


if __name__ == '__main__':
    unittest.main()
