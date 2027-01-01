# Would a different C library make programs faster?

Keep [musl as the primary libc](decisions/0001-musl-primary-userland.md).
The largest saving we could demonstrate was in the terminal. On x86_64,
asking the compiler for equality on small blocks of a row cut a typing
test from **7.93 million to 1.07 million guest instructions** with the
same musl. All ten profiles need fewer instructions, so the terminal
compares rows this way. With glibc the same code costs 36% more, which
concerns only the hosted tests.

There is a case for trying an allocator in Vim. Python and Git provide
much less evidence for that change. Replacing the entire library would
also change startup, TLS, threads, locale, stdio, the loader and the ABI
of existing ports. See the separate [glibc compatibility plan](design/GLIBC.md).

## What the counts mean

The comparison uses hosted Linux x86_64 binaries, upstream musl 1.2.5 from
the [pinned archive](../ports/musl/port.json) built with GCC 13.3.0 and
`CFLAGS=-O2`, and Ubuntu glibc 2.39-0ubuntu8.14 from the host. Both test
programs use the same GCC. This compares available builds, including
glibc's CPU dispatch. Only the terminal experiment below also runs on
the other nine profiles. OS checkout base was `a0c77332`.

[The counter](../tests/libc_perf/count.py) runs QEMU linux-user 8.2.2
with `-cpu max -d op,exec,nochain` on x86_64. Each instruction-start
marker in the translation log contributes once per execution of its
block. Disabling chaining makes block entries visible. The counter
rejects conflicting translations at the same PC. Use fixed code without
fork, faults or signals that interrupt a block. For threads it uses
`-one-insn-per-tb -d exec,nochain` and counts entries across threads,
avoiding any need to pair concurrent translation records. The startup
checks also gave identical totals in both modes.

These are guest user instructions under that counting convention. They
exclude Linux kernel work, scheduling delays, page fault service and
device latency. A vector instruction and a byte operation each count
once. QEMU can re-enter a REP instruction for each iteration. This
particularly favours a wide REP over a byte REP and can reverse a
hardware throughput comparison. No clock, cycles, energy, guest boot
time or interactive latency is inferred here.

## Where our programs spend instructions

The first four rows use static musl binaries. Values are **instructions**,
including startup and exit. Each column after Total sums selected symbol
bodies, excluding callees outside the group.

| Workload | Total | Allocation | Byte/string | Formatting |
|---|---:|---:|---:|---:|
| Terminal, 16 keys | 7,930,567 | 2,247 | 7,438,686 | 0 |
| Launcher, 13 entries | 143,968 | 26,688 | 22,754 | 31,697 |
| Python 3.15.3, JSON | 141,729,275 | 1,059,092 | 3,856,173 | 567 |
| Vim 9.2.1617, substitution | 2,931,490 | 380,361 | 119,324 | 14,700 |

* [Desktop driver](../tests/libc_perf/desktop.c) runs the actual
  `vt_write` and `term_view_damage` on an 80×24 grid, one ASCII byte
  per invalidation after the first snapshot. Separately it calls
  `dk_entries_read` on [the launcher files](../apps/gui/entries),
  checks ordering and frees the entries. It omits font drawing, the
  compositor, PTY and input transport. In the terminal, 7,420,720
  instructions (93.6%) were in `memcmp`. In the launcher,
  `printf_core` alone took 23,465. The sort's `qsort_r`, `cycle`,
  `sift` and `trinkle` together took 4,823, excluding copies and
  comparisons.
* The distribution Python executable loads the zipped standard library,
  imports JSON and serialises 200 dictionaries. The evaluation loop
  took 19.12M and `inflate_fast` 15.13M. Even eliminating every
  instruction attributed to the selected allocator routines would
  remove only 0.75% of this run. Mutex lock and unlock together took
  53,586. A second run totalled 142,005,058.
