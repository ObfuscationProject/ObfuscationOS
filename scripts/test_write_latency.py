#!/usr/bin/env python3
"""Run tests/musl/write_latency.c as /init on a disposable journalled root.

Use the x86_64 distro kernel.bin and the matching rootfs-desktop directory.
Build the probe with tools/build_musl_probe.py --source tests/musl/write_latency.c
and pass --probe OUT/bootstrap.elf. The output directory must be new.
"""
import argparse
from bisect import bisect_left
from contextlib import ExitStack
import hashlib
import json
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import sys
import time

from qemu_distro import command_for, smp_fields, smp_problem
from test_smp_stress import CHECKS, MAX_LOCK_DEPTH, kernel_checks

ROOT = Path(__file__).resolve().parents[1]
PHASES = ('idle', 'bulk', 'fsync', 'small', 'setup', 'slow', 'drain')
FAILURES = (b'WRITE_FAIL', b'OK_TEST_FAIL', b'OK_EXT4_LATCH', b'KERNEL PANIC', b'ASSERTION FAILED',
            b'OK_WINDOW_COMPOSITOR fail=', b'OK_SMP_KERNEL_VIOLATION', b'OK_SMP_KERNEL_ASSERT',
            b'OK_SMP_CHECK_SITE', b'OK_SMP_RCU_SITE', b'OK_STORAGE_HOUSEKEEPING failed=')


class Monitor:
    """QMP over a pair of private FIFOs. Serial stays on stdio."""
    def __init__(self, out, deadline, proc, stack):
        self.deadline = deadline
        self.proc = proc
        self.rx = stack.enter_context((out / 'qmp.out').open('r+b', buffering=0))
        self.tx = stack.enter_context((out / 'qmp.in').open('r+b', buffering=0))
        self.data = b''
        if 'QMP' not in self.receive():
            raise RuntimeError('missing QMP greeting')
        self.command('qmp_capabilities')

    def receive(self):
        while b'\n' not in self.data:
            if time.monotonic() >= self.deadline or self.proc.poll() is not None:
                raise RuntimeError('QEMU stopped answering')
            if select.select([self.rx], [], [], 1)[0]:
                self.data += self.rx.read(65536)
        line, self.data = self.data.split(b'\n', 1)
        return json.loads(line)

    def command(self, name, **arguments):
        self.tx.write(json.dumps(dict(execute=name, arguments=arguments)).encode() + b'\n')
        while True:
            reply = self.receive()
            if 'return' in reply:
                return reply['return']
            if 'error' in reply:
                raise RuntimeError(reply['error'])


def package(args, out):
    manifest = json.loads((args.probe.parent / 'manifest.json').read_text())
    for key, path in [('elf_sha256', args.probe), ('probe_sha256', ROOT / 'tests/musl/write_latency.c')]:
        if hashlib.sha256(path.read_bytes()).hexdigest() != manifest[key]:
            raise ValueError(f'probe manifest mismatch for {path}')
    if manifest['architecture'] != 'x86_64' or args.probe.read_bytes()[7] != 3:
        raise ValueError('expected the x86_64 musl probe')
    root = out / 'root'
    for d in ('dev', 'bin', 'etc', 'run', 'tmp', 'var', 'home', 'root', 'boot'):
        (root / d).mkdir(parents=True)
    for src, dest in [(args.probe, 'init'), (args.desktop / 'bin/window-compositor', 'bin/window-compositor')]:
        shutil.copyfile(src, root / dest)
        (root / dest).chmod(0o755)
    shutil.copytree(args.desktop / 'usr/share/fonts', root / 'usr/share/fonts')
    disk = out / 'disk.img'
    subprocess.run([sys.executable, '-B', str(ROOT / 'tools/mkext4.py'), '--root', str(root),
                    '--out', str(disk), '--size', '448M', '--format', 'journalled'], check=True)
    return disk


