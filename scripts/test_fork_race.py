#!/usr/bin/env python3
"""Run the static-musl fork race probe (tests/musl/fork_race.c) on scratch ext4 with N vCPUs.

One thread stores into copy-on-write pages and two map and unmap memory while
the main thread forks; each child checks that its copy is one moment of the
writer's sequence and stays unchanged. The probe prints one FORK_RACE_PASS
line. A writer that never stored during a fork raced nothing, so `moved` must
not be zero. With several vCPUs the kernel's OK_SMP line must show each of
them online on the profiles that start secondaries, and a debug kernel's
OK_SMP_CPUS must show user code on every online CPU. This is QEMU evidence, not physical hardware.
"""
from pathlib import Path
import argparse
import json
import re
import shutil
import subprocess
import sys
import time

from qemu_distro import SMP_MAX_CPUS, command_for, smp_fields, smp_problem
from test_futex_smp_atomic import CPUS, PROMPT, SMP, cpu_counters, probe_entries, receive, sha
from test_smp_stress import tcg_threads
TOOLS = Path(__file__).resolve().parents[1] / 'tools'
sys.path.insert(0, str(TOOLS))
from build_musl_probe import admit_musl_build
from kernel_sdk import ARCH_TRIPLES, validate_sdk
from musl_source import inspect_elf

SOURCE = TOOLS.parent / 'tests/musl/fork_race.c'
RESULT = re.compile(rb'FORK_RACE_(PASS|FAIL) arch=([a-z0-9_]+)([^\r\n]*)\r?\n')


def result_problem(match, arch, forks):
    """What is wrong with the probe's line, or None."""
    text = match.group(0).decode().strip()
    if match.group(1) != b'PASS' or match.group(2).decode() != arch:
        return 'probe failed: ' + text
    counts = dict(token.split('=') for token in match.group(3).decode().split())
    if counts.get('forks') != str(forks):
        return 'probe forks differ from the requested run: ' + text
    idle = [name for name in ('passes', 'maps', 'moved') if int(counts.get(name, 0)) == 0]
    return f'nothing raced the forks ({", ".join(idle)} is zero): {text}' if idle else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--arch', choices=ARCH_TRIPLES, required=True)
    parser.add_argument('--mode', choices=('debug', 'release'), required=True)
    for name in ('qemu', 'kernel', 'kernel-sdk', 'rootfs-tree', 'probe', 'musl-build', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--smp', type=int, default=2, help='QEMU vCPUs (default 2)')
    parser.add_argument('--forks', type=int, default=200, help='children (default 200)')
    parser.add_argument('--timeout', type=float, default=600)
    args = parser.parse_args()
    if not 1 <= args.smp <= SMP_MAX_CPUS:
        raise SystemExit(f'--smp must be from 1 to {SMP_MAX_CPUS}')
    if not 1 <= args.forks <= 1000000:
        raise SystemExit('--forks must be from 1 to 1000000')
    validate_sdk(args.kernel_sdk.resolve(), args.arch, args.mode)
    musl = admit_musl_build(args.musl_build.resolve(), args.arch)
    manifest_path = args.probe.resolve().parent / 'manifest.json'
    manifest = json.loads(manifest_path.read_text())
    if (manifest.get('architecture') != args.arch or manifest.get('mode') != args.mode or
            manifest.get('source_manifest_sha256') != sha(args.musl_build.resolve() / 'manifest.json') or
            musl['mode'] != args.mode or manifest.get('elf_sha256') != sha(args.probe.resolve()) or
            manifest.get('probe_sha256') != sha(SOURCE)):
        raise ValueError('probe is not the exact mode-matching musl build of tests/musl/fork_race.c')
    inspect_elf(args.probe.resolve(), args.arch)
    if args.probe.read_bytes()[7] != 3:
        raise ValueError('probe lacks the Linux ELF personality')
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    root = out / 'root'
    shutil.copytree(args.rootfs_tree.resolve(), root, symlinks=True)
    shutil.copy2(args.probe.resolve(), root / 'bin/fork-race')
    (root / 'bin/fork-race').chmod(0o755)
    disk = out / 'rootfs.ext4.img'
    with (out / 'package.log').open('xb') as log:
        subprocess.run([sys.executable, '-B', str(TOOLS / 'mkext4.py'), '--root', str(root), '--out', str(disk)],
                       check=True, stdout=log, stderr=subprocess.STDOUT)
    kernel = out / 'kernel-input.bin'
    shutil.copy2(args.kernel.resolve(), kernel)
    command = command_for(args.qemu.resolve(), args.arch, kernel, disk, 'none', native_profile=True, cpus=args.smp)
    command += ['-name', 'fork-race,debug-threads=on']
    record = dict(schema=1, architecture=args.arch, mode=args.mode, scope='actual-static-musl-qemu-fork-race',
                  status='running', command=command, cpus=args.smp, forks=args.forks,
                  sdk_manifest_sha256=sha(args.kernel_sdk.resolve() / 'manifest.json'),
                  musl_manifest_sha256=sha(args.musl_build.resolve() / 'manifest.json'),
                  probe_sha256=sha(args.probe.resolve()), kernel_sha256=sha(kernel),
                  qemu_sha256=sha(args.qemu.resolve()), input_disk_sha256=sha(disk),
                  script_sha256=sha(Path(__file__)), physical=False)
    serial = bytearray()
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        receive(process, serial, lambda: b'OK_DISTRIBUTION boot=complete' in serial and PROMPT in serial,
                time.monotonic() + args.timeout)
        record['accelerator'], record['tcg_threads'] = tcg_threads(process.pid)
        boot = SMP.findall(serial)
        if len(boot) != 1:
            raise RuntimeError(f'expected one kernel OK_SMP hardware line before the prompt, saw {len(boot)}')
        record['kernel_smp'] = boot[0].decode().strip()
        fields = smp_fields(record['kernel_smp'])
        problem = smp_problem(fields, args.arch, args.smp)
        if problem:
            raise RuntimeError('kernel SMP report does not fit the guest: ' + problem)
        online = record['online_cpus'] = int(fields['online'])
        baseline = list(CPUS.finditer(serial))
        baseline = cpu_counters(baseline[-1].group(0)) if baseline else None
        # A release kernel does not print the counters.
        reports = online >= 2 and args.mode == 'debug'
        start = len(serial)
        process.stdin.write(b'/bin/fork-race %d\n' % args.forks)
        process.stdin.flush()
        began = time.monotonic()

        def finished():
            match = RESULT.search(serial, start)
            if match is None or PROMPT not in serial[match.end():]:
                return False
            return match.group(1) != b'PASS' or not reports or CPUS.search(serial, match.end()) is not None
        receive(process, serial, finished, time.monotonic() + args.timeout)
        record['probe_seconds'] = round(time.monotonic() - began, 2)
        match = RESULT.search(serial, start)
        record['result'] = match.group(0).decode().strip()
        problem = result_problem(match, args.arch, args.forks)
        if problem:
            raise RuntimeError(problem)
        if reports:
            line = list(CPUS.finditer(serial, match.end()))[-1].group(0)
            record['kernel_smp_cpus'] = line.decode().strip()
            _, entered = probe_entries(line, baseline, online)
            record['probe_user_entries'] = {str(cpu): value for cpu, value in entered.items()}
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
        (out / 'result.json').write_text(json.dumps(record, indent=2, sort_keys=True) + '\n')
    print(f'PASS {args.arch}/{args.mode} smp={args.smp} seconds={record["probe_seconds"]}: {record["result"]}')


if __name__ == '__main__':
    main()
