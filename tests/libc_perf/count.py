"""Count guest instructions from QEMU 8.2 linux-user logs for fixed code."""
import argparse
from collections import Counter
from pathlib import Path
import subprocess


def symbols(program):
    result = {}
    for line in subprocess.check_output(["nm", "-n", program], text=True).splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[1] in "tTwW":
            result[int(fields[0], 16)] = fields[2]
    return result


def count(command, single=False, region=False, qemu="qemu-x86_64", expected=0):
    # Multithreaded translation and execution records can interleave. Use
    # one instruction per block there, with no translation log to correlate.
    flags = ["-one-insn-per-tb", "-d", "exec,nochain"] if single else ["-d", "op,exec,nochain"]
    start = end = None
    if region:
        names = symbols(command[0])
        start = next(pc for pc, name in names.items() if name == "bench_begin")
        end = next(pc for pc, name in names.items() if name == "bench_end")
    active = not region
    starts = stops = 0
    blocks = {}
    block = []
    visits = Counter()
    cpu = ["-cpu", "max"] if qemu == "qemu-x86_64" else []
    if qemu == "qemu-ppc":
        cpu = ["-cpu", "e500v2"]
    with subprocess.Popen([qemu, *cpu, *flags, *command],
                          stderr=subprocess.PIPE, stdout=subprocess.DEVNULL) as proc:
        for line in proc.stderr:
            if line.startswith(b"OP:"):
                if block and blocks.setdefault(block[0], block) != block:
                    raise ValueError("ambiguous block at " + hex(block[0]))
                block = []
            elif line.startswith(b" ---- "):
                block.append(int(line.split()[1], 16))
            elif line.startswith(b"Trace "):
                pc = int(line.split(b"/", 2)[1], 16)
                if pc == start:
                    active = True
                    starts += 1
                if pc == end:
                    active = False
                    stops += 1
                if active:
                    visits[pc] += 1
        if block and blocks.setdefault(block[0], block) != block:
            raise ValueError("ambiguous final block")
        if proc.wait() != expected:
            raise RuntimeError((command, proc.returncode))
    if not visits or (region and (starts, stops) != (1, 1)):
        raise ValueError("missing trace or markers")
    if single:
        return visits
    instructions = Counter()
    for pc, times in visits.items():
        for address in blocks[pc]:
            instructions[address] += times
    return instructions


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--single", action="store_true")
    parser.add_argument("--region", action="store_true")
    parser.add_argument("--qemu", default="qemu-x86_64")
    parser.add_argument("--expected", type=int, default=0)
    parser.add_argument("--profile", type=Path)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    counts = count(args.command, args.single, args.region, args.qemu, args.expected)
    print(sum(counts.values()))
    if args.profile:
        with args.profile.open("w") as out:
            for address, n in sorted(counts.items()):
                print(hex(address), n, file=out)
