#!/usr/bin/env python3
"""Clean POWEROFF and REBOOT on the journalled root (scope=hardware, QEMU).

  test_power_actions.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img
                        --sdk KERNEL_SDK --out DIR [--timeout T] [--exit-timeout T]

The rootfs is the default journalled `rootfs-ext4` image; the kernel must mount
it with its durable writer. The kernel SDK manifest names the terminal backends
the kernel was built with (`terminal_poweroff_backend`,
`terminal_reboot_backend`); the OS has no other way to reach the platform
power controls, because the kernel performs the final action after it sealed
storage (ObfuscationKernel docs/qualification/NATIVE_POWER.md).

1. Poweroff boot: a marker is saved, then `service-ctl poweroff`.
   - With a poweroff backend, the kernel must report
     `OK_SHUTDOWN clean=1 action=poweroff` after the clean seal and QEMU must
     then exit by itself with status 0 within --exit-timeout seconds (the
     guest powered the machine off; a timeout is a failure, never a pass).
   - Without one, PID1 must refuse the request before the service graph
     changes (the kernel's PREPARE returns EOPNOTSUPP), the shell must keep
     working, and `service-ctl halt` then seals the root.
2. Reboot boot: QEMU runs without -no-reboot, a second marker is saved, then
   `service-ctl reboot`.
   - With a reboot backend, `OK_SHUTDOWN clean=1 action=reboot` must be
     followed by a second boot in the same QEMU process that mounts the same
     disk without a journal replay and reads both markers; it then shuts down
     (poweroff when available, else halt).
   - Without one, the same refusal check as above, then halt.
3. After every boot the volume must have no needs_recovery flag, an empty
   journal and a clean `e2fsck -fn`, and debugfs must read the markers.

The result line is PASS when both actions ran on the platform, BLOCKED when
the kernel SDK has no backend for an action and the OS refused it cleanly
(exit status 2), and anything else fails (exit status 1).
"""
from __future__ import annotations

import argparse
import json
import os
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from qemu_distro import command_for

STORAGE = re.compile(rb'OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered '
                     rb'writer=durable csum=(\d) htree=(\d) replayed=(\d+) orphans=(\d+)')
SEALED = b'OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable'
PROMPT = b'oksh> '
# What the kernel SDK exporter writes when no backend was selected.
UNSUPPORTED = 'unsupported'
# PID1's control reply when the kernel's PREPARE returned EOPNOTSUPP.
REFUSAL = re.compile(rb'OK_INIT_CONTROL 1 ERROR code=unsupported\r?\nEND')


def backends(sdk: Path) -> dict[str, str]:
    """The exported terminal backends, read from the explicit manifest path."""
    manifest = json.loads((sdk / 'manifest.json').read_text())
    result = {}
    for action in ('poweroff', 'reboot'):
        value = manifest.get(f'terminal_{action}_backend')
        if not isinstance(value, str) or not value:
            raise SystemExit(f'kernel SDK manifest has no terminal_{action}_backend')
        result[action] = value
    return result


class Guest:
    """One QEMU process on the private disk; the serial console is the shell."""

    def __init__(self, args, disk: Path, log: Path, *, reboot: bool):
        self.args = args
        self.log = log
        self.serial = bytearray()
        command = command_for(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk,
                              getattr(args, 'display', 'none'),
                              native_profile=args.arch == 'ppc', cpus=getattr(args, 'cpus', 1))
        if reboot:
            # A guest reset must restart the machine, not end QEMU.
            command = [word for word in command if word != '-no-reboot']
        command += getattr(args, 'devices', ())
        self.command = command
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT)
        self.exit_status: int | None = None

    def pump(self, timeout: float) -> bool:
        """Read serial output; False once QEMU closed it."""
        readable, _, _ = select.select([self.process.stdout], [], [], timeout)
        if not readable:
            return True
        chunk = os.read(self.process.stdout.fileno(), 65536)
        if not chunk:
            return False
        self.serial.extend(chunk)
        if b'OK_TEST_FAIL ' in self.serial:
            raise RuntimeError('guest regression failed')
        return True

    def wait_for(self, predicate, what: str, timeout: float | None = None) -> None:
        deadline = time.monotonic() + (timeout or self.args.timeout)
        while not predicate():
            if time.monotonic() >= deadline:
                raise RuntimeError(f'{self.log.name}: timed out waiting for {what}')
            if not self.pump(0.1):
                raise RuntimeError(f'{self.log.name}: QEMU exited while waiting for {what}')

    def boot(self, start: int = 0, durable: bool = True) -> re.Match | None:
        self.wait_for(lambda: PROMPT in self.serial[start:], 'the shell prompt')
        match = STORAGE.search(self.serial, start)
        if not match and durable:
            raise RuntimeError(f'{self.log.name}: the journalled root was not mounted by the durable writer')
        return match

    def run(self, command: str, expected: bytes = b'') -> bytes:
        start = len(self.serial)
        self.process.stdin.write((command + '\n').encode())
        self.process.stdin.flush()
        self.wait_for(lambda: PROMPT in self.serial[start:], repr(command))
        output = bytes(self.serial[start:])
        if expected not in output:
            raise RuntimeError(f'{command!r}: expected {expected!r} in {output.decode(errors="replace")}')
        return output

    def send(self, command: str) -> int:
        start = len(self.serial)
        self.process.stdin.write((command + '\n').encode())
        self.process.stdin.flush()
        return start

    def wait_exit(self, timeout: float) -> float | None:
        """Seconds until QEMU exited by itself, or None on timeout."""
        begin = time.monotonic()
        while time.monotonic() - begin < timeout:
            if not self.pump(0.1):
                try:
                    self.exit_status = self.process.wait(timeout=max(0.1, timeout - (time.monotonic() - begin)))
                except subprocess.TimeoutExpired:
                    return None
                return time.monotonic() - begin
            if self.process.poll() is not None:
                self.exit_status = self.process.returncode
                return time.monotonic() - begin
        return None

    def stop(self) -> None:
        if self.process.stdout.closed:
            return
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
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