* The distribution Vim objects were relinked with their original
  ncursesw and musl inputs, retaining symbols. Ex mode replaced every
  `1` with `x` in the decimal numbers 1 through 200 and quit without
  saving. Two runs agreed. Vim's own `utf_convert` took 290,497
  instructions, while libc `memcmp` took 2,967. An improvement to
  libc multibyte conversion would miss that Vim loop.

[Attribution](../tests/libc_perf/attribute.py) assigns PCs to the
nearest preceding `nm -n` text symbol. Aliases, stripped local symbols
and inlining limit precision. Allocation sums `malloc`, `calloc`,
`realloc`, `free`, `__libc_malloc_impl`, `__libc_realloc`, `__libc_free`,
`__malloc_alloc_meta`, `alloc_slot`, `get_meta` and `nontrivial_free`.
Byte/string sums `memcpy`, `memset`, `memcmp`, `strlen`, `strchr` and
`strchrnul`. Formatting sums `snprintf`, `vsnprintf`, `vfprintf` and
`printf_core`. These are indicators of where to look. For example,
compiler-expanded comparisons are charged to the caller.

### Git and PACE

These two runs used **dynamic host glibc**. The PACE executable ran
the patched 1.3.11 reactor, coroutine and cancellation paths in
[the queue model](../tests/pace/queue_model.cpp). Only the queue is
modelled. Git 2.43.0 ran a no-index diff of the two Vim inputs. The
following are uninstrumented QEMU profiles. The function columns count
**visits to entry PCs**, including calls within libc.

| Program | Whole instructions | In libc mapping | malloc / free | memcpy / memset | strlen / strchr / memcmp | fwrite | mutex lock / unlock |
|---|---:|---:|---:|---:|---:|---:|---:|
| Git | 4,307,130 | 1,143,612 | 1,728 / 481 | 2,235 / 81 | 2,732 / 136 / 135 | 304 | 36 / 36 |
| PACE | 1,945,232 | 33,518 | 32 / 31 | 1 / 13 | 84 / 0 / 49 | 0 | 7 / 7 |

For this glibc build, read the libc base from the file-backed
2,170,256-byte mapping in `qemu-x86_64 -cpu max -strace` on each program.
Add the offsets of `dlsym(RTLD_DEFAULT, name)` relative to the
`dladdr` image base from a helper run under the same QEMU CPU. This
selects the actual IFUNC implementations. Look up the corresponding
PCs in the profile. Mapping totals exclude the loader and libstdc++.
Git visited `qsort` once and `setlocale` three times. Neither run
visited `pthread_create`. PACE's libc share was 1.7% including startup.
This short run says little about a busy, multithreaded server.

## Allocation with real lifetimes

[record.c](../tests/libc_perf/record.c) intercepts public allocation calls
on the host via glibc's `__libc_*` functions. [slots.py](../tests/libc_perf/slots.py)
replaces addresses with stable slots. Replay preserves call order,
requested bytes, reallocations and frees. There were no unmatched
pointers in this sample. Calls bypassing the public hooks are invisible.
The inputs are the desktop driver, the queue model and the same tasks
on host Python 3.12.3, Git 2.43.0 and Vim 9.1. The version and allocation
policy differences from the distribution are reasons to keep the PC
profiles separate.

| Capture | malloc / calloc / realloc / free | Initial requests ≤64 B / all | Peak live | musl | glibc |
|---|---:|---:|---:|---:|---:|
| Launcher | 1 / 0 / 14 / 15 | 4 / 15 | 3 | 28,019 | 3,990 |
| Terminal | 0 / 4 / 0 / 4 | 0 / 4 | 4 | 2,781 | 134,240 |
| Python | 3,718 / 26 / 202 / 3,730 | 2,738 / 3,761 | 2,805 | 1,529,962 | 1,512,171 |
| Git | 1,376 / 85 / 416 / 450 | 1,372 / 1,813 | 1,404 | 523,415 | 493,887 |
| Vim | 1,788 / 248 / 22 / 1,153 | 1,902 / 2,044 | 904 | 628,236 | 412,643 |
| PACE | 32 / 0 / 0 / 31 | 17 / 32 | 25 | 25,336 | 8,959 |

