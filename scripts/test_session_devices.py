#!/usr/bin/env python3
"""devd, seatd and sessiond under PID1 (scope=hardware, QEMU).

  test_session_devices.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img --out DIR [--smp N]

The journalled rootfs gets (offline, root-owned 0644) an /etc/services.conf
that makes PID1 supervise devd, seatd and sessiond as notify services in
dependency order before the console, and an /etc/devd.conf with a 250 ms
rescan and a policy giving /dev/seat0 to the display user. The machine has the
virtio-gpu of scripts/test_display_input.py.

devd:
1. Ready with the cold inventory: /dev nodes (seat0, display0, input event0,
   console, pts) with type, inode, mode and owner (the native stat record
   has no device number: dev=unreported), the CPUs and the
   driver modules of the root's /lib/modules (none on the journalled root:
   the driver modules live in the boot archive), published in
   /run/devd/devices.
2. The /dev/seat0 policy is applied: root:root 0600 before, 71:71 0600 after.
3. Hot changes: a PTY pair allocated and released (`devctl hold-pty`) is
   reported added and then removed with increasing generations; with
   --smp 2 or --smp 4 on x86_64, aarch64 or rv64, CPU 1 taken offline and online with
   chcpu is reported changed.
sessiond with seatd:
4. `sessionctl launch s1 seatclient alpha ff0000` and `... s2 ... beta
   00ff00` create two kernel sessions registered with sessiond (runtime
   directory /run/user/0); alpha gets seat0 first.
5. `sessionctl activate 2` makes sessiond find seatd's client in kernel
   session 2 and switch to it: alpha releases, beta presents green.
6. `sessionctl terminate 2` ends session 2: beta dies, seatd sees the holder
   exit and gives seat0 back to alpha, and sessiond drops the session.
   `sessionctl terminate 1` ends the last one, and its runtime directory is
   removed.
7. `service-ctl halt` stops the graph and seals the root; e2fsck -fn is clean.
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

from test_seat_broker import COLOURS, ENABLED, Guest, centre
from qemu_desktop import check_desktop_smp
from qemu_distro import SMP_PROFILES
from test_display_input import Qmp, console_prompt

SERVICES = (b'OK_SERVICE_MANIFEST 2\n'
            b'service devd notify /bin/devd - 0 0\n'
            b'service seatd notify /bin/seatd devd 0 0\n'
            b'service sessiond notify /bin/sessiond seatd 0 0\n'
            b'service console simple /bin/oksh sessiond 0 0\n')
DEVD_CONFIG = (b'OK_DEVD_CONFIG 1\n'
               b'# seat0 is created root:root 0600; hand it to the display user.\n'
               b'node /dev/seat0 71 71 0600\n'
               b'interval-ms 250\n')


def check_cpus(listing: str, cpus: int) -> None:
    online = re.findall(r'^cpu id=(\d+) online=([01])\r?$', listing, re.M)
    if sorted((int(cpu), state) for cpu, state in online) != [(cpu, '1') for cpu in range(cpus)]:
        raise RuntimeError(f'expected {cpus} online CPUs in devd inventory, got {online}')


def install(disk: Path, directory: Path, files: dict[str, bytes], mode: str = '0644') -> None:
    lines = []
    for target, data in files.items():
        source = directory / Path(target).name
        source.write_bytes(data)
        lines += [f'rm {target}', f'write {source} {target}', f'sif {target} uid 0', f'sif {target} gid 0',
                  f'sif {target} mode 010{mode}']
    script = directory / 'debugfs.cmd'
    script.write_text('\n'.join(lines) + '\n')
    subprocess.run(['debugfs', '-w', '-f', str(script), str(disk)], check=True, capture_output=True)
    for target, data in files.items():
        if subprocess.run(['debugfs', '-R', f'cat {target}', str(disk)], check=True,
                          capture_output=True).stdout != data:
            raise RuntimeError(f'debugfs did not install {target}')
    fsck = subprocess.run(['e2fsck', '-fn', str(disk)], capture_output=True, text=True)
    if fsck.returncode:
        raise RuntimeError(f'the edited image is not clean:\n{fsck.stdout}')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--arch', required=True)
    parser.add_argument('--qemu', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--rootfs', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--smp', type=int, default=1)
    parser.add_argument('--timeout', type=float, default=420)
    args = parser.parse_args()
    if args.smp > 1 and args.arch not in SMP_PROFILES:
        raise SystemExit('--smp needs x86_64, aarch64 or rv64')
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result: dict = {'arch': args.arch, 'scope': 'hardware (QEMU emulated devices)', 'cpus': args.smp}
    with tempfile.TemporaryDirectory(prefix='ok-sessdev-') as name:
        directory = Path(name)
        disk = directory / 'disk.img'
        shutil.copy2(args.rootfs, disk)
        install(disk, directory, {'/etc/services.conf': SERVICES, '/etc/devd.conf': DEVD_CONFIG})
        qmp_path = directory / 'qmp.sock'
        guest = Guest(args, disk, qmp_path, cpus=args.smp)
        result['command'] = guest.command
        try:
            qmp = Qmp(qmp_path, guest.deadline, guest.process)
            ready = guest.wait(r'OK_DEVD ready pid=\d+ generation=(\d+) nodes=(\d+) cpus=(\d+) modules=(\d+)',
                               'devd readiness', timeout=args.timeout)
            guest.wait(r'OK_SEATD ready', 'seatd readiness', timeout=args.timeout)
            guest.wait(r'OK_SESSIOND ready', 'sessiond readiness', timeout=args.timeout)
            guest.wait(console_prompt('oksh>'), 'the shell', timeout=args.timeout)
            for service in ('devd', 'seatd', 'sessiond'):
                if not re.search(rf'NATIVE_PID1 [^\r\n]*event=notify-ready service={service}\b', guest.view()):
                    raise RuntimeError(f'PID1 did not report {service} ready')
            result['devd_ready'] = {'nodes': int(ready[2]), 'cpus': int(ready[3]), 'modules': int(ready[4])}
            if int(ready[2]) < 8 or int(ready[3]) != args.smp:
                raise RuntimeError(f'devd inventory mismatch: {ready[0]}')
            policy = guest.wait(r'OK_DEVD policy path=/dev/seat0 want=0600:71:71 have=(\d+):0:0 result=(\w+) errno=(\d+)',
                                'the seat0 policy result')
            result['seat0_policy'] = {'have': policy[1], 'result': policy[2], 'errno': int(policy[3])}
            if policy.groups() != ('0600', 'applied', '0'):
                raise RuntimeError(f'the seat0 policy was not applied: {policy[0]}')

            start = guest.send('devctl list')
            listing = guest.wait(r'OK_DEVD_SNAPSHOT 1 generation=\d+ count=\d+[\s\S]*?\nEND', 'the inventory', start)[0]
            # The native stat record carries no device number (dev=unreported).
            expected = [r'node path=/dev/seat0 type=char inode=\d+ dev=unreported mode=0600 ',
                        r'node path=/dev/display0 type=char ', r'node path=/dev/input/event0 type=char ',
                        r'node path=/dev/console type=char ', r'node path=/dev/pts type=dir ']
            check_cpus(listing, args.smp)
            for line in expected:
                if not re.search(line, listing):
                    raise RuntimeError(f'inventory lacks {line!r}:\n{listing}')
            (out / 'inventory.txt').write_text(listing.replace('\r', ''))

            start = guest.send('devctl hold-pty 2000 &')
            held = guest.wait(r'devctl: holding (/dev/pts/\d+)', 'a PTY pair', start)
            added = guest.wait(rf'OK_DEVD event=added kind=node name={held[1]} generation=(\d+)', 'the PTY added', start)
            removed = guest.wait(rf'OK_DEVD event=removed kind=node name={held[1]} generation=(\d+)', 'the PTY removed',
                                 start)
            if int(removed[1]) <= int(added[1]) or int(added[1]) <= int(ready[1]):
                raise RuntimeError('inventory generations do not increase')
            result['hot_pty'] = {'node': held[1], 'added': int(added[1]), 'removed': int(removed[1])}
            if args.smp > 1:
                start = guest.send('chcpu -d 1')
                off = guest.wait(r'OK_DEVD event=changed kind=cpu name=1 generation=(\d+) online=0', 'CPU 1 offline',
                                 start)
                start = guest.send('chcpu -e 1')
                on = guest.wait(r'OK_DEVD event=changed kind=cpu name=1 generation=(\d+) online=1', 'CPU 1 online',
                                start)
                if int(on[1]) <= int(off[1]) or int(off[1]) <= int(removed[1]):
                    raise RuntimeError('CPU inventory generations do not increase')
                result['hot_cpu'] = {'offline': int(off[1]), 'online': int(on[1])}

            start = guest.send('sessionctl launch s1 seatclient alpha ff0000 &')
            created = guest.wait(r'OK_SESSIOND event=created id=1 uid=0 leader=(\d+) sid=(\d+) tty=s1 '
                                 r'runtime=/run/user/0', 'session 1', start)
            if created[1] != created[2]:
                raise RuntimeError('session 1 leader is not its kernel session')
            guest.wait(ENABLED.format(name='alpha'), 'alpha enabled', start)
            screen_index = 0

            def screen(label: str, colour: tuple[int, int, int]) -> None:
                nonlocal screen_index
                screen_index += 1
                dump = out / f'{screen_index}-{label}.ppm'
                qmp.command('screendump', filename=str(dump), device='gpu0')
                seen = centre(dump)
                result.setdefault('screens', {})[label] = list(seen)
                if seen != colour:
                    raise RuntimeError(f'{label}: gpu0 shows {seen}, expected {colour}')

            screen('session1-alpha', COLOURS['alpha'])
            start = guest.send('sessionctl launch s2 seatclient beta 00ff00 &')
            guest.wait(r'OK_SESSIOND event=created id=2 uid=0 leader=\d+ sid=\d+ tty=s2', 'session 2', start)
            guest.wait(r'name=beta opened id=(\d+)', 'beta registration', start)
            start = guest.send('sessionctl activate 2')
            guest.wait(r'OK_SESSIOND event=activate id=2 seat_client=\d+ result=ok', 'the activation', start)
            released = guest.wait(r'name=alpha released grant=1', 'alpha release', start)
            enabled = guest.wait(ENABLED.format(name='beta'), 'beta enabled', start)
            if enabled.start() < released.start():
                raise RuntimeError('beta was enabled before alpha released')
            screen('session2-beta', COLOURS['beta'])
            start = guest.send('sessionctl list')
            listing = guest.wait(r'OKSESS1 LIST sessions=2 active=2[\s\S]*?END', 'the session list', start)[0]
            result['sessions'] = listing.replace('\r', '').splitlines()

            start = guest.send('sessionctl terminate 2')
            guest.wait(r'OK_SESSIOND event=terminate id=2 result=ok', 'the termination', start)
            guest.wait(r'OK_SEATD event=(holder-exited|holder-killed|exit-unconfirmed) id=2', 'beta gone', start)
            guest.wait(ENABLED.format(name='alpha'), 'alpha enabled again', start)
            guest.wait(r'OK_SESSIOND event=ended id=2 leader=\d+ runtime=kept', 'session 2 dropped', start)
            screen('session1-again', COLOURS['alpha'])
            guest.wait(r'OK_SEATD acquired id=1 grant=\d+', 'alpha confirmed again', start)
            start = guest.send('sessionctl list')
            guest.wait(r'OKSESS1 LIST sessions=1 active=1[\s\S]*?SESSION id=1 .*seat=1', 'handback owner', start)
            start = guest.send('sessionctl terminate 1')
            guest.wait(r'OK_SESSIOND event=ended id=1 leader=\d+ runtime=removed', 'session 1 dropped', start)
            seat_end = re.search(r'OK_SEATD event=(holder-exited|holder-killed|exit-unconfirmed) id=2', guest.view())
            result['seat_handback'] = seat_end[1]

            start = guest.send('service-ctl halt')
            guest.wait(r'OK_SHUTDOWN clean=1 action=halt', 'the clean halt', start, timeout=90)
            if 'OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed' not in guest.view(start):
                raise RuntimeError('the halt did not seal the root')
        finally:
            guest.stop(out / 'serial.log')
        if args.smp > 1:
            result['smp'] = check_desktop_smp(guest.serial, args.arch, args.smp)
        fsck = subprocess.run(['e2fsck', '-fn', str(disk)], capture_output=True, text=True)
        if fsck.returncode:
            raise RuntimeError(f'e2fsck -fn after the halt:\n{fsck.stdout}')
    result['fsck'] = 'clean'
    (out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    hot = f'pty={result["hot_pty"]["node"]}' + (' cpu=1-offline-online' if args.smp > 1 else '')
    print(f'PASS scope=hardware arch={args.arch} cpus={args.smp} supervised=devd,seatd,sessiond '
          f'inventory=nodes:{result["devd_ready"]["nodes"]},cpus:{result["devd_ready"]["cpus"]},'
          f'modules:{result["devd_ready"]["modules"]} hot={hot} '
          f'seat0_policy={result["seat0_policy"]["result"]}:errno{result["seat0_policy"]["errno"]} '
          f'sessions=2 activate=pass terminate=pass handback={result["seat_handback"]} halt=clean-sealed fsck=clean',
          flush=True)
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except RuntimeError as error:
        print(f'FAIL {error}', flush=True)
        sys.exit(1)
