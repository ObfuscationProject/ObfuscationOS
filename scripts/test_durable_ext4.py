#!/usr/bin/env python3
"""Journalled ext4 root on a guest disk: kill the guest mid-workload, reboot,
replay, check atomicity and offline consistency (scope=hardware, QEMU).

  test_durable_ext4.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img
                       --out DIR [--rounds N] [--seed S] [--timeout T]

The rootfs is the default journalled `rootfs-ext4` image; the kernel must mount
it with its durable writer (OK_STORAGE ... writer=durable).

1. Baseline boot: files, a hard link, a symlink and a directory, then `sync`;
   `e2fsck -fn` must be clean.
2. Per round: a burst of creates (one transaction each) is typed without
   waiting, and the QEMU process is killed after a seeded delay, with no sync.
   QEMU had already issued the guest's writes to the image, so this models a
   halt at an arbitrary instruction, not the loss of unflushed device caches
   (the kernel's hosted matrix covers that).
3. The next boot replays the journal (OK_STORAGE ... replayed=N); the baseline
   must be intact, the round's names must be a prefix of the burst (every
   create is atomic and batches commit in order), then `sync` and `e2fsck -fn`
   must be clean again; debugfs must agree with the guest's listing.
4. A boot creates three files and idles for 9 s before the kill: the
   kernel's housekeeping must have committed them by age (5 s batches).
5. A last boot creates a file and runs `service-ctl halt` without sync: the
   clean seal must report writer=durable, leave no needs_recovery and an empty
   journal, include that file, and pass `e2fsck -fn`.
"""
from __future__ import annotations

import argparse
import os
import random
import re
import select
import shutil
import signal
import subprocess
import tempfile
import time
from pathlib import Path

from qemu_distro import command_for, storage_options

def storage_pattern(storage: str) -> re.Pattern:
    return re.compile(rb'OK_STORAGE scope=hardware source=' + re.escape(storage.encode()) +
                      rb' filesystem=ext4 mode=rw journal=ordered writer=durable '
                      rb'csum=(\d) htree=(\d) replayed=(\d+) orphans=(\d+)(?: writeback=(\S+))?')


SMP_KERNEL = re.compile(rb'OK_SMP_KERNEL scope=hardware [^\r\n]*')
SMP_CHECKS = re.compile(rb'OK_SMP_KERNEL_CHECKS scope=hardware [^\r\n]*')
SMP_PROFILES = {'x86_64', 'aarch64', 'rv64'}
SMP_SEEN = {'boots': 0, 'reports': 0, 'free_syscalls': 0, 'online': 0}


def smp_audit(args, serial: bytes, label: str) -> None:
    """Every kernel report of one boot: no lock violation, every check
    counter 0, and with --cpus N on an SMP profile N CPUs online."""
    kernel = SMP_KERNEL.findall(serial)
    checks = SMP_CHECKS.findall(serial)
    for line in checks:
        fields = dict(token.split(b'=', 1) for token in line.split()[2:] if b'=' in token)
        bad = {k: v for k, v in fields.items() if k not in (b'debug', b'max_lock_depth') and v != b'0'}
        if bad:
            raise RuntimeError(f'{label}: kernel lock checks counted: {bad}')
    for line in kernel:
        fields = dict(token.split(b'=', 1) for token in line.split()[2:] if b'=' in token)
        if fields.get(b'lock_violations') != b'0':
            raise RuntimeError(f'{label}: kernel lock violations: {line.decode()}')
        if args.cpus > 1 and args.arch in SMP_PROFILES and int(fields.get(b'online', b'0')) != args.cpus:
            raise RuntimeError(f'{label}: {args.cpus} vCPUs requested, kernel reports {line.decode()}')
    if kernel:
        last = dict(token.split(b'=', 1) for token in kernel[-1].split()[2:] if b'=' in token)
        SMP_SEEN['free_syscalls'] += int(last.get(b'free_syscalls', b'0'))
        SMP_SEEN['online'] = max(SMP_SEEN['online'], int(last.get(b'online', b'0')))
    SMP_SEEN['boots'] += 1
    SMP_SEEN['reports'] += len(checks)