The last columns count the entire replay loop, including dispatch and
checks. Input parsing and cleanup at exit are outside the markers.
`realloc(NULL,n)` starts a lifetime. Null frees are omitted. Replay
uses `calloc(1,total)`, leaves payloads untouched and retains outstanding
objects. It therefore misses real memory traffic, including first
writes to demand-zero pages. In particular, do not extrapolate the
terminal's four large zeroed allocations to a frame rate.

For comparison, 256 immediate malloc/free pairs cost 500,314 / 34,966
instructions at 16 bytes, 382,368 / 34,963 at 256 and 155,125 / 95,492
at 4,096 (musl / glibc). The 16-byte process made 103 mmap and 101
munmap calls under musl and none under glibc. The Python replay made
210 and 199 under musl versus 2 and 0 under glibc, counted with QEMU
`-strace` over the whole process. Even when instruction counts are
close, kernel work can differ substantially. The one-live-object loop
would grossly overstate the saving for Python or Git.

## Isolated costs on x86_64

[bench.c](../tests/libc_perf/bench.c) is static, non-PIE, `-O2
-fno-builtin -pthread`. A compiler memory barrier in the loop prevents
hoisting pure calls. Totals run from entry to `bench_begin` up to, but
excluding, entry to `bench_end`. They include loop control, argument
setup and in-loop checks. A 32-iteration empty control cost 61 / 60.
The compiler can unroll the control differently, so nothing is subtracted.

### Memory and strings

Each cell is **musl / glibc instructions for 32 calls**. Buffers are
64-byte aligned and disjoint. The string length excludes the terminating
zero. The search misses and the compared buffers are equal.

| Bytes | memcpy | memset | strlen | strchr | memcmp |
|---:|---:|---:|---:|---:|---:|
| 0 | 517 / 709 | 517 / 805 | 773 / 741 | 1,573 / 997 | 484 / 678 |
| 8 | 581 / 709 | 901 / 709 | 1,061 / 741 | 2,085 / 997 | 2,244 / 1,030 |
| 32 | 677 / 677 | 1,221 / 677 | 1,733 / 997 | 3,429 / 1,285 | 7,620 / 966 |
| 256 | 1,573 / 1,253 | 1,669 / 1,125 | 8,005 / 2,501 | 15,973 / 3,717 | 57,796 / 1,926 |
| 4,096 | 16,933 / 132,357 | 17,029 / 131,877 | 115,525 / 12,101 | 231,013 / 22,917 | 917,956 / 18,502 |

Change byte zero in the 4,096-byte comparison and the counts fall to
**612 / 869**. Musl's byte loop exits early. It pays for every matching
byte on equal rows. The 4 KiB equal case also agreed in single-step mode.

### I/O, sorting, threads and text

| Operation | Repetitions | musl | glibc |
|---|---:|---:|---:|
| fread, 64 bytes from /dev/zero | 256 | 21,657 | 35,675 |
| fwrite, 64 bytes to /dev/null | 256 | 24,485 | 37,825 |
| printf, string, padded integer and newline | 256 | 351,630 | 238,787 |
| snprintf, same without newline | 256 | 372,084 | 213,990 |
| snprintf, 1.25 with three decimal places | 256 | 412,933 | 297,989 |
| qsort, 32 integers | 1 | 17,518 | 4,765 |
| qsort, 1,024 integers | 1 | 1,192,085 | 241,765 |
| Mutex lock and unlock | 256 | 13,572 | 18,692 |
| pthread_create and join, median of three batches | 16 | 18,525 | 33,980 |
| setlocale, reselect C.UTF-8 for LC_CTYPE | 256 | 56,580 | 39,940 |
| strcoll on two short UTF-8 strings | 256 | 11,270 | 14,854 |
| mbrtowc then wcrtomb, U+754C | 256 | 31,750 | 121,986 |

