#!/usr/bin/env python3
"""Run the static-musl SMP stress probe (tests/musl/smp_stress.c) on scratch ext4 with N vCPUs.

--ext4-format journalled packages the scratch root as the journalled image
(the default rootfs-ext4) instead of the legacy one, so the durable ext4
writer serves the probe's file races; its OK_STORAGE line must then name
writer=durable.

The probe forks its workers together and each races file, AF_UNIX socketpair
and fork/exec rounds, RAM filesystem metadata (open, lookup, rename,
O_APPEND, unlink), pipe ping-pong, PTY echo and datagram socket rounds, and every
eighth round the OK_SMP_MM races (a read racing the munmap of its buffer, a
fork storm, eight processes churning their address spaces); it prints one
SMP_STRESS_PASS line whose metadata, pipes and ptys counts must equal
workers * rounds, as must udp + udp_nolink (udp_nolink: a boot without a
NIC refuses the socket) and mm workers * (rounds // 8). With several vCPUs
the kernel's boot OK_SMP line must show every vCPU online on the profiles that
start secondaries (x86_64, aarch64, rv64), and the OK_SMP_CPUS report the
probe's exit prints must show user code entered on every online CPU during the
probe. --allow-up, for developing this tooling only, accepts a UP boot on those
profiles and skips the per-CPU check; the receipt records it.

Kernel work without the big kernel lock (--smp-sections, default on; off is
the kernel's smp_unlocked=n arm, smp_sections=n before WP7c): every kernel
prints OK_SMP_KERNEL, OK_SMP_KERNEL_FREE_SYSCALLS, OK_SMP_KERNEL_FREE_FAMILIES,
OK_SMP_KERNEL_BKL_FAMILIES, OK_SMP_KERNEL_BAIL_FAMILIES and OK_SMP_KERNEL_CHECKS
with the probe's exit report. With it on, the free syscalls must cover the
probe's file traffic (fsync >= files, write, read and lseek >= 2 * files), the
families the kernel converted (CONVERTED_FAMILIES, the I/O families since
WP7a) must never have been dispatched under the lock (bail-outs, calls a
runtime check sent to it, count apart, by family) and must each have run free
(the probe exercises every one, so a family whose calls all bail out fails),
and with two or more CPUs free syscalls must run on at least two CPUs and
overlap other CPUs' kernel work (free_concurrent > 0, max_free_parallel >= 2)
and the I/O families the workers drive (SPREAD_FAMILIES) must each have run
free on two or more CPUs (OK_SMP_KERNEL_FREE_FAMILY_CPUS); one CPU is
exempt from the parallelism fields. With it off nothing may run free. In
both, the OK_SMP_KERNEL debug= field must match --mode, lock_violations must
be 0, max_lock_depth at most 12, and every OK_SMP_KERNEL_CHECKS counter 0
(RELEASE_ASSERTS are the ones a release kernel counts as well). The receipt
records QEMU's TCG thread mode, read from its host threads: only
multi-threaded TCG runs vCPUs in parallel. This is QEMU evidence, not
physical hardware.

A kernel built with the smp_hotplug_test knob stops and restarts its highest
secondary CPU periodically and repeats an OK_SMP_HOTPLUG line in every
interrupt report. When the transcript has one (always with --require-hotplug),
its counters must never go back and the one the probe's exit prints must show
failures=0, a secondary CPU and more cycles than the last line before the
probe started (cycling begins at userland start, so only those later cycles
ran under the probe's load). A debug kernel's boot test point also
stops and restarts CPU 1 before userland; its OK_SMP_HOTPLUG_BOOT line, when
printed, must pass every check.

--user-hotplug (SMP profiles, two or more vCPUs) runs the probe's hotplug
controller beside the workers: it cycles every secondary CPU offline and
online through /sys/devices/system/cpu/cpuN/online and checks the files,
sched_getaffinity, sysconf and sched_getcpu while each is offline, a child
pinned to the leaving CPU surviving it, two racing writers, writers killed
in or around their uninterruptible wait (with three or more vCPUs at least
one whose request was filed: its CPU went offline although it died) and the
refusals (cpu0/online, `online`, "x",
uid 1000). The probe's PASS line must report its cycles, every pinned child
it announced (SMP_STRESS_PINNED) must be named by the kernel's
OK_SMP_AFFINITY_BROKEN line, and the OK_SMP_HOTPLUG_USER line of the probe's
exit report must show as many CPUs brought online as taken offline, every
secondary taken offline once per cycle (less writers killed before they
filed) and no wedged CPU. Its failures must each have one OK_SMP_HOTPLUG_FAIL
line (numbered 1 to failures, none lost) for an online write that got EIO
with a timing reason (TIMING_REASONS: an x86 restart's clock handshake that
host load kept from a tight round, or a CPU that missed its start timeout);
every SMP_STRESS_ONLINE_EIO line of the probe (an online write it saw fail
with EIO, the CPU left offline, and wrote again) needs one of those for its
CPU, and only writers killed in their wait may leave one unannounced. Any
other failure fails the run. The OK_SMP_HOTPLUG_RECORDS line after
it may count no more abandoned, dropped and orphaned requests than kills, and
with three or more vCPUs at least one abandoned request: a writer killed in
its uninterruptible wait while CPU 0 ran its request. The controller's direct writes rotate
through write(), writev() and pwrite(). It is incompatible with
--require-hotplug: the smp_hotplug_test knob owns its CPU and makes writes
to it EBUSY.
"""
from pathlib import Path
import argparse
import hashlib
import json
import os
import re
import select
import shutil
import subprocess
import sys
import time

from qemu_distro import SMP_MAX_CPUS, SMP_PROFILES, command_for, smp_fields, smp_problem
TOOLS = Path(__file__).resolve().parents[1] / 'tools'
sys.path.insert(0, str(TOOLS))
from build_musl_probe import admit_musl_build
from kernel_sdk import ARCH_TRIPLES, validate_sdk
from musl_source import inspect_elf
from dynamic_startup_observer import FAILURES

