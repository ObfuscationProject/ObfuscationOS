#!/usr/bin/env python3
"""logd log rotation on the journalled root across boots (scope=hardware, QEMU).

  test_log_rotation.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img --out DIR

The journalled rootfs gets (offline, root-owned 0644) an /etc/services.conf
that makes PID1 supervise logd as a notify service beside the console, and an
/etc/logd.conf with `limit-bytes 1024` and `keep 3`.

1. First boot: logd reports the policy; 30 `logger` messages are persisted
   (each acknowledged with the next sequence). The store must rotate:
   /var/log holds system.log, system.prev, system.prev.2 and system.prev.3
   and nothing older. `service-ctl halt` seals the root.
2. Offline: every file is at most 1024 bytes and parses; the generations are
   contiguous and ordered (prev.3 < prev.2 < prev < log), the newest record
   is message 30, every message persisted in the retained window is present
   exactly once with its sequence; e2fsck -fn is clean.
3. Second boot: three more messages continue the sequence after the newest
   generation, rotation keeps three previous generations, the halt seals the
   root and the offline checks pass again.

logd persists every record with OK_SYS_SYNC_PERSISTENT, which this kernel's
durable ext4 writer does not implement (EOPNOTSUPP): on the default image
logd cannot start. `--journal-root mounted-metadata` runs the retained
Linux-activated lane (`rootfs-ext4-journalled` with a kernel image built with
`--journal_root=mounted-metadata`), whose provider implements it but has no
clean HALT: each boot then ends with `sync`, QEMU is stopped and e2fsck -fy
replays the journal of a copy for the offline checks (the next boot mounts
the disk as the guest left it).
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from test_power_actions import SEALED, Guest, debugfs_cat, halt, sealed_volume
from test_session_devices import install

# The console does not depend on logd: where logd cannot start (the durable
# root), the shell must still come up to observe and report it.
SERVICES = (b'OK_SERVICE_MANIFEST 2\n'
            b'service logd notify /bin/logd - 0 0\n'
            b'service console simple /bin/oksh - 0 0\n')
POLICY = b'OK_LOGD_CONFIG 1\n# small files so the test rotates often\nlimit-bytes 1024\nkeep 3\n'
FILES = ['system.prev.3', 'system.prev.2', 'system.prev', 'system.log']
RECORD = re.compile(r'^OKLR1 ([0-9a-f]{16}) [0-9a-f]{16} [0-9a-f]{8} [0-9a-f]{8} [0-9a-f]{8} (\d{3}) ([0-9a-f]*) #[0-9a-f]{8}$')
BASE = re.compile(r'^OKLB1 ([0-9a-f]{16}) #[0-9a-f]{8}$')


def records(text: str, name: str) -> list[tuple[int, str]]:
    result = []
    for line in text.split('\n'):
        if not line or BASE.match(line):
            continue
        match = RECORD.match(line)
        if not match:
            raise RuntimeError(f'{name}: unparsable line {line[:80]!r}')
        payload = bytes.fromhex(match[3])
        if len(payload) != int(match[2]):
            raise RuntimeError(f'{name}: payload length mismatch')
        result.append((int(match[1], 16), payload.decode()))
    return result


def offline(disk: Path, label: str, expect_last: int, persisted: dict[int, str]) -> dict:
    sealed_volume(disk, label)
    listing = subprocess.run(['debugfs', '-R', 'ls -l /var/log', str(disk)], check=True, capture_output=True,
                             text=True).stdout
    names = set(re.findall(r'\s(system\.[a-z0-9.]+)\s*$', listing, re.M))
    if names != set(FILES):
        raise RuntimeError(f'{label}: /var/log holds {sorted(names)}, expected {FILES}')
    generations, sizes = [], {}
    for name in FILES:
        text = debugfs_cat(disk, f'/var/log/{name}')
        sizes[name] = len(text.encode())
        if sizes[name] > 1024:
            raise RuntimeError(f'{label}: {name} is {sizes[name]} bytes, above the 1024-byte limit')
        generations.append(records(text, name))
    flat = [entry for generation in generations for entry in generation]
    sequences = [sequence for sequence, _ in flat]
    if sequences != list(range(sequences[0], sequences[0] + len(sequences))):
        raise RuntimeError(f'{label}: generations are not contiguous: {sequences}')
    if sequences[-1] != expect_last:
        raise RuntimeError(f'{label}: newest sequence {sequences[-1]}, expected {expect_last}')
    for sequence, payload in flat:
        if sequence in persisted and persisted[sequence] != payload:
            raise RuntimeError(f'{label}: sequence {sequence} holds {payload!r}, logger persisted {persisted[sequence]!r}')
    retained = {s for s in persisted if s >= sequences[0]}
    if not retained <= set(sequences):
        raise RuntimeError(f'{label}: persisted messages missing from the retained window')
    return {'sizes': sizes, 'first': sequences[0], 'last': sequences[-1],
            'per_file': [len(g) for g in generations]}


def retire(guest: Guest, disk: Path, durable: bool, sealed: bytes) -> str:
    """End a boot. The durable root halts and seals; the retained
    mounted-metadata lane has no clean shutdown on this kernel (HALT is
    refused before anything changes), so it syncs, QEMU is stopped and the
    journal is replayed offline by e2fsck -fy before any check."""
    if durable:
        halt(guest, sealed)
        guest.stop()
        return 'halt-clean-sealed'
    guest.run('sync', b'Filesystem synchronized')
    guest.stop()
    # The next boot mounts the disk as the guest left it; the offline checks
    # read a copy whose journal e2fsck -fy replayed.
    shutil.copy2(disk, disk.with_suffix('.replayed'))
    replay = subprocess.run(['e2fsck', '-fy', str(disk.with_suffix('.replayed'))], capture_output=True, text=True)
    if replay.returncode not in (0, 1):
        raise RuntimeError(f'e2fsck -fy could not replay the journal:\n{replay.stdout}')
    return 'sync-retire-replay'


def logd_answers(guest: Guest) -> None:
    """Services start beside each other: the shell can be there before logd is."""
    guest.wait_for(lambda: re.search(rb'event=notify-ready service=logd\b|logd: failed errno=\d+',
                                     bytes(guest.serial)), 'logd readiness or failure')


def log_messages(guest: Guest, label: str, count: int, persisted: dict[int, str]) -> list[int]:
    acknowledged = []
    for index in range(count):
        message = f'{label}-{index:02d}-' + 'x' * 40
        out = guest.run(f'logger {message}', b'logger: persisted sequence=').decode(errors='replace')
        sequence = int(re.search(r'logger: persisted sequence=(\d+)', out)[1])
        persisted[sequence] = message
        acknowledged.append(sequence)
    if acknowledged != list(range(acknowledged[0], acknowledged[0] + count)):
        raise RuntimeError(f'{label}: acknowledged sequences are not consecutive: {acknowledged}')
    return acknowledged


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--arch', required=True)
    parser.add_argument('--qemu', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--rootfs', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--timeout', type=float, default=240)
    parser.add_argument('--journal-root', choices=('durable', 'mounted-metadata'), default='durable',
                        help='the kernel image\'s root provider (mounted-metadata: the retained '
                             'Linux-activated lane, rootfs-ext4-journalled)')
    args = parser.parse_args()
    durable = args.journal_root == 'durable'
    sealed = SEALED if durable else b'OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed'
    args.out.mkdir(parents=True, exist_ok=False)
    result: dict = {'arch': args.arch, 'journal_root': args.journal_root}
    persisted: dict[int, str] = {}
    with tempfile.TemporaryDirectory(prefix='ok-logrot-') as name:
        directory = Path(name)
        disk = directory / 'disk.img'
        shutil.copy2(args.rootfs, disk)
        install(disk, directory, {'/etc/services.conf': SERVICES, '/etc/logd.conf': POLICY})

        guest = Guest(args, disk, args.out / 'boot1.log', reboot=False)
        try:
            guest.boot(durable=durable)
            logd_answers(guest)
            serial = bytes(guest.serial).decode(errors='replace')
            refused = re.search(r'logd: failed errno=(\d+)', serial)
            if durable and refused and refused[1] == '95':
                # The kernel's durable writer has no persistent sync: logd's
                # store refuses to acknowledge anything it cannot make durable.
                halt(guest, sealed)
                guest.stop()
                sealed_volume(disk, 'after the refused boot')
                result.update(verdict='BLOCKED', blocked='kernel:durable-writer-OK_SYS_SYNC_PERSISTENT-EOPNOTSUPP')
                (args.out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
                print(f'BLOCKED scope=hardware arch={args.arch} root=durable logd=refused-errno95 '
                      f'blocked={result["blocked"]}', flush=True)
                return 2
            if 'OK_LOGD policy limit=1024 keep=3' not in serial or \
                    not re.search(r'NATIVE_PID1 [^\r\n]*event=notify-ready service=logd\b', serial):
                raise RuntimeError('logd did not start under PID1 with the rotation policy')
            first = log_messages(guest, 'boot1', 30, persisted)
            listing = guest.run('ls /var/log').decode(errors='replace')
            for file in FILES:
                if file not in listing:
                    raise RuntimeError(f'the guest does not list /var/log/{file}')
            result['boot1_end'] = retire(guest, disk, durable, sealed)
        finally:
            guest.stop()
        checked = disk if durable else disk.with_suffix('.replayed')
        result['boot1'] = offline(checked, 'after boot 1', first[-1], persisted)
        result['boot1']['acknowledged'] = [first[0], first[-1]]

        guest = Guest(args, disk, args.out / 'boot2.log', reboot=False)
        try:
            guest.boot(durable=durable)
            logd_answers(guest)
            second = log_messages(guest, 'boot2', 3, persisted)
            if second[0] != first[-1] + 1:
                raise RuntimeError(f'the second boot continued at {second[0]}, not {first[-1] + 1}')
            result['boot2_end'] = retire(guest, disk, durable, sealed)
        finally:
            guest.stop()
        result['boot2'] = offline(checked, 'after boot 2', second[-1], persisted)
        result['boot2']['acknowledged'] = [second[0], second[-1]]
    (args.out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f'PASS scope=hardware arch={args.arch} root={args.journal_root} logd=pid1-notify limit=1024 keep=3 '
          f'boot1=seq{first[0]}-{first[-1]} boot2=seq{second[0]}-{second[-1]} '
          f'retained={result["boot2"]["first"]}-{result["boot2"]["last"]} generations=4 end={result["boot2_end"]} fsck=clean',
          flush=True)
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except RuntimeError as error:
        print(f'FAIL {error}', flush=True)
        sys.exit(1)
