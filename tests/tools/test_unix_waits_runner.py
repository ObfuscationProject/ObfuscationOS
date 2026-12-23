"""The verdict of scripts/test_unix_waits.py on recorded output; no guest runs."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
from test_unix_waits import CHECKS, judge

PROBE = Path(__file__).resolve().parents[1] / 'musl/unix_wait_static.c'


class UnixWaitsRunnerTests(unittest.TestCase):
    def test_only_one_complete_pass_without_violations_is_good(self):
        good = f'/root/unix-wait\r\nOK_SMP_LOCKS violations=0\r\nUNIX_WAIT_PASS checks={CHECKS}\r\n'.encode()
        self.assertIsNone(judge(good))
        for bad, reason in ((b'oksh> ', '0 verdicts'), (good + good, '2 verdicts'),
                            (good.replace(str(CHECKS).encode(), b'3'), '3 checks'),
                            (good.replace(b'violations=0', b'violations=2'), 'lock violations'),
                            (b'UNIX_WAIT_FAIL check=storm line=3 errno=11\r\n', 'check=storm')):
            with self.subTest(reason=reason):
                self.assertIn(reason, judge(bad))

    def test_the_probe_runs_the_checks_the_runner_counts(self):
        self.assertEqual(PROBE.read_text().count('    begin("'), CHECKS)


if __name__ == '__main__':
    unittest.main()