def fsck(disk: Path, label: str) -> None:
    result = subprocess.run(['e2fsck', '-fn', str(disk)], capture_output=True, text=True)
    body = [line for line in result.stdout.splitlines()[1:]
            if line.strip() and not line.startswith('Pass ') and not re.match(r'^\S+: \d+/\d+ files', line)]
    if result.returncode or body:
        raise RuntimeError(f'{label}: e2fsck -fn exit {result.returncode}\n{result.stdout}{result.stderr}')


def sealed_volume(disk: Path, label: str) -> None:
    header = subprocess.run(['dumpe2fs', '-h', str(disk)], capture_output=True, text=True).stdout
    if 'has_journal' not in header:
        raise RuntimeError(f'{label}: the disk is not the journalled image')
    if 'needs_recovery' in header or not re.search(r'Journal start:\s+0\b', header):
        raise RuntimeError(f'{label}: the volume still needs recovery')
    fsck(disk, label)


def debugfs_cat(disk: Path, path: str) -> str:
    return subprocess.run(['debugfs', '-R', f'cat {path}', str(disk)], check=True, capture_output=True,
                          text=True).stdout


def refused(guest: Guest, action: str) -> str:
    """The OS refused an action the kernel has no backend for, and kept running."""
    start = guest.send(f'service-ctl {action}')
    guest.wait_for(lambda: PROMPT in guest.serial[start:], f'the {action} refusal')
    output = bytes(guest.serial[start:])
    if b'OK_SHUTDOWN' in output or f'{action.upper()} accepted=1'.encode() in output:
        raise RuntimeError(f'{action} was accepted although the kernel SDK has no backend for it')
    if not REFUSAL.search(output):
        raise RuntimeError(f'{action}: no EOPNOTSUPP refusal in {output.decode(errors="replace")}')
    # The refused PREPARE left the service graph and the lifecycle as they were.
    guest.run('service-ctl status console', b'SERVICE service=console')
    return 'refused-EOPNOTSUPP'


def halt(guest: Guest, sealed: bytes = SEALED) -> None:
    guest.send('service-ctl halt')
    guest.wait_for(lambda: b'OK_SHUTDOWN clean=1 action=halt' in guest.serial or
                   b'OK_SHUTDOWN clean=0 failed=' in guest.serial, 'the halt verdict')
    if b'OK_SHUTDOWN clean=0 failed=' in guest.serial:
        raise RuntimeError('halt failed: ' + re.search(rb'OK_SHUTDOWN clean=0 failed=([^\r\n]*)',
                                                       guest.serial)[1].decode(errors='replace'))
    if sealed not in guest.serial:
        raise RuntimeError('halt did not seal the durable root clean')


