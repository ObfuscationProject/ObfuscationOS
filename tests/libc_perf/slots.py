"""Turn the x86-64 recorder stream into pointer-independent replay slots."""
from collections import Counter
from pathlib import Path
import struct
import sys


def convert(path):
    live = {}
    sizes = []
    counts = Counter()
    peak = 0
    events = bytearray()
    for op, old, new, size in struct.iter_unpack("=QQQQ", path.read_bytes()):
        if op == 3 and not size and not new:
            op = 0
        if op and not new:
            raise ValueError("failed allocation")
        if old and old not in live:
            # libc can allocate internally without visiting the public hook.
            counts["unmatched"] += 1
            if not op:
                continue
            old = 0
        if old:
            slot = live.pop(old)
        else:
            slot = len(sizes)
            sizes.append(size)
        if op:
            if new in live:
                raise ValueError("duplicate live pointer")
            live[new] = slot
            peak = max(peak, len(live))
        counts[op] += 1
        events.extend(struct.pack("=III", op, slot, size))
    if not sizes or len(events) >= 65536 * 12:
        raise ValueError("empty or oversized trace")
    path.with_suffix(".events").write_bytes(events)
    print(path.name, counts, "initial <=64", sum(s <= 64 for s in sizes), "of", len(sizes), "peak", peak)


for name in sys.argv[1:]:
    convert(Path(name))