class HostWait:
    """Bound time the sole vCPU was runnable but descheduled by a Linux host."""

    def __init__(self, proc, qmp):
        self.samples = []
        self.origin = None
        self.throttle = None
        tid = qmp.command('query-cpus-fast')[0]['thread-id']
        self.path = Path(f'/proc/{proc.pid}/task/{tid}/schedstat')

    def sample(self):
        if self.path is None:
            return
        try:
            runtime, wait, _ = map(int, self.path.read_text().split())
        except (OSError, ValueError, IndexError):
            self.path = None
            return
        now = time.monotonic_ns() // 1000
        if self.origin is None:
            self.origin = now
        self.samples.append((now - self.origin, wait // 1000, runtime))

    def delay(self, start, elapsed, setup):
        # Use only complete sampling intervals inside the gap. Guest
        # halts and sleeping device waits do not accrue run-queue time.
        if self.origin is None or self.throttle is None:
            return 0
        # Align WRITE_READY to idle. Leave one poll plus the measured
        # drift at WRITE_THROTTLE on both sides of the interval.
        margin = 50_000 + abs(self.throttle - self.origin - setup)
        first = bisect_left(self.samples, (start + margin,))
        last = bisect_left(self.samples, (start + elapsed - margin,)) - 1
        if first >= last:
            return 0
        # The first dispatch may charge time queued before the gap.
        pos = first + 1
        while pos < last and self.samples[pos][2] == self.samples[first][2]:
            pos += 1
        return max(0, min(elapsed, self.samples[last][1] - self.samples[pos][1]))


def check(serial, cpus, host=None):
    if any(marker in serial for marker in FAILURES) or b'WRITE_DONE' not in serial:
        raise RuntimeError('failed or incomplete guest run')
    lines = serial.decode(errors='replace').splitlines()
    smp = next((smp_fields(line) for line in lines if smp_fields(line)), {})
    problem = smp_problem(smp, 'x86_64', cpus)
    if problem:
        raise RuntimeError(problem)
    if not any('writer=durable' in line and 'writeback=page-cache' in line for line in lines):
        raise RuntimeError('missing durable write-back root')
    if b'OK_WINDOW_COMPOSITOR ready display=virtio-gpu0 ' not in serial:
        raise RuntimeError('compositor did not start')
    # Default builds only emit this report on a violation.
    if serial.count(b'OK_SMP_KERNEL_CHECKS ') != len(CHECKS.findall(serial)):
        raise RuntimeError('bad kernel check report')
    for report in CHECKS.finditer(serial):
        counts = kernel_checks(report[0])
        if counts.pop('max_lock_depth') > MAX_LOCK_DEPTH or any(n for k, n in counts.items() if k != 'debug'):
            raise RuntimeError(report[0])
    rows = {}
    for line in lines:
        if line.startswith('WRITE_GAP '):
            print(f'cpus={cpus} {line}', flush=True)
            fields = dict(re.findall(r'(\w+)=(\w+)', line))
            phase = fields.pop('phase')
            if phase in rows:
                raise RuntimeError(f'duplicate phase {phase}')
            rows[phase] = {k: int(v) for k, v in fields.items()}
    if tuple(rows) != PHASES or rows['slow']['us'] + rows['drain']['us'] < 10000000:
        raise RuntimeError('missing phases or disk throttle')

    def delay(start, duration):
        if host is None:
            return 0
        origin = rows['idle']['start']
        return host.delay(start - origin, duration, rows['setup']['start'] - origin)

    for phase, row in rows.items():
        elapsed = row['us'] - delay(row['start'], row['us'])
        for count, gap, at in [('frames', 'frame_us', 'frame_at'), ('wakes', 'wake_us', 'wake_at')]:
            if not row[gap] or not row[count] or not row['us']:
                raise RuntimeError(f'empty {phase} measurement')
            # Two synchronous writes at one per second cost about two seconds.
            # Allow extra host jitter in the much longer unthrottled run.
            limit = 1_500_000 if phase == 'drain' else 2_500_000
            wait = delay(row[at], row[gap])
            if host and phase in ('bulk', 'drain'):
                print(f'cpus={cpus} {phase} {gap}={row[gap]} host_run_queue_us={wait}', flush=True)
            if row[gap] - wait > limit or elapsed > row[count] * 250_000:
                raise RuntimeError(f'{phase} on {cpus} vCPU(s) exceeded the {gap} limit or made too little progress')


def run(args, disk, cpus):
    out = args.out / str(cpus)
    out.mkdir()
    image = out / 'root.img'
    shutil.copyfile(disk, image)
    command = command_for(args.qemu.resolve(), 'x86_64', args.kernel.resolve(), image, 'none',
                          native_profile=True, cpus=cpus)
    # At one write per second, bound the queue below the five-second device timeout.
    index = command.index('virtio-blk-pci,drive=fsdisk')
    command[index] += ',queue-size=4'
    for name in ('qmp.in', 'qmp.out'):
        os.mkfifo(out / name, 0o600)
    command += ['-accel', 'tcg,tb-size=256', '-device', 'virtio-gpu-pci,id=gpu0', '-qmp', 'pipe:qmp']
    deadline = time.monotonic() + args.timeout
    serial = bytearray()
    proc = subprocess.Popen(command, cwd=out, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    stack = ExitStack()
    stack.callback(proc.stdin.close)
    stack.callback(proc.stdout.close)
    try:
        qmp = Monitor(out, deadline, proc, stack)
        # A descheduled vCPU need not stall an SMP guest. Keep raw limits there.
        host = HostWait(proc, qmp) if cpus == 1 and sys.platform == 'linux' else None
        limited = False
        while b'WRITE_DONE' not in serial:
            if time.monotonic() >= deadline:
                raise RuntimeError('guest timed out')
            if host and b'WRITE_READY' in serial:
                host.sample()
            if not select.select([proc.stdout], [], [], 0.05 if host else 1)[0]:
                continue
            chunk = os.read(proc.stdout.fileno(), 8192)
            if not chunk:
                raise RuntimeError(f'guest exited with status {proc.wait()}')
            serial.extend(chunk)
            if any(marker in serial for marker in FAILURES):
                raise RuntimeError(f'guest failed, see {out / "serial.log"}')
            if not limited and b'WRITE_THROTTLE' in serial:
                if host:
                    host.throttle = time.monotonic_ns() // 1000
                qmp.command('block_set_io_throttle', device='fsdisk', bps=0, bps_rd=0, bps_wr=1048576,
                            iops=0, iops_rd=0, iops_wr=1)
                limited = True
                if b'WRITE_SLOW' in serial:
                    raise RuntimeError('missed throttle window')
        if not limited or b'WRITE_SLOW' not in serial:
            raise RuntimeError('missing throttle handshake')
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        stack.close()
        (out / 'serial.log').write_bytes(serial)
    check(serial, cpus, host)
    subprocess.run(['e2fsck', '-fn', image], check=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('kernel', 'qemu', 'desktop', 'probe', 'out'):
        p.add_argument('--' + name, required=True, type=Path)
    p.add_argument('--timeout', type=int, default=1200)
    p.add_argument('--smp', type=int, nargs='+', default=[1, 4], choices=(1, 4))
    args = p.parse_args()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True)
    disk = package(args, args.out)
    for cpus in args.smp:
        run(args, disk, cpus)


if __name__ == '__main__':
    main()
