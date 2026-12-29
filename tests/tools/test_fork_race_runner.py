"""Controls for scripts/test_fork_race.py and the probe itself on the build host; no guest starts."""
import importlib.util
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
spec = importlib.util.spec_from_file_location('fork_race_runner', ROOT / 'scripts/test_fork_race.py')
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


class ForkRaceTests(unittest.TestCase):
    def problem(self, line, forks=200):
        return runner.result_problem(runner.RESULT.search(line), 'x86_64', forks)

    def test_a_run_must_have_raced(self):
        line = b'FORK_RACE_PASS arch=x86_64 forks=200 passes=5 maps=6 moved=7\r\n'
        self.assertIsNone(self.problem(line))
        self.assertIn('moved', self.problem(line.replace(b'moved=7', b'moved=0')))
        self.assertIn('maps', self.problem(line.replace(b'maps=6', b'maps=0')))
        self.assertIn('requested', self.problem(line, 100))
        self.assertIn('failed', self.problem(line.replace(b'x86_64', b'rv64')))
        self.assertIn('failed', self.problem(b'FORK_RACE_FAIL arch=x86_64 reason=child-check expected=0 actual=12\n'))

    @unittest.skipUnless(sys.platform == 'linux' and shutil.which('gcc'), 'needs gcc on Linux')
    def test_linux_keeps_what_the_probe_asks_for(self):
        with tempfile.TemporaryDirectory() as directory:
            probe = Path(directory) / 'fork-race'
            subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread',
                            str(ROOT / 'tests/musl/fork_race.c'), '-o', str(probe)], check=True)
            result = subprocess.run([str(probe), '500'], capture_output=True, text=True, timeout=60)
            self.assertEqual((result.returncode, result.stdout.split()[0]), (0, 'FORK_RACE_PASS'), result.stdout)


if __name__ == '__main__':
    unittest.main()
