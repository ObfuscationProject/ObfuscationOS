"""Group a count.py PC profile by nearest preceding static text symbol."""
from bisect import bisect_right
from collections import Counter
import sys

from count import symbols

program, profile = sys.argv[1:]
names = symbols(program)
starts = sorted(names)
cost = Counter()
with open(profile) as trace:
    for line in trace:
        pc, times = line.split()
        index = bisect_right(starts, int(pc, 16)) - 1
        name = names[starts[index]] if index >= 0 else "unknown"
        cost[name] += int(times)
print("total", sum(cost.values()))
for name, instructions in cost.most_common():
    print(name, instructions)
