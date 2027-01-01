"""Synthetic OK_SMP_CPUS controls for scripts/test_smp_stress.py; no guest starts."""
import importlib.util
from pathlib import Path
import sys
import unittest

SCRIPTS = Path(__file__).resolve().parents[2] / 'scripts'
sys.path.append(str(SCRIPTS))
spec = importlib.util.spec_from_file_location('smp_stress_runner', SCRIPTS / 'test_smp_stress.py')
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


class SmpStressRunnerTests(unittest.TestCase):
    def test_counters_are_read_per_cpu(self):
        line = b'OK_SMP_CPUS scope=hardware online=2 cpu0=10:20:3:4:5 cpu1=7:8:9:1:0\r\n'
        self.assertEqual(runner.cpu_counters(line), {0: (10, 20, 3, 4, 5), 1: (7, 8, 9, 1, 0)})
        with self.assertRaises(RuntimeError):
            runner.cpu_counters(b'OK_SMP_CPUS scope=hardware online=3 cpu0=1:0:0:0:0 cpu1=1:0:0:0:0\n')

    def test_every_online_cpu_must_enter_user_code_during_the_probe(self):
        line = b'OK_SMP_CPUS scope=hardware online=2 cpu0=10:0:0:0:0 cpu1=4:0:0:0:0\n'
        self.assertEqual(runner.probe_entries(line, None, 2)[1], {0: 10, 1: 4})
        self.assertEqual(runner.probe_entries(line, {0: (6, 0, 0, 0, 0), 1: (1, 0, 0, 0, 0)}, 2)[1], {0: 4, 1: 3})
        # A CPU that entered user code only before the probe does not count.
        with self.assertRaisesRegex(RuntimeError, 'CPU 1'):
            runner.probe_entries(line, {0: (6, 0, 0, 0, 0), 1: (4, 0, 0, 0, 0)}, 2)
        with self.assertRaisesRegex(RuntimeError, 'CPU 1'):
            runner.probe_entries(b'OK_SMP_CPUS scope=hardware online=2 cpu0=3:0:0:0:0 cpu1=0:9:9:9:0\n', None, 2)
        # The report must name exactly CPUs 0..online-1.
        with self.assertRaisesRegex(RuntimeError, 'name CPUs'):
            runner.probe_entries(line, None, 3)
        with self.assertRaisesRegex(RuntimeError, 'name CPUs'):
            runner.probe_entries(b'OK_SMP_CPUS scope=hardware online=2 cpu0=3:0:0:0:0 cpu2=3:0:0:0:0\n', None, 2)

    def test_hotplug_cycles_judge_the_probe_report(self):
        early = b'OK_SMP_HOTPLUG scope=hardware cycles=0 failures=0 cpu=3\r\n'
        middle = b'OK_SMP_HOTPLUG scope=hardware cycles=4 failures=0 cpu=3\r\n'
        final = b'OK_SMP_HOTPLUG scope=hardware cycles=9 failures=0 cpu=3\r\n'
        serial = early + middle + final
        reports = list(runner.HOTPLUG.finditer(serial))
        match = reports[-1]
        self.assertEqual(runner.hotplug_cycles(serial, match, 4),
                         {'cycles': 9, 'failures': 0, 'cpu': 3, 'probe_cycles': 9})
        # Against the last line before the probe: only later cycles count.
        self.assertEqual(runner.hotplug_cycles(serial, match, 4, reports[1])['probe_cycles'], 5)
        # Cycles that all happened before the probe started do not pass.
        with self.assertRaisesRegex(RuntimeError, 'during the probe'):
            runner.hotplug_cycles(early + middle, reports[1], 4, reports[1])
        stalled = early + middle + final + final
        stalled_reports = list(runner.HOTPLUG.finditer(stalled))
        with self.assertRaisesRegex(RuntimeError, 'during the probe'):
            runner.hotplug_cycles(stalled, stalled_reports[-1], 4, stalled_reports[2])
        rejected = (
            (early, early),
            (b'OK_SMP_HOTPLUG scope=hardware cycles=9 failures=1 cpu=3\n',) * 2,
            (b'OK_SMP_HOTPLUG scope=hardware cycles=9 failures=0 cpu=0\n',) * 2,
            (b'OK_SMP_HOTPLUG scope=hardware cycles=9 failures=0 cpu=4\n',) * 2,
            (final + middle, middle),
            (middle + b'OK_SMP_HOTPLUG scope=hardware cycles=9 failures=0 cpu=2\n',
             b'OK_SMP_HOTPLUG scope=hardware cycles=9 failures=0 cpu=2\n'),
        )
        for serial, last in rejected:
            with self.subTest(serial=serial):
                with self.assertRaises(RuntimeError):
                    runner.hotplug_cycles(serial, runner.HOTPLUG.fullmatch(last.rstrip(b'\r\n') + b'\n'), 4)

    def test_free_work_requirements(self):
        def kernel(debug, cpus=('20:1:1:9:0:4', '20:2:2:9:0:4'), **counters):
            values = dict.fromkeys(runner.KERNEL_FIELDS, 0)
            values.update(free_syscalls=40, bkl_syscalls=8, free_concurrent=3, free_witnessed=3, max_free_parallel=2,
                          max_lock_depth=5)
            values.update(counters)
            fields = ' '.join('%s=%d' % item for item in values.items())
            tuples = ' '.join('cpu%d=%s' % (cpu, value) for cpu, value in enumerate(cpus))
            line = 'OK_SMP_KERNEL scope=hardware debug=%d online=%d %s %s\n' % (debug, len(cpus), fields, tuples)
            return runner.kernel_free(line.encode())

        def checks(debug, **counters):
            values = dict.fromkeys(runner.CHECK_NAMES if debug else runner.RELEASE_CHECK_NAMES, 0)
            values.update(max_lock_depth=5)
            values.update(counters)
            fields = ' '.join('%s=%d' % item for item in values.items())
            return runner.kernel_checks(('OK_SMP_KERNEL_CHECKS scope=hardware debug=%d %s\n' % (debug, fields)).encode())
        named = dict.fromkeys(runner.FAMILY_NAMES, 100)
        free = dict.fromkeys(runner.KERNEL_FAMILY_NAMES, 0)
        free.update(dict.fromkeys(runner.CONVERTED_FAMILIES, 10), file_io=400)
        held = dict.fromkeys(runner.KERNEL_FAMILY_NAMES, 0)
        held.update(timer=50, process=7)
        bail = dict.fromkeys(runner.KERNEL_FAMILY_NAMES, 0)
        runner.check_free({}, kernel(1), named, free, held, bail, checks(1), 2, 10, 'debug')
        runner.check_free({}, kernel(0), named, free, held, bail, checks(0), 2, 10, 'release')
        # Every check counter must be 0 in both modes, the release ones named.
        for debug, mode, names in ((0, 'release', runner.RELEASE_CHECK_NAMES), (1, 'debug', runner.CHECK_NAMES)):
            for name in names[:-1]:
                with self.subTest(mode=mode, name=name), self.assertRaisesRegex(RuntimeError, name):
                    runner.check_free({}, kernel(debug), named, free, held, bail,
                                      checks(debug, **{name: 1}), 2, 10, mode)
        with self.assertRaisesRegex(RuntimeError, 'max_lock_depth=13'):
            runner.check_free({}, kernel(1, max_lock_depth=13), named, free, held, bail, checks(1), 2, 10, 'debug')
        # The floors carry over from the section families.
        with self.assertRaisesRegex(RuntimeError, 'free fsync=9 below'):
            runner.check_free({}, kernel(1), dict(named, fsync=9), free, held, bail, checks(1), 2, 10, 'debug')
        # A converted family dispatched under the lock fails; bail-outs do not.
        with self.assertRaisesRegex(RuntimeError, 'converted family futex'):
            runner.check_free({}, kernel(1), named, free, dict(held, futex=1), bail, checks(1), 2, 10, 'debug')
        runner.check_free({}, kernel(1, bail_outs=5), named, free, held, dict(bail, mm=3, file_io=2), checks(1), 2,
                          10, 'debug')
        # A cpuN/online write under the lock fails too (WP7b); a run that
        # wrote none (hotplug=0 free) passes.
        with self.assertRaisesRegex(RuntimeError, 'converted family hotplug'):
            runner.check_free({}, kernel(1), named, free, dict(held, hotplug=2), bail, checks(1), 2, 10, 'debug')
        # Bail-outs by family add up to bail_outs.
        with self.assertRaisesRegex(RuntimeError, 'BAIL_FAMILIES total 3 differs from bail_outs=5'):
            runner.check_free({}, kernel(1, bail_outs=5), named, free, held, dict(bail, mm=3), checks(1), 2, 10,
                              'debug')
        # Every converted family must have run free: one whose calls all
        # bailed out (a runtime check sending every mmap to the lock) fails.
        with self.assertRaisesRegex(RuntimeError, 'converted family mm never ran free'):
            runner.check_free({}, kernel(1, bail_outs=9), named, dict(free, mm=0), held, dict(bail, mm=9), checks(1),
                              2, 10, 'debug')
        # The parallelism fields with two CPUs, exempt on one.
        with self.assertRaisesRegex(RuntimeError, 'free syscalls ran on 1 CPU'):
            runner.check_free({}, kernel(1, cpus=('40:1:1:9:0:4', '0:0:0:9:0:4')), named, free, held, bail,
                              checks(1), 2, 10, 'debug')
        with self.assertRaisesRegex(RuntimeError, 'free_concurrent=0'):
            runner.check_free({}, kernel(1, free_concurrent=0), named, free, held, bail, checks(1), 2, 10, 'debug')
        with self.assertRaisesRegex(RuntimeError, 'max_free_parallel=1'):
            runner.check_free({}, kernel(1, max_free_parallel=1), named, free, held, bail, checks(1), 2, 10, 'debug')
        runner.check_free({}, kernel(1, cpus=('40:0:0:9:0:4',), free_concurrent=0, max_free_parallel=1), named, free,
                          held, bail, checks(1), 1, 10, 'debug')
        # The I/O families the workers drive run free on two or more CPUs
        # (WP7a); poll and the WP6 families need only have run free.
        spread = dict.fromkeys(runner.KERNEL_FAMILY_NAMES, 0)
        spread.update(dict.fromkeys(runner.SPREAD_FAMILIES, 2))
        runner.check_free({}, kernel(1), named, free, held, bail, checks(1), 2, 10, 'debug', family_cpus=spread)
        with self.assertRaisesRegex(RuntimeError, 'family tty ran free on 1 CPU'):
            runner.check_free({}, kernel(1), named, free, held, bail, checks(1), 2, 10, 'debug',
                              family_cpus=dict(spread, tty=1))
        runner.check_free({}, kernel(1, cpus=('40:0:0:9:0:4',), free_concurrent=0, max_free_parallel=1), named, free,
                          held, bail, checks(1), 1, 10, 'debug', family_cpus=dict(spread, tty=1))
        with self.assertRaisesRegex(RuntimeError, 'converted family pipe dispatched under the kernel lock'):
            runner.check_free({}, kernel(1), named, free, dict(held, pipe=1), bail, checks(1), 2, 10, 'debug')
        # The smp_unlocked=n arm runs nothing free.
        none = dict.fromkeys(runner.FAMILY_NAMES, 0)
        nothing = dict.fromkeys(runner.KERNEL_FAMILY_NAMES, 0)
        forced = kernel(1, free_syscalls=0, free_concurrent=0, free_witnessed=0, max_free_parallel=1,
                        cpus=('0:0:0:9:0:4', '0:0:0:9:0:4'))
        runner.check_free({}, forced, none, nothing, dict(held, futex=3), nothing, checks(1), 2, 10, 'debug',
                          unlocked=False)
        with self.assertRaisesRegex(RuntimeError, 'bail-outs in a kernel that forces the lock'):
            runner.check_free({}, forced, none, nothing, held, dict(bail, mm=1), checks(1), 2, 10, 'debug',
                              unlocked=False)
        with self.assertRaisesRegex(RuntimeError, 'free_syscalls=40 in a kernel that forces the lock'):
            runner.check_free({}, kernel(1), named, free, held, bail, checks(1), 2, 10, 'debug', unlocked=False)
        # The kernel line's mode must be the requested one.
        with self.assertRaisesRegex(RuntimeError, 'debug=0 for a debug kernel'):
            runner.check_free({}, kernel(0), named, free, held, bail, checks(1), 2, 10, 'debug')
        # The section report format is refused.
        with self.assertRaises(RuntimeError):
            runner.kernel_free(b'OK_SMP_KERNEL scope=hardware debug=1 online=2 sections=4 shadow=1/0 '
                               b'cpu0=2:0:0:1:0 cpu1=2:0:0:1:0\n')

    def test_hotplug_boot_line_must_pass(self):
        self.assertIsNone(runner.hotplug_boot(b'OK_SMP scope=hardware cpus=2 online=2\n'))
        good = b'OK_SMP_HOTPLUG_BOOT scope=hardware cpu=1 stop=pass parked_ipi=pass restart=pass ipi=pass\r\n'
        self.assertEqual(runner.hotplug_boot(b'x\n' + good),
                         'OK_SMP_HOTPLUG_BOOT scope=hardware cpu=1 stop=pass parked_ipi=pass restart=pass ipi=pass')
        for bad in (good.replace(b'restart=pass', b'restart=fail'), good.replace(b'ipi=pass\r', b'ipi=fail\r'),
                    good + good, good.replace(b' ipi=pass', b''), good.replace(b'cpu=1', b'cpu=2')):
            with self.subTest(bad=bad):
                with self.assertRaises(RuntimeError):
                    runner.hotplug_boot(bad)

    def test_user_hotplug_accepts_only_reported_online_timing_failures(self):
        result_line = (b'SMP_STRESS_PASS arch=x86_64 workers=6 rounds=40 hotplug_cycles=10 pinned=1 racing=2 '
                       b'killed=3 killed_filed=1 refusals=5\r\n')
        counts = dict(hotplug_cycles='10', pinned='1', racing='2', killed='3', killed_filed='1', refusals='5')

        def run(before, failures, wedged=0):
            report = (b'OK_SMP_HOTPLUG_USER scope=hardware requests=30 offline=10 online=10 noop=4 '
                      b'failures=%d busy=0 orphaned=0 wedged=%d affinity_broken=1 max_us=11440099\r\n'
                      b'OK_SMP_HOTPLUG_RECORDS scope=hardware abandoned=0 dropped_waiting=0 dropped_done=0\r\n'
                      % (failures, wedged))
            serial = (b'SMP_STRESS_PINNED pid=40 cpu=1\r\nOK_SMP_AFFINITY_BROKEN pid=40 tid=40 cpu=1\r\n' +
                      before + result_line + report)
            match = runner.RESULT.search(serial)
            return runner.user_hotplug(serial, match, counts, 2)

        def fail(number, reason=b'tsc-loose', want=b'1', errno=b'5', cpu=b'1'):
            return (b'OK_SMP_HOTPLUG_FAIL scope=hardware failure=%d cpu=%s want=%s errno=%s reason=%s us=11440099\r\n'
                    % (number, cpu, want, errno, reason))

        eio = b'SMP_STRESS_ONLINE_EIO cpu=1 site=racer\r\n'
        self.assertEqual(run(b'', 0)['failures'], [])
        accepted = run(fail(1) + eio + fail(2, b'start-timeout') + eio.replace(b'racer', b'plain'), 2)
        self.assertEqual([failure['reason'] for failure in accepted['failures']], ['tsc-loose', 'start-timeout'])
        self.assertEqual(accepted['online_eio'], [(1, 'racer'), (1, 'plain')])
        # A writer killed in its wait may leave a failure unannounced.
        self.assertEqual(len(run(fail(1), 1)['failures']), 1)
        for before, failures in (
                (fail(1, b'tsc-uncorrected') + eio, 1),  # not a timing reason
                (fail(1, b'ipi-timeout') + eio, 1),
                (fail(1, b'park-timeout', want=b'0') + eio, 1),  # a stop
                (fail(1, errno=b'16') + eio, 1),
                (fail(1, cpu=b'2') + eio, 1),  # no such secondary
                (eio, 0),  # an EIO the kernel did not report
                (fail(1) + eio + eio, 1),  # more EIO than failures
                (fail(2) + eio, 2),  # failure 1 lost
                (fail(1) + eio, 2),  # a counted failure without its line
                (fail(1) + eio + fail(1) + eio, 2),  # reported twice
                (fail(1) + eio, 0)):
            with self.subTest(before=before, failures=failures):
                with self.assertRaisesRegex(RuntimeError, 'user hotplug requirements failed'):
                    run(before, failures)
        with self.assertRaisesRegex(RuntimeError, 'wedged=1'):
            run(b'', 0, wedged=1)

    def test_result_line_must_be_complete(self):
        self.assertIsNone(runner.RESULT.search(b'SMP_STRESS_PASS arch=x86_64 workers=6'))
        match = runner.RESULT.search(b'SMP_STRESS_PASS arch=rv64 workers=6 rounds=40\r\n')
        self.assertEqual((match.group(1), match.group(2)), (b'PASS', b'rv64'))

    def test_ext4_latch_names_the_cause(self):
        # The 2026-12-14 SMP stress EIO: the Virtio disk timed out, ext4
        # latched in io_status and the probe's next file write saw errno 5.
        serial = (b'OK_IRQ_COMPLETIONS scope=hardware block=5767:0 entropy=1:0 transmit=0:0\r\n'
                  b'OK_EXT4_LATCH scope=hardware site=io_status reason="Virtio block completion timed out"\r\n'
                  b'SMP_STRESS_FAIL arch=x86_64 reason=worker-0-round-5-line-300-errno-5\r\n')
        self.assertEqual(runner.ext4_latch(serial), {
            'site': 'io_status', 'reason': 'Virtio block completion timed out',
            'line': 'OK_EXT4_LATCH scope=hardware site=io_status reason="Virtio block completion timed out"'})
        self.assertEqual(runner.ext4_latch(b'OK_EXT4_LATCH scope=hardware site=namespace_mutation '
                                           b'reason="uncommitted namespace mutation"\n')['site'],
                         'namespace_mutation')
        self.assertIsNone(runner.ext4_latch(serial.replace(b'OK_EXT4_LATCH', b'OK_EXT4_OTHER')))
        # A line cut off before its closing quote names nothing.
        self.assertIsNone(runner.ext4_latch(b'OK_EXT4_LATCH scope=hardware site=io_status reason="Virtio\r\n'))


if __name__ == '__main__':
    unittest.main()