PROMPT = b'oksh> '
RESULT = re.compile(rb'SMP_STRESS_(PASS|FAIL) arch=([a-z0-9_]+)([^\r\n]*)\r?\n')
SMP = re.compile(rb'OK_SMP scope=hardware [^\r\n]*\r?\n')
CPUS = re.compile(rb'OK_SMP_CPUS scope=hardware online=(\d+)((?: cpu\d+=\d+:\d+:\d+:\d+:\d+)+)\r?\n')
LATENCY = re.compile(rb'OK_TIMER_LATENCY scope=hardware[^\r\n]*\r?\n')
KERNEL = re.compile(rb'OK_SMP_KERNEL scope=hardware debug=([01]) online=(\d+)((?: [a-z_]+=\d+)+)'
                    rb'((?: cpu\d+=\d+:\d+:\d+:\d+:\d+:\d+)+)\r?\n')
FREE_SYSCALLS = re.compile(rb'OK_SMP_KERNEL_FREE_SYSCALLS scope=hardware((?: [a-z0-9_]+=\d+)+)\r?\n')
FREE_FAMILIES = re.compile(rb'OK_SMP_KERNEL_FREE_FAMILIES scope=hardware((?: [a-z_]+=\d+)+)\r?\n')
BKL_FAMILIES = re.compile(rb'OK_SMP_KERNEL_BKL_FAMILIES scope=hardware((?: [a-z_]+=\d+)+)\r?\n')
BAIL_FAMILIES = re.compile(rb'OK_SMP_KERNEL_BAIL_FAMILIES scope=hardware((?: [a-z_]+=\d+)+)\r?\n')
FAMILY_CPUS = re.compile(rb'OK_SMP_KERNEL_FREE_FAMILY_CPUS scope=hardware((?: [a-z_]+=\d+)+)\r?\n')
CHECKS = re.compile(rb'OK_SMP_KERNEL_CHECKS scope=hardware debug=([01])((?: [a-z_]+=\d+)+)\r?\n')
KERNEL_FIELDS = ('free_syscalls', 'bkl_syscalls', 'free_steps', 'free_concurrent', 'free_witnessed',
                 'max_free_parallel', 'bail_outs', 'bkl_acquired', 'bkl_contended', 'lock_violations',
                 'max_lock_depth')
# The per-CPU tuple of OK_SMP_KERNEL.
CPU_FIELDS = ('free', 'concurrent', 'witnessed', 'bkl_acquired', 'bkl_contended', 'bkl_syscalls')
CHECK_NAMES = ('lock_violations', 'bkl_asserts', 'wait_depth_asserts', 'held_asserts', 'class_asserts',
               'window_lock_asserts', 'translation_writer_asserts', 'top_half_asserts', 'owner_asserts',
               'queue_asserts', 'pin_asserts', 'admit_shadow_mismatch', 'quiesce_timeouts', 'audit_repairs',
               'poll_audit_ready', 'rcu_block_asserts', 'rcu_switch_asserts', 'rcu_depth_asserts',
               'rcu_context_asserts', 'rcu_retire_asserts', 'rcu_hotplug_asserts', 'rcu_barrier_asserts',
               'max_lock_depth')
# report_kernel_checks emits RCU diagnostics only under OK_LOCK_DEBUG.
RELEASE_CHECK_NAMES = tuple(name for name in CHECK_NAMES if not name.startswith('rcu_'))
# What a release kernel counts as well (spec section 5); the lock order,
# held, class, window, owner and wait-depth checks exist only in a debug
# kernel (OK_LOCK_DEBUG) and read 0 in a release one. Every counter must be 0.
RELEASE_ASSERTS = ('bkl_asserts', 'quiesce_timeouts', 'pin_asserts', 'queue_asserts', 'audit_repairs',
                   'poll_audit_ready')
MAX_LOCK_DEPTH = 12
# The former section families: OK_SMP_KERNEL_FREE_SYSCALLS keeps their names,
# so the probe's floors carry over.
FAMILY_NAMES = ('getpid', 'gettid', 'clock_gettime', 'clock_getres', 'read', 'write', 'pread64', 'pwrite64',
                'lseek', 'fsync', 'fdatasync')
KERNEL_FAMILY_NAMES = ('identity', 'clock', 'file_io', 'fd', 'vfs', 'pipe', 'unix', 'tty', 'net', 'poll', 'futex',
                       'sleep', 'signal', 'timer', 'mm', 'cow_fault', 'process', 'wait', 'affinity', 'hotplug',
                       'other')
# The families the kernel runs without the lock (smp-scaling WP6, the I/O
# families since WP7a, the signal calls since WP7b): none of their calls may
# reach it but a bail-out.
CONVERTED_FAMILIES = ('identity', 'clock', 'file_io', 'futex', 'sleep', 'mm', 'cow_fault', 'affinity',
                      'fd', 'vfs', 'pipe', 'unix', 'tty', 'net', 'poll', 'signal')
# Converted families a probe need not exercise: never under the kernel lock,
# but free only when the run writes them (hotplug: cpuN/online, WP7b).
CONVERTED_OPTIONAL_FAMILIES = ('hotplug',)
# The I/O families the probe's workers drive from every worker (metadata,
# pipe, socket pair, PTY and datagram rounds): with two or more CPUs each
# must have run free on two or more of them (OK_SMP_KERNEL_FREE_FAMILY_CPUS,
# WP7a).
SPREAD_FAMILIES = ('fd', 'vfs', 'pipe', 'unix', 'tty', 'net')
HOTPLUG = re.compile(rb'OK_SMP_HOTPLUG scope=hardware cycles=(\d+) failures=(\d+) cpu=(\d+)\r?\n')
HOTPLUG_USER = re.compile(rb'OK_SMP_HOTPLUG_USER scope=hardware((?: [a-z_]+=\d+)+)\r?\n')
HOTPLUG_USER_FIELDS = ('requests', 'offline', 'online', 'noop', 'failures', 'busy', 'orphaned', 'wedged',
                       'affinity_broken', 'max_us')