Streams have explicit 4 KiB buffers. Open, buffer setup, initial locale
selection and final flush are outside the markers. The 16 KiB transfers
each caused four data syscalls. Musl used readv/writev and glibc used
read/write. Formatting cost more than moving these bytes. The qsort
input is the permutation `(251*i+17) % n` with an integer comparator.
Verification follows the markers. Musl's smoothsort is sensitive to
input order. This does not predict nearly sorted or large-record costs.

Mutexes were uncontended in a single-thread process. Thread workers
return their argument. Creation batches ranged from 18,300 to 19,383
and 33,786 to 34,271 respectively in this run. Scheduling changes the
path, and the measurements omit kernel stack and scheduler work.
C.UTF-8 tests cover one valid three-byte round trip and a short
comparison. They do not establish locale equivalence.

### Empty program

| Linkage | musl | glibc |
|---|---:|---:|
| Static ET_EXEC | 1,080 | 210,022 |
| Dynamic PIE | 39,903 | 171,581 |

The [empty main](../tests/libc_perf/start.c) returns zero. Counts start
at the first user instruction, including the interpreter when present,
and end at exit. The dynamic figures include relocation and loader work.
The comparison uses the actual link modes shown, without extra DSOs.
Absolute paths, environment and loader configuration affect these
totals. Neither result is a measure of loading from disk.

## Terminal rows

musl's `memcmp` reads one byte at a time, and most rows of a terminal
are equal from one frame to the next. [view.c](../apps/gui/terminal/view.c)
therefore asks for equality in pieces of constant size, stops at the
first difference and compares any tail within the row. The compiler
turns such a piece into a few instructions without a call. No libc
source, kernel or SDK changes.

In the hosted driver, musl went from 7,930,567 to 1,073,203 instructions
(86.5% fewer, 112 more text bytes). Glibc went from 1,129,501 to
1,540,539. A library that already scans long spans efficiently can
lose to the extra branches. Scrolling, full repaints and real hardware
were not measured. If this path took 10% of a larger
workload's instructions and the rest stayed constant, the expected
reduction would be 8.6% overall. Its actual share in a session is unknown.

### Target builds of the same typing driver

These runs use the distribution's existing release musl sysroots and
compiler profiles, the current terminal sources and QEMU user mode.
Both columns include startup. Compare within a row. ISA instruction
counts are not comparable across rows. The code uses 32-byte blocks
where the compiler handled them well. Several other compilers emitted
a call per 32 bytes, for example increasing i386 to 9,416,084. Four-byte
blocks avoided that regression. The last column suggests the next
implementation to evaluate if a separate routine becomes worthwhile.

| Profile | Whole row | Blocks | Fewer | Block | String routine candidate |
|---|---:|---:|---:|---:|---|
| i386 | 8,724,675 | 3,686,065 | 57.8% | 4 | 32-bit words, no SSE requirement |
| x86_64 | 7,922,119 | 1,065,521 | 86.6% | 32 | SSE2 with bounded tail |
| aarch64 | 8,885,844 | 970,874 | 89.1% | 32 | NEON where the ABI permits |
| arm32 | 9,384,954 | 6,999,186 | 25.4% | 4 | aligned 32-bit words, optional NEON separately |
| rv64 | 8,218,753 | 5,040,391 | 38.7% | 4 | aligned 64-bit words, no V dependency |
| rv32 | 8,244,527 | 5,064,613 | 38.6% | 4 | aligned 32-bit words |
| loongarch64 | 8,226,006 | 2,927,625 | 64.4% | 4 | scalar 64-bit first, LSX separately |
| mips | 8,438,534 | 6,316,707 | 25.1% | 4 | aligned big-endian 32-bit words |
| mips64 | 8,324,180 | 6,202,704 | 25.5% | 4 | aligned big-endian 64-bit words |
| ppc | 7,563,340 | 1,996,758 | 73.6% | 4 | scalar big-endian e500, no AltiVec assumption |

[Damage checks](../tests/libc_perf/damage.c) passed on
all ten profiles. They change cells on the second row, verify the exact
rectangle and snapshot, then require no damage on an identical pass.
Widths 2–17, 79, 80 and 256 exercise block edges and tails.
They also passed on both hosted libraries.