def poweroff(guest: Guest, args) -> float:
    """service-ctl poweroff with a backend: clean seal, then QEMU exits by itself."""
    start = guest.send('service-ctl poweroff')
    guest.wait_for(lambda: b'OK_SHUTDOWN clean=1 action=poweroff' in guest.serial[start:] or
                   b'OK_SHUTDOWN clean=0 failed=' in guest.serial[start:], 'the poweroff verdict')
    if b'OK_SHUTDOWN clean=0 failed=' in guest.serial[start:]:
        raise RuntimeError('poweroff failed: ' + re.search(rb'OK_SHUTDOWN clean=0 failed=([^\r\n]*)',
                                                           guest.serial, start)[1].decode(errors='replace'))
    if SEALED not in guest.serial[start:]:
        raise RuntimeError('poweroff did not seal the durable root clean')
    seconds = guest.wait_exit(args.exit_timeout)
    if seconds is None:
        raise RuntimeError(f'QEMU did not exit within {args.exit_timeout} s of the poweroff report')
    if guest.exit_status != 0:
        raise RuntimeError(f'QEMU exited with status {guest.exit_status} after poweroff')
    return seconds


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--arch', required=True)
    parser.add_argument('--qemu', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--rootfs', required=True, type=Path)
    parser.add_argument('--sdk', required=True, type=Path, help='the kernel SDK the image was built against')
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--timeout', type=float, default=240)
    parser.add_argument('--exit-timeout', type=float, default=30)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    selected = backends(args.sdk)
    nonce = f'{os.getpid():x}{int(time.time()) & 0xffffff:x}'
    first, second = f'POWER_{args.arch}_{nonce}', f'REBOOT_{args.arch}_{nonce}'
    row = {'arch': args.arch, 'poweroff_backend': selected['poweroff'], 'reboot_backend': selected['reboot']}
    with tempfile.TemporaryDirectory(prefix='ok-power-') as directory:
        disk = Path(directory) / 'disk.img'
        shutil.copy2(args.rootfs, disk)
        sealed_volume(disk, 'the image before boot')

        guest = Guest(args, disk, args.out / 'poweroff.log', reboot=False)
        try:
            guest.boot()
            guest.run(f'notes /home/power-marker.txt {first}', b'Saved /home/power-marker.txt')
            if selected['poweroff'] == UNSUPPORTED:
                row['poweroff'] = refused(guest, 'poweroff')
                guest.run('cat /home/power-marker.txt', first.encode())
                halt(guest)
            else:
                row['poweroff'] = 'qemu-exit-0'
                row['poweroff_exit_s'] = round(poweroff(guest, args), 2)
        finally:
            guest.stop()
        sealed_volume(disk, 'after the poweroff boot')
        if first not in debugfs_cat(disk, '/home/power-marker.txt'):
            raise RuntimeError('the poweroff marker is missing offline')

        guest = Guest(args, disk, args.out / 'reboot.log', reboot=True)
        try:
            storage = guest.boot()
            if int(storage[3]):
                raise RuntimeError('the boot after a clean seal replayed the journal')
            guest.run(f'notes /home/reboot-marker.txt {second}', b'Saved /home/reboot-marker.txt')
            if selected['reboot'] == UNSUPPORTED:
                row['reboot'] = refused(guest, 'reboot')
                halt(guest)
            else:
                start = guest.send('service-ctl reboot')
                guest.wait_for(lambda: b'OK_SHUTDOWN clean=1 action=reboot' in guest.serial[start:] or
                               b'OK_SHUTDOWN clean=0 failed=' in guest.serial[start:], 'the reboot verdict')
                if b'OK_SHUTDOWN clean=0 failed=' in guest.serial[start:]:
                    raise RuntimeError('reboot failed')
                if SEALED not in guest.serial[start:]:
                    raise RuntimeError('reboot did not seal the durable root clean')
                reset = guest.serial.index(b'OK_SHUTDOWN clean=1 action=reboot', start)
                storage = guest.boot(reset)
                if int(storage[3]):
                    raise RuntimeError('the second boot replayed the journal after a clean reboot')
                guest.run('cat /home/power-marker.txt', first.encode())
                guest.run('cat /home/reboot-marker.txt', second.encode())
                row['reboot'] = 'reset-second-boot'
                if selected['poweroff'] == UNSUPPORTED:
                    halt(guest)
                    row['final'] = 'halt'
                else:
                    row['final_exit_s'] = round(poweroff(guest, args), 2)
                    row['final'] = 'poweroff'
        finally:
            guest.stop()
        sealed_volume(disk, 'after the reboot boot')
        if second not in debugfs_cat(disk, '/home/reboot-marker.txt'):
            raise RuntimeError('the reboot marker is missing offline')
    row['fsck'] = 'clean'
    blocked = [action for action in ('poweroff', 'reboot') if selected[action] == UNSUPPORTED]
    verdict = 'BLOCKED' if blocked else 'PASS'
    if blocked:
        row['blocked'] = ','.join(f'{action}:kernel-sdk-terminal-backend-unsupported' for action in blocked)
    (args.out / 'result.json').write_text(json.dumps(dict(row, verdict=verdict), indent=2) + '\n')
    print(verdict + ' scope=hardware ' + ' '.join(f'{key}={value}' for key, value in row.items()), flush=True)
    return 2 if blocked else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except RuntimeError as error:
        print(f'FAIL {error}', flush=True)
        sys.exit(1)