HOTPLUG_RECORDS = re.compile(rb'OK_SMP_HOTPLUG_RECORDS scope=hardware abandoned=(\d+) dropped_waiting=(\d+) '
                             rb'dropped_done=(\d+)\r?\n')
PINNED = re.compile(rb'SMP_STRESS_PINNED pid=(\d+) cpu=(\d+)\r?\n')
ONLINE_EIO = re.compile(rb'SMP_STRESS_ONLINE_EIO cpu=(\d+) site=([a-z]+)\r?\n')
HOTPLUG_FAIL = re.compile(rb'OK_SMP_HOTPLUG_FAIL scope=hardware failure=(\d+) cpu=(\d+) want=([01]) errno=(\d+) '
                          rb'reason=([a-z-]+) us=(\d+)\r?\n')
# The documented online failures of a loaded host: EIO, the CPU left offline.
TIMING_REASONS = ('tsc-absent', 'tsc-silent', 'tsc-loose', 'start-timeout')
EIO = 5
BROKEN = re.compile(rb'OK_SMP_AFFINITY_BROKEN pid=(\d+) tid=(\d+) cpu=(\d+)\r?\n')
# The kernel's first ext4 latch since boot (OK_EXT4_LATCH, printed once by the
# interrupt report): the site that quarantined the mount and the device status.
EXT4_LATCH = re.compile(rb'OK_EXT4_LATCH scope=hardware site=([a-z_]+) reason="([^"\r\n]*)"\r?\n')
HOTPLUG_BOOT = re.compile(rb'OK_SMP_HOTPLUG_BOOT scope=hardware cpu=1 stop=(\w+) parked_ipi=(\w+) '
                          rb'restart=(\w+) ipi=(\w+)\r?\n')
# Messages per round in the probe; files and forks are two per round.
MESSAGES = 4


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def receive(process, serial, done, deadline):
    while not done():
        if time.monotonic() > deadline:
            raise RuntimeError('timeout waiting for the guest')
        readable, _, _ = select.select([process.stdout], [], [], .1)
        if not readable:
            continue
        chunk = os.read(process.stdout.fileno(), 65536)
        if not chunk:
            raise RuntimeError('QEMU exited before the probe completed')
        # The stress transcript is long: scan only what arrived.
        tail = max(0, len(serial) - 64)
        serial.extend(chunk)
        if any(serial.find(bad, tail) >= 0 for bad in FAILURES):
            raise RuntimeError('guest or kernel failure in the stress transcript')


def cpu_counters(line):
    """{cpu: (user_entries, local_ticks, ipis_received, ipis_sent, shootdowns)} of one OK_SMP_CPUS line."""
    match = CPUS.fullmatch(line)
    counters = {}
    for token in match.group(2).decode().split():
        name, values = token.split('=')
        counters[int(name[3:])] = tuple(int(value) for value in values.split(':'))
    if len(counters) != int(match.group(1)):
        raise RuntimeError('OK_SMP_CPUS names a different number of CPUs than it reports online')
    return counters


def probe_entries(line, baseline, online):
    """User entries per CPU during the probe, from the probe's own OK_SMP_CPUS line.

    Every online CPU must have entered user code since `baseline`, the last
    report before the probe (None if there was none).
    """
    after = cpu_counters(line)
    if sorted(after) != list(range(online)):
        raise RuntimeError('OK_SMP_CPUS does not name CPUs 0..%d' % (online - 1))
    entered = {cpu: values[0] - (baseline.get(cpu, (0,))[0] if baseline else 0) for cpu, values in after.items()}
    idle = [cpu for cpu, value in entered.items() if value <= 0]
    if idle:
        raise RuntimeError('no user code entered on CPU %s during the probe' % ','.join(map(str, idle)))
    return after, entered


def kernel_free(line):
    """The fields of one OK_SMP_KERNEL line: debug, online, the named counters and per-CPU tuples."""
    match = KERNEL.fullmatch(line)
    if match is None:
        raise RuntimeError('OK_SMP_KERNEL line differs from the free-work report format')
    fields = dict(token.split('=') for token in match.group(3).decode().split())
    if tuple(fields) != KERNEL_FIELDS:
        raise RuntimeError('OK_SMP_KERNEL fields differ from the free-work report format')
    record = {name: int(value) for name, value in fields.items()}
    record.update(debug=int(match.group(1)), online=int(match.group(2)))
    cpus = {}
    for token in match.group(4).decode().split():
        name, values = token.split('=')
        cpus[int(name[3:])] = dict(zip(CPU_FIELDS, (int(value) for value in values.split(':'))))
    record['cpus'] = cpus
    return record


def named_counts(match, names, what):
    counts = {}
    for token in match.group(1).decode().split():
        name, value = token.split('=')
        if name in counts:
            raise RuntimeError(what + ' repeats ' + name)
        counts[name] = int(value)
    if tuple(counts) != names:
        raise RuntimeError(what + ' fields differ from the free-work report format')
    return counts


def kernel_checks(line):
    """debug and every counter of one OK_SMP_KERNEL_CHECKS line."""
    match = CHECKS.fullmatch(line)
    if match is None:
        raise RuntimeError('OK_SMP_KERNEL_CHECKS line differs from the report format')
    names = CHECK_NAMES if match.group(1) == b'1' else RELEASE_CHECK_NAMES
    counts = named_counts(re.match(rb'((?: [a-z_]+=\d+)+)', match.group(2)), names, 'OK_SMP_KERNEL_CHECKS')
    counts['debug'] = int(match.group(1))
    return counts