## Gain and effort without changing libc

Estimates are engineering judgement for one developer with the existing
toolchains. Savings use the fraction of instructions in the affected
path times the fraction removed there. These estimates are scenarios. We did not measure
speedups from an alternate dependency.

* **Terminal.** Budget another 2–4 days for guest repaint comparisons,
  varied recordings and size checks before a default change. Keep the
  locally written equality helper scoped to this call site.
* **Allocator.** Try a pinned standalone MIT mimalloc build for one
  static Vim binary first. The MIT notice is also visible in the local
  CPython source under `Objects/mimalloc/alloc.c`. Review the actual
  archive, keep its notices, and build it independently of CPython's
  integration. If it matched the glibc replay saving of 34% in Vim,
  applying that to the 13% allocation share suggests **about 4.5%**
  fewer instructions overall. The analogous Python estimate is under
  0.02%. For the launcher, 18.5% times 86% suggests roughly 16%, but
  this is a tiny, cold run. Caching repeated loads or reusing its input
  buffer deserves a comparison first. Git's replay gap was 5.6% of
  allocation work alone. PACE's large relative gap concerns 32 requests.
* **Integration.** Allow 3–5 days for an x86_64 static allocator trial
  and 3–6 weeks for a ten-profile assessment. Link the complete override
  objects before libc.a, inspect the map and test that allocations from
  libc, application code and libstdc++ cross the same free boundary.
  Include calloc overflow, realloc failure, zero sizes, errno, aligned
  allocation, usable size, C++ new/delete, TLS teardown, fork and
  concurrency. Check mmap, madvise, retained pages and peak RSS. For
  i386, arm32, rv32, mips and ppc check arena reservations in a 32-bit
  address space. On every profile check atomic support, page size and
  alignment. Check byte order on MIPS and PowerPC. Do not assume that
  static replacement covers hidden calls or a dynamic loader's early
  allocations. Shared linkage needs separate qualification.
* **Strings.** Prefer a project-written, separately named equality
  routine or a pinned MIT/BSD implementation with its notices. Select
  objects per profile, keep portable C as fallback and bind only known
  callers. A linker wrap only redirects unresolved references. Verify
  symbols and disassembly for builtins, aliases and inlined paths.
  A general memcmp must return the sign of the first differing unsigned
  byte, including on big-endian machines. Test misalignment, page ends,
  zero lengths and early differences. Allow 2–4 days for one ISA and
  2–4 weeks for the matrix. Halving the entire measured byte/string
  group would save about 1.4% in Python and 2% in Vim. A single routine
  would usually save less. Do not transplant glibc implementations
  based on these numbers.

The alternatives are unqualified. The change to the terminal adds no
third-party code. No alternate allocator, distribution image,
rootfs, guest session, contention benchmark or wall-time test was run.

## Reproducing the experiment

Run from the OS root on x86_64 Linux. Supply the pinned musl tarball,
a clean PACE 1.3.11 source directory and the x86_64 SDK. The PACE
commands mirror the hosted model in
[test_build_pace.py](../tests/tools/test_build_pace.py) with optimisation
enabled. Only two exported UAPI headers are used. This run used the
ABI 110 debug export. All output directories should be fresh.

