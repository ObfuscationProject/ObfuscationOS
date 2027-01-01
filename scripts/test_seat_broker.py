#!/usr/bin/env python3
"""seatd under PID1 brokering seat0 between sessions (scope=hardware, QEMU).

  test_seat_broker.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.ext4.img --out DIR

The journalled rootfs gets an /etc/services.conf (written offline with
debugfs, root-owned 0644) that makes PID1 supervise `seatd` as a notify
service before the console. The machine has a virtio-gpu (gpu0, the client's
/dev/display0) as in scripts/test_display_input.py. On the shell:

1. `seatclient alpha ff0000 &`: the first client is enabled at once; it
   acquires the kernel lease (generation G1) and presents red.
2. `seatclient beta 00ff00 &` registers and waits.
3. `seatctl switch 2`: alpha is DISABLEd, releases the lease and
   acknowledges; only then is beta enabled, acquires a newer generation and
   presents green.
4. `seatclient gamma 0000ff --ignore-disable &`, `seatctl switch 3`: beta
   hands over to gamma (blue).
5. `seatctl switch 1`: gamma ignores DISABLE; after seatd's deadline it is
   killed (forced revocation), its exit ends the kernel lease, and alpha
   acquires it again (red).
6. `seatctl status` reports alpha active, three switches and one forced
   revocation; `seatctl revoke` takes the seat back (alpha releases).
7. `service-ctl restart seatd`: the clients see their connection close and
   PID1 starts a new seatd; then `service-ctl halt` stops the graph and seals
   the root.

Each display step is checked with a QMP screendump of gpu0. Lease
generations must strictly increase and every ENABLE must follow the previous
holder's release or death.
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

from qemu_distro import qemu_exit
from test_display_input import Qmp, console_prompt, client_view, guest_command, read_ppm

SERVICES = (b'OK_SERVICE_MANIFEST 2\n'
            b'service seatd notify /bin/seatd - 0 0\n'
            b'service console simple /bin/oksh seatd 0 0\n')
COLOURS = {'alpha': (255, 0, 0), 'beta': (0, 255, 0), 'gamma': (0, 0, 255)}
ENABLED = r'OK_SEAT_SESSION name={name} enabled grant=(\d+) lease=pass generation=(\d+) present=pass'


def install_services(disk: Path, directory: Path) -> None:
    """Replace /etc/services.conf offline: root-owned, mode 0644, as PID1 requires."""
    source = directory / 'services.conf'
    source.write_bytes(SERVICES)
    script = directory / 'debugfs.cmd'
    script.write_text(f'rm /etc/services.conf\nwrite {source} /etc/services.conf\n'
                      'sif /etc/services.conf uid 0\nsif /etc/services.conf gid 0\n'
                      'sif /etc/services.conf mode 0100644\n')
    subprocess.run(['debugfs', '-w', '-f', str(script), str(disk)], check=True, capture_output=True)
    listing = subprocess.run(['debugfs', '-R', 'cat /etc/services.conf', str(disk)], check=True,
                             capture_output=True).stdout
    if listing != SERVICES:
        raise RuntimeError('debugfs did not install the services manifest')
    fsck = subprocess.run(['e2fsck', '-fn', str(disk)], capture_output=True, text=True)
    if fsck.returncode:
        raise RuntimeError(f'the edited image is not clean:\n{fsck.stdout}')


def centre(path: Path) -> tuple[int, int, int]:
    width, height, pixels = read_ppm(path)
    offset = ((height // 2) * width + width // 2) * 3
    return tuple(pixels[offset:offset + 3])


class Guest:
    def __init__(self, args, disk: Path, qmp_path: Path, cpus: int = 1):
        self.args = args
        self.serial = bytearray()
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                                args.arch == 'ppc', cpus)
        self.command = command
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT)
        self.deadline = time.monotonic() + args.timeout

    def view(self, start: int = 0) -> str:
        return client_view(bytes(self.serial[start:])).decode(errors='replace')

    def wait(self, pattern: str, what: str, start: int = 0, timeout: float = 60) -> re.Match:
        limit = min(self.deadline, time.monotonic() + timeout)
        while True:
            match = re.search(pattern, self.view(start))
            if match:
                return match
            if time.monotonic() >= limit:
                raise RuntimeError(f'timed out waiting for {what}')
            readable, _, _ = select.select([self.process.stdout], [], [], 0.1)
            if readable:
                chunk = os.read(self.process.stdout.fileno(), 65536)
                if not chunk:
                    raise RuntimeError(f'{qemu_exit(self.process.wait(timeout=5))} while waiting for {what}')
                self.serial.extend(chunk)
                for bad in ('OK_TEST_FAIL ', 'OK_SEAT_SESSION name=', 'state=failed'):
                    for line in re.findall(rf'{bad}[^\r\n]*', self.view()):
                        if bad != 'OK_SEAT_SESSION name=' or ' fail=' in line:
                            raise RuntimeError(f'guest failure: {line}')

    def send(self, command: str) -> int:
        start = len(self.serial)
        self.process.stdin.write((command + '\n').encode())
        self.process.stdin.flush()
        return start

    def stop(self, log: Path) -> None:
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
        log.write_bytes(bytes(self.serial))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--arch', required=True)
    parser.add_argument('--qemu', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--rootfs', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--timeout', type=float, default=420)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result: dict = {'arch': args.arch, 'scope': 'hardware (QEMU emulated devices)'}
    with tempfile.TemporaryDirectory(prefix='ok-seatd-') as name:
        directory = Path(name)
        disk = directory / 'disk.img'
        shutil.copy2(args.rootfs, disk)
        install_services(disk, directory)
        qmp_path = directory / 'qmp.sock'
        guest = Guest(args, disk, qmp_path)
        result['command'] = guest.command
        try:
            qmp = Qmp(qmp_path, guest.deadline)

            def screen(label: str, expected: tuple[int, int, int]) -> None:
                dump = out / f'{label}.ppm'
                qmp.command('screendump', filename=str(dump), device='gpu0')
                seen = centre(dump)
                result.setdefault('screens', {})[label] = list(seen)
                if seen != expected:
                    raise RuntimeError(f'{label}: gpu0 shows {seen}, expected {expected}')

            guest.wait(r'OK_SEATD ready pid=(\d+)', 'seatd readiness', timeout=args.timeout)
            guest.wait(console_prompt('oksh>'), 'the shell', timeout=args.timeout)
            if not re.search(r'NATIVE_PID1 [^\r\n]*event=notify-ready service=seatd', guest.view()):
                raise RuntimeError('PID1 did not report seatd ready')
            first_seatd = re.search(r'OK_SEATD ready pid=(\d+)', guest.view())[1]

            start = guest.send('seatclient alpha ff0000 &')
            guest.wait(r'name=alpha opened id=1', 'alpha registration', start)
            g1 = guest.wait(ENABLED.format(name='alpha'), 'alpha enabled', start)
            generations = [int(g1[2])]
            guest.wait(r'OK_SEATD acquired id=1 grant=1 generation=' + g1[2], 'seatd recording the lease', start)
            screen('1-alpha', COLOURS['alpha'])

            start = guest.send('seatclient beta 00ff00 &')
            guest.wait(r'name=beta opened id=2', 'beta registration', start)
            start = guest.send('seatctl switch 2')
            guest.wait(r'OKSEAT1 OK', 'the switch reply', start)
            released = guest.wait(r'name=alpha released grant=1', 'alpha release', start)
            enabled = guest.wait(ENABLED.format(name='beta'), 'beta enabled', start)
            if enabled.start() < released.start():
                raise RuntimeError('beta was enabled before alpha released the lease')
            generations.append(int(enabled[2]))
            screen('2-beta', COLOURS['beta'])

            start = guest.send('seatclient gamma 0000ff --ignore-disable &')
            guest.wait(r'name=gamma opened id=3', 'gamma registration', start)
            start = guest.send('seatctl switch 3')
            guest.wait(r'name=beta released grant=2', 'beta release', start)
            enabled = guest.wait(ENABLED.format(name='gamma'), 'gamma enabled', start)
            generations.append(int(enabled[2]))
            screen('3-gamma', COLOURS['gamma'])

            start = guest.send('seatctl switch 1')
            guest.wait(r'name=gamma ignoring_disable grant=3', 'gamma ignoring DISABLE', start)
            forced = guest.wait(r'OK_SEATD event=forced-revoke-timeout id=3 pid=(\d+)', 'forced revocation', start)
            ended = guest.wait(r'OK_SEATD event=(holder-killed|exit-unconfirmed) id=3', 'gamma gone', start)
            enabled = guest.wait(ENABLED.format(name='alpha'), 'alpha enabled again', start)
            if enabled.start() < ended.start():
                raise RuntimeError('alpha was enabled before gamma was gone')
            generations.append(int(enabled[2]))
            result['forced'] = {'pid': int(forced[1]), 'end': ended[1]}
            screen('4-alpha-again', COLOURS['alpha'])
            if generations != sorted(set(generations)):
                raise RuntimeError(f'lease generations do not increase: {generations}')
            result['generations'] = generations

            start = guest.send('seatctl status')
            status = guest.wait(r'OKSEAT1 STATUS active=(\d+) enables=(\d+) switches=(\d+) revocations=(\d+) '
                                r'forced=(\d+)[\s\S]*?END', 'the status', start)
            if (status[1], status[3], status[5]) != ('1', '3', '1'):
                raise RuntimeError(f'unexpected status: {status[0]}')
            result['status'] = status[0].replace('\r', '').splitlines()
            start = guest.send('seatctl revoke')
            guest.wait(r'name=alpha released grant=4', 'alpha release on revoke', start)
            start = guest.send('seatctl status')
            guest.wait(r'OKSEAT1 STATUS active=0 [^\r\n]*revocations=1', 'the seat free after revoke', start)

            start = guest.send('service-ctl restart seatd')
            guest.wait(r'name=alpha closed', 'alpha seeing seatd stop', start)
            guest.wait(r'name=beta closed', 'beta seeing seatd stop', start)
            restarted = guest.wait(r'OK_SEATD ready pid=(\d+)', 'the new seatd', start)
            if restarted[1] == first_seatd:
                raise RuntimeError('seatd was not restarted')
            result['seatd_pids'] = [int(first_seatd), int(restarted[1])]
            guest.wait(console_prompt('oksh>'), 'the shell', len(guest.serial) - 200 if len(guest.serial) > 200 else 0)

            start = guest.send('service-ctl halt')
            guest.wait(r'OK_SHUTDOWN clean=1 action=halt', 'the clean halt', start, timeout=90)
            if 'OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed' not in guest.view(start):
                raise RuntimeError('the halt did not seal the root')
            result['halt'] = 'clean-sealed'
        finally:
            guest.stop(out / 'serial.log')
        fsck = subprocess.run(['e2fsck', '-fn', str(disk)], capture_output=True, text=True)
        if fsck.returncode:
            raise RuntimeError(f'e2fsck -fn after the halt:\n{fsck.stdout}')
    result['fsck'] = 'clean'
    (out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f'PASS scope=hardware arch={args.arch} broker=seatd supervised=pid1 switches=3 forced=1 '
          f'end={result["forced"]["end"]} generations={",".join(map(str, generations))} revoke=pass '
          f'restart=pass halt=clean-sealed fsck=clean', flush=True)
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except RuntimeError as error:
        print(f'FAIL {error}', flush=True)
        sys.exit(1)