def ext4_latch(serial):
    """The kernel's OK_EXT4_LATCH line as {'site', 'reason', 'line'}, or None.

    A probe that fails with errno 5 on its files usually follows this latch;
    the line says which site latched and what the device reported."""
    match = EXT4_LATCH.search(serial)
    if match is None:
        return None
    return {'site': match.group(1).decode(), 'reason': match.group(2).decode(errors='replace'),
            'line': match.group(0).decode(errors='replace').strip()}


def check_free(record, kernel, free_syscalls, free_families, bkl_families, bail_families, checks, online, files,
               mode='debug', unlocked=True, family_cpus=None):
    """The kernel-free requirements for one passing probe run (spec section 5).

    `unlocked`: the kernel runs its unlocked rows free (--smp-sections on);
    off, the smp_unlocked=n arm, nothing may run free. `family_cpus`: on how
    many CPUs each family ran free (OK_SMP_KERNEL_FREE_FAMILY_CPUS), checked
    for SPREAD_FAMILIES with two or more CPUs.
    """
    problems = []
    debug = 1 if mode == 'debug' else 0
    for line, value in (('OK_SMP_KERNEL', kernel['debug']), ('OK_SMP_KERNEL_CHECKS', checks['debug'])):
        if value != debug:
            problems.append('%s debug=%d for a %s kernel' % (line, value, mode))
    if kernel['online'] != online:
        problems.append('OK_SMP_KERNEL online=%d, boot online=%d' % (kernel['online'], online))
    if kernel['lock_violations'] != 0:
        problems.append('lock_violations=%d' % kernel['lock_violations'])
    for name in CHECK_NAMES if checks['debug'] else RELEASE_CHECK_NAMES:
        if name == 'max_lock_depth':
            continue
        if checks[name] != 0:
            problems.append('%s=%d%s' % (name, checks[name], ' (a release counter)' if name in RELEASE_ASSERTS else ''))
    for depth in (kernel['max_lock_depth'], checks['max_lock_depth']):
        if depth > MAX_LOCK_DEPTH:
            problems.append('max_lock_depth=%d above %d' % (depth, MAX_LOCK_DEPTH))
    if unlocked:
        floors = dict(fsync=files, write=2 * files, read=2 * files, lseek=2 * files)
        for name, floor in floors.items():
            if free_syscalls[name] < floor:
                problems.append('free %s=%d below the probe floor %d' % (name, free_syscalls[name], floor))
        for name in CONVERTED_OPTIONAL_FAMILIES:
            if bkl_families[name] != 0:
                problems.append('converted family %s dispatched under the kernel lock %d times' %
                                (name, bkl_families[name]))
        for name in CONVERTED_FAMILIES:
            if bkl_families[name] != 0:
                problems.append('converted family %s dispatched under the kernel lock %d times' %
                                (name, bkl_families[name]))
            if free_families[name] <= 0:
                problems.append('converted family %s never ran free (bail-outs %d)' % (name, bail_families[name]))
        if sum(bail_families.values()) != kernel['bail_outs']:
            problems.append('OK_SMP_KERNEL_BAIL_FAMILIES total %d differs from bail_outs=%d' %
                            (sum(bail_families.values()), kernel['bail_outs']))
        if kernel['free_syscalls'] <= 0:
            problems.append('free_syscalls=0')
        if online >= 2:
            running = [cpu for cpu, values in kernel['cpus'].items() if values['free'] > 0]
            if len(running) < 2:
                problems.append('free syscalls ran on %d CPU(s), not two or more' % len(running))
            if kernel['free_concurrent'] <= 0:
                problems.append('free_concurrent=0')
            if kernel['max_free_parallel'] < 2:
                problems.append('max_free_parallel=%d' % kernel['max_free_parallel'])
            if family_cpus is not None:
                for name in SPREAD_FAMILIES:
                    if family_cpus[name] < 2:
                        problems.append('family %s ran free on %d CPU(s), not two or more' %
                                        (name, family_cpus[name]))
    else:
        for name in ('free_syscalls', 'free_steps', 'bail_outs', 'free_concurrent', 'free_witnessed'):
            if kernel[name] != 0:
                problems.append('%s=%d in a kernel that forces the lock' % (name, kernel[name]))
        if any(free_families.values()) or any(free_syscalls.values()) or any(bail_families.values()):
            problems.append('free families or bail-outs in a kernel that forces the lock: %r %r' %
                            ({name: value for name, value in free_families.items() if value},
                             {name: value for name, value in bail_families.items() if value}))
    record['free_requirements'] = 'pass' if not problems else problems
    if problems:
        raise RuntimeError('kernel-free requirements failed: ' + '; '.join(problems))


def tcg_threads(pid):
    """QEMU's TCG vCPU threads by name: 'CPU n/TCG' per vCPU is multi-threaded TCG."""
    names = []
    try:
        for task in sorted(Path('/proc/%d/task' % pid).iterdir()):
            names.append((task / 'comm').read_text().strip())
    except OSError:
        return 'unknown', []
    tcg = [name for name in names if name.endswith('/TCG')]
    if tcg and all(name.startswith('CPU ') for name in tcg):
        mode = 'multi-threaded-tcg' if len(tcg) > 1 else 'single-vcpu-tcg'
    elif tcg:
        mode = 'single-threaded-tcg'
    else:
        mode = 'unknown'
    return mode, tcg


