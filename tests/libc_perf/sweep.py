"""Run in the build directory containing m (musl), g (glibc) and startup binaries."""
from pathlib import Path

from count import count


def row(case, size, rounds):
    values = [sum(count(["./" + k, case, str(size), str(rounds)],
                        single=case == "thread", region=True).values()) for k in "mg"]
    print(case, size, rounds, *values, flush=True)


for linkage in ("static", "dynamic"):
    print(linkage, *(sum(count(["./" + k + "-" + linkage]).values()) for k in "mg"), flush=True)
for case in ("control", "memcpy", "memset", "strlen", "strchr", "memcmp"):
    for n in ((8,) if case == "control" else (0, 8, 32, 256, 4096)):
        row(case, n, 32)
row("early", 4096, 32)
for n in (16, 256, 4096):
    row("pair", n, 256)
for case in ("fread", "fwrite", "printf", "snprintf", "floatfmt", "locale", "collate", "utf8", "mutex"):
    row(case, 64, 256)
for n in (32, 1024):
    row("qsort", n, 1)
for _ in range(3):
    row("thread", 0, 16)
for path in sorted(Path.cwd().glob("*.events")):
    row("replay", path.name, 1)