class Guest:
    def __init__(self, args, disk: Path, log: Path):
        self.args = args
        self.log = log
        self.serial = bytearray()
        command = command_for(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, 'none',
                              native_profile=args.arch == 'ppc', cpus=args.cpus, storage=getattr(args, 'storage', 'virtio'))
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT)

    def pump(self, timeout: float) -> None:
        readable, _, _ = select.select([self.process.stdout], [], [], timeout)
        if readable:
            chunk = os.read(self.process.stdout.fileno(), 65536)
            if not chunk:
                raise RuntimeError('guest exited')
            self.serial.extend(chunk)
            if b'OK_TEST_FAIL ' in self.serial or b'POSIX_CHECK failed:' in self.serial:
                raise RuntimeError('guest regression failed')

    def wait_for(self, predicate) -> None:
        deadline = time.monotonic() + self.args.timeout
        while not predicate():
            if time.monotonic() >= deadline:
                raise RuntimeError('guest timed out')
            self.pump(0.1)

    def boot(self) -> re.Match:
        self.wait_for(lambda: b'oksh> ' in self.serial)
        match = storage_pattern(getattr(self.args, 'storage', 'virtio')).search(self.serial)
        if not match:
            raise RuntimeError('guest did not mount the journalled root with the durable writer')
        return match

    def run(self, command: str, expected: bytes = b'') -> bytes:
        start = len(self.serial)
        self.process.stdin.write((command + '\n').encode())
        self.process.stdin.flush()
        self.wait_for(lambda: b'oksh> ' in self.serial[start:])
        output = bytes(self.serial[start:])
        if expected not in output:
            raise RuntimeError(f'{command!r}: expected {expected!r} in {output.decode(errors="replace")}')
        return output

    def burst(self, commands: list[str]) -> None:
        self.process.stdin.write(''.join(c + '\n' for c in commands).encode())
        self.process.stdin.flush()

    def kill(self) -> None:
        self.process.send_signal(signal.SIGKILL)
        self.process.wait()
        self.close()

    def stop(self) -> None:
        self.process.terminate()
        try:
            self.process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        self.close()

    def close(self) -> None:
        try:
            while True:
                chunk = os.read(self.process.stdout.fileno(), 65536)
                if not chunk:
                    break
                self.serial.extend(chunk)
        except OSError:
            pass
        self.log.write_bytes(bytes(self.serial))
        self.process.stdin.close()
        self.process.stdout.close()
        smp_audit(self.args, bytes(self.serial), self.log.name)


def fsck(disk: Path, label: str) -> None:
    result = subprocess.run(['e2fsck', '-fn', str(disk)], capture_output=True, text=True)
    body = [line for line in result.stdout.splitlines()[1:]
            if line.strip() and not line.startswith('Pass ') and not re.match(r'^\S+: \d+/\d+ files', line)]
    if result.returncode or body:
        raise RuntimeError(f'{label}: e2fsck -fn exit {result.returncode}\n{result.stdout}{result.stderr}')