def hotplug_cycles(serial, final, cpus, baseline=None):
    """The kernel's CPU hotplug cycles: {cycles, failures, cpu, probe_cycles}
    of `final`, the OK_SMP_HOTPLUG line of the probe's exit report.

    Every OK_SMP_HOTPLUG line in `serial` is cumulative: counters never go
    back and the CPU stays the same. `final` must show failures=0 and a
    secondary CPU below `cpus`, and more cycles than `baseline`, the last
    OK_SMP_HOTPLUG line before the probe started (None: none printed, 0
    cycles): cycling began at userland start, so only cycles beyond the
    baseline ran under the probe's load.
    """
    reports = [tuple(int(value) for value in match.groups()) for match in HOTPLUG.finditer(serial)]
    for previous, current in zip(reports, reports[1:]):
        if current[0] < previous[0] or current[1] < previous[1] or current[2] != previous[2]:
            raise RuntimeError('OK_SMP_HOTPLUG counters went back or its CPU changed')
    cycles, failures, cpu = (int(value) for value in final.groups())
    before = int(baseline.group(1)) if baseline is not None else 0
    if failures != 0 or not 1 <= cpu < cpus:
        raise RuntimeError(f'CPU hotplug cycles={cycles} failures={failures} cpu={cpu}')
    if cycles <= before:
        raise RuntimeError(f'no CPU hotplug cycle during the probe: cycles={cycles}, {before} before it')
    return dict(cycles=cycles, failures=failures, cpu=cpu, probe_cycles=cycles - before)


def hotplug_boot(serial):
    """The boot test point's OK_SMP_HOTPLUG_BOOT line, or None when the kernel
    printed none. Printed at most once, and every check must pass."""
    if serial.count(b'OK_SMP_HOTPLUG_BOOT ') == 0:
        return None
    lines = HOTPLUG_BOOT.findall(serial)
    if len(lines) != 1 or serial.count(b'OK_SMP_HOTPLUG_BOOT ') != 1:
        raise RuntimeError('expected one complete OK_SMP_HOTPLUG_BOOT line')
    if any(verdict != b'pass' for verdict in lines[0]):
        raise RuntimeError('CPU hotplug boot test point failed: ' + b' '.join(lines[0]).decode())
    return HOTPLUG_BOOT.search(serial).group(0).decode().strip()