```bash
set -eu
export T="$PWD/.codex-tmp/libc"
mkdir -p "$T/headers/ok/uapi"
export HOME="$T" TMPDIR="$T" PYTHONDONTWRITEBYTECODE=1
tar -C "$T" -xzf "$MUSL_ARCHIVE"
(
    cd "$T/musl-1.2.5"
    nice -n 10 ./configure --prefix="$T/musl" --syslibdir="$T/musl/lib" CC=/usr/bin/gcc CFLAGS=-O2
    nice -n 10 make -j2
    nice -n 10 make -j2 install
)
cp "$SDK"/include/ok/uapi/{event_queue,syscall}.h "$T/headers/ok/uapi/"
cp -r "$PACE_SOURCE" "$T/pace"
for file in ports/pace/patches/*.patch; do
    patch -d "$T/pace" -p1 -F0 < "$file"
done
nice -n 10 g++ -std=c++20 -O2 -pthread -D__OBFUSCATIONOS__=1 -D__unix__=1 \
    -U__linux__ -U__linux -Ulinux -D_GNU_SOURCE -I"$T/pace/include" -I"$T/pace/src" \
    -I"$T/headers" -Ilib "$T/pace/src/runtime"/{cancellation,io_context,io_context_cancellation,io_context_io,io_context_timers,remote,poller,poller_iocp,poller_uring}.cpp \
    tests/pace/queue_model.cpp -o "$T/reactor"
nice -n 10 bash tests/libc_perf/run.sh "$T/musl/bin/musl-gcc" "$T/reactor" "$T/run"
python3 tests/libc_perf/attribute.py "$T/run/m-default-desktop" "$T/run/m-default.prof"
```

[run.sh](../tests/libc_perf/run.sh) builds and tests both settings,
captures all six traces with a private descriptor, profiles Git and
PACE and runs [the sweep](../tests/libc_perf/sweep.py). It needs
the host static libc, nm, size, QEMU user mode, Python, Git and Vim.
Keep the raw files private and local. They contain process addresses.
To repeat the startup cross-check run the following in Bash.

```bash
L="$PWD/tests/libc_perf"
(
    cd "$T/run"
    for bin in ./[mg]-{static,dynamic}; do
        nice -n 10 python3 "$L/count.py" --single "$bin"
    done
    nice -n 10 qemu-x86_64 -cpu max -strace ./m replay python.events 1
)
```

For the additional distribution profiles use an unstripped static Python
build with its matching zip and a Vim link before stripping. Run the
Vim link command from its build log with absolute object and library
paths and output in scratch. Supply the resulting paths as follows.
The isolated host interpreter keeps the target Python zip off its own
module path.

```bash
PYTHONPATH="$PYTHON_ZIP" nice -n 10 /usr/bin/python3 -I "$L/count.py" \
    --profile "$T/python.prof" "$PYTHON_ELF" -B -S -c \
    'import json;json.dumps([{"name": str(i),"value":i} for i in range(200)])'
nice -n 10 python3 "$L/count.py" --profile "$T/vim.prof" "$VIM_ELF" \
    -Nu NONE -n -i NONE -es "$T/run/lines" '+%s/1/x/g' '+qa!'
python3 "$L/attribute.py" "$PYTHON_ELF" "$T/python.prof"
python3 "$L/attribute.py" "$VIM_ELF" "$T/vim.prof"
```

For the target table use each release build's `native/driver.json`
with `nice -n 10 python3 tools/musl_cc.py DRIVER`. Compile separately
with `-std=c11 -D_POSIX_C_SOURCE=200809L -O2 -ffunction-sections
-fdata-sections -Ilib/gui -Iapps/gui/desktop -Iapps/gui/terminal`.
Use the desktop sources listed in run.sh, taking view.c once from
this tree and once from OS commit `a0c77332`. Link each set of objects
with desktop.c and `-Wl,--gc-sections`. Run
`nice -n 10 python3 tests/libc_perf/count.py --qemu qemu-ARCH ELF typing`.
Use arm for arm32, riscv32/64 for rv32/64 and e500v2 for qemu-ppc
(the counter sets this CPU because the default trapped). For the
damage test replace desktop.c with damage.c and run the ELF without
arguments.

The LoongArch linker retained unused drawing and selection references
in this reduced driver. Both variants used `-fno-asynchronous-unwind-tables
-fno-unwind-tables` and the following test-only linker argument to
make an unexpected call fatal. These functions are outside the test.

```
-Wl,-u,abort,--defsym,gui_draw_text=abort,--defsym,gui_draw_codepoint=abort,--defsym,gui_same_word=abort
```

MIPS and MIPS64 links warned about mixing abicalls and non-abicalls
objects. The tested paths ran successfully. These builds establish
neither ABI qualification nor SDK or image admission.