def debugfs(disk: Path, command: str) -> str:
    return subprocess.run(['debugfs', '-R', command, str(disk)], check=True, capture_output=True,
                          text=True).stdout


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--arch', required=True)
    parser.add_argument('--qemu', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--rootfs', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--rounds', type=int, default=3)
    parser.add_argument('--burst', type=int, default=40)
    parser.add_argument('--seed', type=int, default=1)
    parser.add_argument('--timeout', type=float, default=180)
    # SMP: the writer then runs with free (BKL-less) syscalls on several CPUs;
    # every boot's kernel lock-check counters must stay 0.
    parser.add_argument('--cpus', type=int, default=1, help='QEMU vCPUs (x86_64, aarch64, rv64 start them)')
    storage_options(parser, extras=False)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    rng = random.Random(f'{args.seed}-{args.arch}')
    token = 'DURABLE_' + args.arch
    with tempfile.TemporaryDirectory(prefix='ok-durable-ext4-') as directory:
        disk = Path(directory) / 'disk.img'
        shutil.copy2(args.rootfs, disk)
        if 'has_journal' not in subprocess.run(['dumpe2fs', '-h', str(disk)], capture_output=True,
                                               text=True).stdout:
            raise SystemExit('the rootfs is not the journalled rootfs-ext4 image')
        guest = Guest(args, disk, args.out / 'baseline.log')
        try:
            writeback = (guest.boot()[5] or b'unreported').decode()
            guest.run(f'notes /home/base.txt {token}', b'Saved /home/base.txt')
            guest.run('ln /home/base.txt /home/base-link.txt')
            guest.run('ln -s base.txt /home/base-symlink')
            guest.run('mkdir /home/rounds')
            guest.run('sync', b'Filesystem synchronized')
        finally:
            guest.stop()
        fsck(disk, 'baseline')
        replays = []
        for round_index in range(args.rounds):
            names = [f'r{round_index}-{i:03d}' for i in range(args.burst)]
            guest = Guest(args, disk, args.out / f'round-{round_index}-cut.log')
            try:
                guest.boot()
                guest.burst([f'touch /home/rounds/{name}' for name in names])
                delay = rng.uniform(0.05, 1.5)
                deadline = time.monotonic() + delay
                while time.monotonic() < deadline:
                    guest.pump(0.01)
            finally:
                guest.kill()
            image = Path(directory) / f'round-{round_index}-cut.img'
            shutil.copy2(disk, image)
            header = subprocess.run(['dumpe2fs', '-h', str(image)], capture_output=True, text=True).stdout
            pending = 'needs_recovery' in header
            guest = Guest(args, disk, args.out / f'round-{round_index}-replay.log')
            try:
                storage = guest.boot()
                replayed = int(storage[3])
                guest.run('cat /home/base.txt', token.encode())
                guest.run('cat /home/base-link.txt', token.encode())
                guest.run('cat /home/base-symlink', token.encode())
                listing = guest.run('ls /home/rounds').decode(errors='replace')
                guest.run('sync', b'Filesystem synchronized')
            finally:
                guest.stop()
            present = set(re.findall(rf'\b(r{round_index}-\d{{3}})\b', listing))
            prefix = 0
            while prefix < len(names) and names[prefix] in present:
                prefix += 1
            if present != set(names[:prefix]):
                raise RuntimeError(f'round {round_index}: surviving creates are not a prefix: {sorted(present)}')
            fsck(disk, f'round {round_index} after replay')
            offline = set(re.findall(rf'\b(r{round_index}-\d{{3}})\b', debugfs(disk, 'ls /home/rounds')))
            if offline != present:
                raise RuntimeError(f'round {round_index}: debugfs and the guest disagree')
            # needs_recovery without a committed transaction is legitimate: the
            # flag is set before the first commit block is written. The
            # converse is not: a clean volume has nothing to replay.
            if replayed and not pending:
                raise RuntimeError(f'round {round_index}: replayed a journal on a clean volume')
            replays.append((prefix, pending, replayed))
            print(f'round {round_index}: killed after {delay:.2f}s, {prefix}/{len(names)} creates survived, '
                  f'needs_recovery={int(pending)}, replayed={replayed}', flush=True)
        # Age commit: a few creates stay in the open batch; with the guest idle
        # the kernel's housekeeping commits them within batch_seconds (5 s)
        # plus one housekeeping interval, so they survive a kill without sync.
        guest = Guest(args, disk, args.out / 'age.log')
        try:
            guest.boot()
            for index in range(3):
                guest.run(f'touch /home/rounds/aged-{index}')
            idle_until = time.monotonic() + 9
            while time.monotonic() < idle_until:
                guest.pump(0.2)
        finally:
            guest.kill()
        listing = debugfs(disk, 'ls /home/rounds')
        if not all(f'aged-{index}' in listing for index in range(3)):
            raise RuntimeError('an idle batch was not committed by age before the kill')
        fsck_copy = args.out / 'age-check.img'
        shutil.copy2(disk, fsck_copy)
        subprocess.run(['e2fsck', '-fy', str(fsck_copy)], capture_output=True)
        fsck(fsck_copy, 'after the age commit and e2fsck replay')
        fsck_copy.unlink()
        # Clean seal: a create staged in the open batch, then halt without sync.
        halt = 'clean-sealed'
        guest = Guest(args, disk, args.out / 'halt.log')
        try:
            guest.boot()
            guest.run('touch /home/rounds/sealed-at-halt')
            guest.burst(['service-ctl halt'])
            guest.wait_for(lambda: b'OK_SHUTDOWN clean=1 action=halt' in guest.serial or
                           b'OK_SHUTDOWN clean=0 failed=' in guest.serial)
        finally:
            guest.stop()
        if (b'OK_SHUTDOWN clean=0 failed=' in guest.serial or
                b'OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable' not in guest.serial):
            failed = re.search(rb'OK_SHUTDOWN clean=0 failed=([^\r\n]*)', guest.serial)
            raise RuntimeError('halt did not seal the durable root clean: ' +
                               (failed[1].decode(errors='replace') if failed else 'no shutdown verdict'))
        header = subprocess.run(['dumpe2fs', '-h', str(disk)], capture_output=True, text=True).stdout
        if 'needs_recovery' in header or not re.search(r'Journal start:\s+0\b', header):
            raise RuntimeError('sealed volume still needs recovery')
        fsck(disk, 'after the clean seal')
        if 'sealed-at-halt' not in debugfs(disk, 'ls /home/rounds'):
            raise RuntimeError('the batch open at halt was not committed by the seal')
        links = re.search(r'Links:\s+(\d+)', debugfs(disk, 'stat /home/base.txt'))
        if not links or int(links[1]) != 2:
            raise RuntimeError('baseline hard link count changed')
        shutil.copy2(disk, args.out / 'final.img')
    total = sum(1 for _, pending, _ in replays if pending)
    print(f'PASS scope=hardware arch={args.arch} ext4=journalled-durable rounds={args.rounds} '
          f'kills={args.rounds} replays={total} prefix=atomic fsck=clean writeback={writeback} age=committed halt={halt}'
          + (f' cpus={args.cpus} online={SMP_SEEN["online"]} free_syscalls={SMP_SEEN["free_syscalls"]} '
             f'lock_checks=0/{SMP_SEEN["reports"]} lock_violations=0' if args.cpus > 1 else ''))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