def user_hotplug(serial, result, counts, online):
    """The --user-hotplug requirements for one passing probe run."""
    names = ('hotplug_cycles', 'pinned', 'racing', 'killed', 'killed_filed', 'refusals')
    if any(name not in counts for name in names):
        raise RuntimeError('the probe did not run its hotplug controller')
    probe = {name: int(counts[name]) for name in names}
    # A killed writer whose CPU still went offline had filed its request. With
    # two CPUs the controller cannot run while CPU 0 stops the other one, so
    # it can only kill a writer holding an unconsumed result, which races
    # the writer's own re-dispatch; three or more CPUs also kill writers that
    # still wait while their CPU stops.
    if (probe['hotplug_cycles'] < 2 or probe['pinned'] < 1 or probe['racing'] < 1 or probe['killed'] < 1 or
            (online >= 3 and probe['killed_filed'] < 1) or probe['refusals'] != 5):
        raise RuntimeError('hotplug controller counts too low: %r' % probe)
    pinned = [(int(pid), int(cpu)) for pid, cpu in PINNED.findall(serial)]
    broken = [(int(pid), int(tid), int(cpu)) for pid, tid, cpu in BROKEN.findall(serial)]
    if len(pinned) != probe['pinned']:
        raise RuntimeError('SMP_STRESS_PINNED lines differ from the pinned count')
    for pid, cpu in pinned:
        if not 1 <= cpu < online or (pid, pid, cpu) not in broken:
            raise RuntimeError(f'no OK_SMP_AFFINITY_BROKEN line names pinned child {pid} on CPU {cpu}')
    reports = list(HOTPLUG_USER.finditer(serial[result.end():]))
    if not reports:
        raise RuntimeError('no OK_SMP_HOTPLUG_USER report after the probe')
    fields = {}
    for token in reports[-1].group(1).decode().split():
        name, value = token.split('=')
        fields[name] = int(value)
    if tuple(fields) != HOTPLUG_USER_FIELDS:
        raise RuntimeError('OK_SMP_HOTPLUG_USER fields differ from the report format')
    problems = []
    if fields['wedged']:
        problems.append('wedged=%d' % fields['wedged'])
    # Each failure once, none lost, each an online write's EIO for a timing reason.
    failed = [dict(number=int(number), cpu=int(cpu), want=int(want), errno=int(error), reason=reason.decode(),
                   us=int(us)) for number, cpu, want, error, reason, us in HOTPLUG_FAIL.findall(serial)]
    if serial.count(b'OK_SMP_HOTPLUG_FAIL ') != len(failed):
        problems.append('incomplete OK_SMP_HOTPLUG_FAIL line')
    if [failure['number'] for failure in failed] != list(range(1, fields['failures'] + 1)):
        problems.append('failures=%d but OK_SMP_HOTPLUG_FAIL numbers %r' % (
            fields['failures'], [failure['number'] for failure in failed]))
    for failure in failed:
        if (failure['want'] != 1 or failure['errno'] != EIO or failure['reason'] not in TIMING_REASONS or
                not 1 <= failure['cpu'] < online):
            problems.append('hotplug failure %r is not an online timing failure' % failure)
    announced = [(int(cpu), site.decode()) for cpu, site in ONLINE_EIO.findall(serial)]
    if serial.count(b'SMP_STRESS_ONLINE_EIO ') != len(announced):
        problems.append('incomplete SMP_STRESS_ONLINE_EIO line')
    for cpu in sorted({cpu for cpu, _ in announced}):
        seen = sum(1 for each, _ in announced if each == cpu)
        reported = sum(1 for failure in failed if failure['cpu'] == cpu)
        if seen > reported:
            problems.append('%d online EIO on CPU %d, kernel reported %d failures' % (seen, cpu, reported))
    if len(failed) > len(announced) + probe['killed']:
        problems.append('%d failures, %d announced and %d kills' % (len(failed), len(announced), probe['killed']))
    # Every cycle takes each secondary offline once; a writer killed before
    # its request was filed takes nothing offline.
    floor = probe['hotplug_cycles'] * (online - 1) - probe['killed']
    if fields['offline'] < floor or fields['online'] != fields['offline']:
        problems.append('offline=%d online=%d for %d cycles of %d secondaries' % (
            fields['offline'], fields['online'], probe['hotplug_cycles'], online - 1))
    if fields['affinity_broken'] < probe['pinned']:
        problems.append('affinity_broken=%d below %d pinned' % (fields['affinity_broken'], probe['pinned']))
    if fields['orphaned'] > probe['killed']:
        problems.append('orphaned=%d above %d kills' % (fields['orphaned'], probe['killed']))
    records = list(HOTPLUG_RECORDS.finditer(serial[result.end():]))
    if not records:
        raise RuntimeError('no OK_SMP_HOTPLUG_RECORDS report after the probe')
    abandoned, waiting, done = (int(value) for value in records[-1].groups())
    # A writer killed in its uninterruptible wait leaves its request armed
    # (dropped_waiting) or, while CPU 0 runs it, abandoned: the service still
    # changes the CPU, frees the request and completes nothing. With three or
    # more CPUs the controller aims kills at that wait from another CPU, and
    # some land while CPU 0 runs the request.
    if online >= 3 and abandoned < 1:
        problems.append('abandoned=%d dropped_waiting=%d: no writer was killed while CPU 0 ran its request' % (
            abandoned, waiting))
    if abandoned + waiting + done + fields['orphaned'] > probe['killed']:
        problems.append('abandoned=%d dropped_waiting=%d dropped_done=%d orphaned=%d above %d kills' % (
            abandoned, waiting, done, fields['orphaned'], probe['killed']))
    if problems:
        raise RuntimeError('user hotplug requirements failed: ' + '; '.join(problems))
    return dict(probe=probe, kernel=fields, records=dict(abandoned=abandoned, dropped_waiting=waiting, dropped_done=done), pinned=pinned,
                failures=failed, online_eio=announced,
                line=reports[-1].group(0).decode().strip() + ' ' + records[-1].group(0).decode().strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--arch', choices=ARCH_TRIPLES, required=True)
    parser.add_argument('--mode', choices=('debug', 'release'), required=True)
    for name in ('qemu', 'kernel', 'kernel-sdk', 'rootfs-tree', 'probe', 'musl-build', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--smp', type=int, default=2, help='QEMU vCPUs (default 2)')
    # The kernel's 16 system-wide stream buffers bound the probe to six workers.
    parser.add_argument('--workers', type=int, default=6, help='concurrent probe workers (1-6, default 6)')
    parser.add_argument('--rounds', type=int, default=40, help='rounds per worker (default 40)')
    parser.add_argument('--allow-up', action='store_true',
                        help='development only: accept a UP boot on an SMP profile and skip the per-CPU check')
    parser.add_argument('--require-hotplug', action='store_true',
                        help='the kernel must report CPU hotplug cycles (built with smp_hotplug_test)')
    parser.add_argument('--user-hotplug', action='store_true',
                        help='also cycle secondary CPUs through /sys/devices/system/cpu (SMP profiles, 2+ vCPUs)')
    parser.add_argument('--timeout', type=float, default=600)
    # journalled: the scratch root is the journalled image the durable ext4
    # writer mounts (JBD2, batches, page-cache write-back); the probe's file
    # races then exercise that writer off the big kernel lock.
    parser.add_argument('--ext4-format', choices=('legacy', 'journalled'), default='legacy')
    parser.add_argument('--smp-sections', choices=('on', 'off'), default='on',
                        help='the kernel runs its unlocked syscall rows without the big kernel lock (on, the '
                             'default) or was built with smp_unlocked=n, which forces every row under it (off)')
    args = parser.parse_args()
    if not 1 <= args.smp <= SMP_MAX_CPUS:
        raise SystemExit(f'--smp must be from 1 to {SMP_MAX_CPUS}')
    if args.user_hotplug and args.require_hotplug:
        raise SystemExit('--user-hotplug is incompatible with --require-hotplug: the knob makes its CPU EBUSY')
    if args.user_hotplug and (args.arch not in SMP_PROFILES or args.smp < 2 or args.allow_up):
        raise SystemExit('--user-hotplug needs x86_64, aarch64 or rv64 with two or more vCPUs')
    if not 1 <= args.workers <= 6 or not 1 <= args.rounds <= 10000:
        raise SystemExit('--workers must be from 1 to 6 and --rounds from 1 to 10000')
    validate_sdk(args.kernel_sdk.resolve(), args.arch, args.mode)
    musl = admit_musl_build(args.musl_build.resolve(), args.arch)
    manifest_path = args.probe.resolve().parent / 'manifest.json'
    manifest = json.loads(manifest_path.read_text())
    if (manifest.get('architecture') != args.arch or manifest.get('mode') != args.mode or
            manifest.get('status') != 'built-not-executed' or manifest.get('executed') is not False or
            manifest.get('source_manifest_sha256') != sha(args.musl_build.resolve() / 'manifest.json') or
            musl['mode'] != args.mode or manifest.get('elf_sha256') != sha(args.probe.resolve()) or
            manifest.get('probe_sha256') != sha(TOOLS.parent / 'tests/musl/smp_stress.c')):
        raise ValueError('stress probe is not the exact mode-matching musl build of tests/musl/smp_stress.c')
    inspect_elf(args.probe.resolve(), args.arch)
    if args.probe.read_bytes()[7] != 3:
        raise ValueError('stress probe lacks the Linux ELF personality')
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    root = out / 'root'
    shutil.copytree(args.rootfs_tree.resolve(), root, symlinks=True)
    shutil.copy2(args.probe.resolve(), root / 'bin/smp-stress')
    (root / 'bin/smp-stress').chmod(0o755)
    disk = out / 'rootfs.ext4.img'
    with (out / 'package.log').open('xb') as log:
        subprocess.run([sys.executable, '-B', str(TOOLS / 'mkext4.py'), '--root', str(root), '--out', str(disk),
                        '--format', args.ext4_format], check=True, stdout=log, stderr=subprocess.STDOUT)
    kernel = out / 'kernel-input.bin'
    shutil.copy2(args.kernel.resolve(), kernel)
    # The native PPC profile is single-CPU; command_for refuses more vCPUs there.
    command = command_for(args.qemu.resolve(), args.arch, kernel, disk, 'none', native_profile=True, cpus=args.smp)
    # Named host threads let the receipt record QEMU's TCG thread mode.
    command += ['-name', 'smp-stress,debug-threads=on']
    record = dict(schema=1, architecture=args.arch, mode=args.mode, scope='actual-static-musl-qemu-smp-stress',
                  status='running', command=command, cpus=args.smp, smp=args.smp > 1, allow_up=args.allow_up,
                  workers=args.workers, rounds=args.rounds, smp_sections=args.smp_sections,
                  ext4_format=args.ext4_format,
                  require_hotplug=args.require_hotplug, user_hotplug=args.user_hotplug,
                  sdk_manifest_sha256=sha(args.kernel_sdk.resolve() / 'manifest.json'),
                  musl_manifest_sha256=sha(args.musl_build.resolve() / 'manifest.json'),
                  probe_manifest_sha256=sha(manifest_path), probe_sha256=sha(args.probe.resolve()),
                  kernel_sha256=sha(kernel), qemu_sha256=sha(args.qemu.resolve()), input_disk_sha256=sha(disk),
                  script_sha256=sha(Path(__file__)), physical=False)
    serial = bytearray()
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        began = time.monotonic()
        receive(process, serial, lambda: b'OK_DISTRIBUTION boot=complete' in serial and PROMPT in serial,
                time.monotonic() + args.timeout)
        record['boot_seconds'] = round(time.monotonic() - began, 2)
        record['accelerator'], record['tcg_threads'] = tcg_threads(process.pid)
        start = len(serial)
        boot = SMP.findall(serial)
        if len(boot) != 1:
            raise RuntimeError(f'expected one kernel OK_SMP hardware line before the prompt, saw {len(boot)}')
        record['kernel_smp'] = boot[0].decode().strip()
        if args.ext4_format == 'journalled':
            storage = re.search(rb'OK_STORAGE [^\r\n]*writer=durable[^\r\n]*', serial)
            if not storage:
                raise RuntimeError('the journalled scratch root was not mounted by the durable writer')
            record['storage'] = storage.group(0).decode().strip()
        fields = smp_fields(record['kernel_smp'])
        problem = smp_problem(fields, args.arch, args.smp, allow_up=args.allow_up)
        if problem:
            raise RuntimeError('kernel SMP report does not fit the guest: ' + problem)
        online = int(fields['online'])
        record['online_cpus'] = online
        if (boot_hotplug := hotplug_boot(serial)) is not None:
            if online < 2:
                raise RuntimeError('kernel printed OK_SMP_HOTPLUG_BOOT for a UP boot')
            record['kernel_smp_hotplug_boot'] = boot_hotplug
        # Counters are cumulative: the last report before the probe is its baseline.
        baseline = list(re.finditer(CPUS, serial))
        baseline = cpu_counters(baseline[-1].group(0)) if baseline else None
        hotplug_baseline = list(HOTPLUG.finditer(serial))
        hotplug_baseline = hotplug_baseline[-1] if hotplug_baseline else None

        process.stdin.write(b'/bin/smp-stress %d %d%s\n' % (args.workers, args.rounds,
                                                          b' hotplug' if args.user_hotplug else b''))
        process.stdin.flush()
        began = time.monotonic()
        state = {'result': None, 'scanned': start}

        # The probe's exit prints the kernel's report; wait for it as well.
        def finished():
            if state['result'] is None:
                state['result'] = RESULT.search(serial, max(start, state['scanned'] - 256))
                state['scanned'] = len(serial)
                if state['result'] is None:
                    return False
            match = state['result']
            after = serial[match.end():]
            if PROMPT not in after:
                return False
            if match.group(1) != b'PASS':
                return True
            hotplug = args.require_hotplug or HOTPLUG.search(serial) is not None
            return (LATENCY.search(after) is not None and (online < 2 or CPUS.search(after) is not None) and
                    BAIL_FAMILIES.search(after) is not None and FAMILY_CPUS.search(after) is not None and
                    CHECKS.search(after) is not None and
                    (not hotplug or HOTPLUG.search(after) is not None) and
                    (not args.user_hotplug or (HOTPLUG_USER.search(after) is not None and
                                               HOTPLUG_RECORDS.search(after) is not None)))
        receive(process, serial, finished, time.monotonic() + args.timeout)
        record['probe_seconds'] = round(time.monotonic() - began, 2)
        result = state['result']
        record['result'] = result.group(0).decode().strip()
        record['transcript_bytes'] = len(serial)
        if result.group(1) != b'PASS' or result.group(2).decode() != args.arch:
            latch = ext4_latch(serial)
            raise RuntimeError('stress probe failed: ' + record['result'] +
                               (' after ' + latch['line'] if latch else ''))
        counts = dict(token.split('=') for token in result.group(3).decode().split())
        total = args.workers * args.rounds
        expected = dict(workers=args.workers, rounds=args.rounds, files=2 * total, messages=MESSAGES * total,
                        forks=2 * total)
        expected.update(metadata=total, pipes=total, ptys=total, mm=args.workers * (args.rounds // 8))
        if any(int(counts.get(name, -1)) != value for name, value in expected.items()):
            raise RuntimeError('stress probe counts differ from the requested run: ' + record['result'])
        if int(counts.get('udp', -1)) + int(counts.get('udp_nolink', -1)) != total:
            raise RuntimeError('stress probe datagram rounds differ from the requested run: ' + record['result'])
        record['udp_rounds'] = dict(sent=int(counts['udp']), no_link=int(counts['udp_nolink']))
        record['guest_seconds'] = float(counts['seconds'])

        # The report the probe's own exit prints; its workers' exits print earlier ones.
        reports = list(re.finditer(CPUS, serial[result.end():]))
        if online < 2:
            if reports:
                raise RuntimeError('kernel printed OK_SMP_CPUS for a UP boot')
            record['per_cpu_user_entries'] = 'skipped-up'
        else:
            line = reports[-1].group(0)
            record['kernel_smp_cpus'] = line.decode().strip()
            if baseline is not None:
                record['baseline_user_entries'] = {str(cpu): values[0] for cpu, values in baseline.items()}
            after, entered = probe_entries(line, baseline, online)
            record['cpu_counters'] = {str(cpu): dict(zip(('user_entries', 'local_ticks', 'ipis_received',
                                                          'ipis_sent', 'shootdowns'), values))
                                      for cpu, values in after.items()}
            record['probe_user_entries'] = {str(cpu): value for cpu, value in entered.items()}
            record['per_cpu_user_entries'] = 'pass'
        # The report the probe's own exit prints, as for OK_SMP_CPUS.
        tail = serial[result.end():]
        if b'OK_SMP_KERNEL_DECLINES' in serial or b'OK_SMP_KERNEL_FAMILIES' in serial:
            raise RuntimeError('the kernel printed the section report format, not the free-work one')
        kernels = list(re.finditer(KERNEL, tail))
        named = list(re.finditer(FREE_SYSCALLS, tail))
        free_families = list(re.finditer(FREE_FAMILIES, tail))
        bkl_families = list(re.finditer(BKL_FAMILIES, tail))
        bail_families = list(re.finditer(BAIL_FAMILIES, tail))
        family_cpus = list(re.finditer(FAMILY_CPUS, tail))
        checks = list(re.finditer(CHECKS, tail))
        if (not kernels or not named or not free_families or not bkl_families or not bail_families or
                not family_cpus or not checks):
            raise RuntimeError('no complete OK_SMP_KERNEL report after the probe')
        kernel = kernel_free(kernels[-1].group(0))
        named_counts_ = named_counts(named[-1], FAMILY_NAMES, 'OK_SMP_KERNEL_FREE_SYSCALLS')
        free_counts = named_counts(free_families[-1], KERNEL_FAMILY_NAMES, 'OK_SMP_KERNEL_FREE_FAMILIES')
        bkl_counts = named_counts(bkl_families[-1], KERNEL_FAMILY_NAMES, 'OK_SMP_KERNEL_BKL_FAMILIES')
        bail_counts = named_counts(bail_families[-1], KERNEL_FAMILY_NAMES, 'OK_SMP_KERNEL_BAIL_FAMILIES')
        cpu_counts = named_counts(family_cpus[-1], KERNEL_FAMILY_NAMES, 'OK_SMP_KERNEL_FREE_FAMILY_CPUS')
        check_counts = kernel_checks(checks[-1].group(0))
        record['kernel_free_line'] = kernels[-1].group(0).decode().strip()
        record['kernel_free'] = kernel
        record['kernel_free_syscalls'] = named_counts_
        record['kernel_free_families'] = free_counts
        record['kernel_bkl_families'] = bkl_counts
        record['kernel_bail_families'] = bail_counts
        record['kernel_free_family_cpus'] = cpu_counts
        record['kernel_checks'] = check_counts
        check_free(record, kernel, named_counts_, free_counts, bkl_counts, bail_counts, check_counts, online,
                   int(counts['files']), args.mode, args.smp_sections == 'on', cpu_counts)
        cycles = list(HOTPLUG.finditer(serial[result.end():]))
        if cycles:
            if online < 2:
                raise RuntimeError('kernel printed OK_SMP_HOTPLUG for a UP boot')
            record['kernel_smp_hotplug'] = cycles[-1].group(0).decode().strip()
            if hotplug_baseline is not None:
                record['kernel_smp_hotplug_baseline'] = hotplug_baseline.group(0).decode().strip()
            record['hotplug'] = hotplug_cycles(serial, cycles[-1], online, hotplug_baseline)
        elif args.require_hotplug or HOTPLUG.search(serial):
            raise RuntimeError('the probe exit report lacks OK_SMP_HOTPLUG')
        if args.user_hotplug:
            if HOTPLUG.search(serial):
                raise RuntimeError('a kernel built with the smp_hotplug_test knob cannot run --user-hotplug')
            record['user_hotplug_result'] = user_hotplug(serial, result, counts, online)
        record['status'] = 'pass'
    except BaseException as error:
        record.update(status='fail', failure=repr(error))
        raise
    finally:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        process.stdin.close()
        process.stdout.close()
        (out / 'serial.log').write_bytes(serial)
        record['serial_sha256'] = sha(out / 'serial.log')
        # Any ext4 latch, failed run or not, goes into the receipt.
        if (latch := ext4_latch(serial)) is not None:
            record['ext4_latch'] = latch
        (out / 'result.json').write_text(json.dumps(record, indent=2, sort_keys=True) + '\n')
    print('PASS ' + args.arch + '/' + args.mode + ' smp=' + str(args.smp) +
          (' allow-up' if args.allow_up else '') + ': ' + record['result'])
    print(record['kernel_smp'])
    if 'kernel_smp_cpus' in record:
        print(record['kernel_smp_cpus'])
    if 'kernel_free_line' in record:
        print(record['kernel_free_line'])
    print('accelerator=' + record['accelerator'])
    if 'kernel_smp_hotplug' in record:
        print(record['kernel_smp_hotplug'])
    if 'user_hotplug_result' in record:
        print(record['user_hotplug_result']['line'])


if __name__ == '__main__':
    main()
