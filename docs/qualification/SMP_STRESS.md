# Concurrent stress on several vCPUs

`tests/musl/smp_stress.c` is the static musl probe for the exit gate of
kernel WT2.1 `feat/smp-bringup`: concurrent filesystem, socket and fork stress
on two to four vCPUs on x86_64, aarch64 and rv64. `smp-stress [W [R]]` forks
W workers (default and maximum 6) and releases them together; each runs R
rounds (default 40) of

- a file in its own directory under `/tmp` on the ext4 root: a known pattern
  written in two parts, `fsync`, `rename` in place, reopened, its size taken
  from `lseek`, read back, compared and unlinked;
- a second file renamed from its own directory into one directory all workers
  share, so they race that directory's updates, read back there and unlinked;
- `socketpair(AF_UNIX, SOCK_STREAM)` with a forked child: four messages of
  1–768 bytes, each answered with a transform the worker checks; the child
  exits 0 only once it reads end of file after the last one;
- a forked child that execs the probe again (even rounds) or exits directly
  (odd rounds) with a status computed from the worker and round, checked by
  `waitpid`;
- a thread that keeps writing and checking its own pages while the worker
  maps, write-protects and unmaps other regions, so the address space changes
  under a thread that may run on another CPU.

Each worker writes one record to a pipe all workers share and exits 0 only if
every check held. The parent reaps and checks every worker and prints one line:

```
SMP_STRESS_PASS arch=<arch> workers=W rounds=R files=<2WR> messages=<4WR> forks=<2WR> seconds=<s>
```

or `SMP_STRESS_FAIL arch=<arch> reason=<token>`, where a worker's failure is
`worker-<w>-round-<r>-line-<probe line>-errno-<errno>`. `forks` counts every
child the workers reaped (socket peers and exec/exit children). The kernel has
16 stream buffers system-wide (a pipe takes one, a socketpair two), which bounds
the probe to six workers; `stat`/`fstat` are refused on mounts without a
qualified stat policy, so the probe does not use them.

`scripts/test_smp_stress.py` admits the probe only as the mode-matching
`tools/build_musl_probe.py` build of this source, installs it as
`/bin/smp-stress` in a copy of the staged rootfs, packages scratch ext4 with
`tools/mkext4.py` and boots it with `command_for(..., cpus=N)` (`--smp N`,
default 2), which adds `-smp N`. It requires

- exactly one kernel `OK_SMP scope=hardware` line before the prompt; on
  x86_64, aarch64 and rv64 with N > 1 it must show `cpus=N online=N`, a
  start method other than `unsupported`, `ipi=pass` and no reason; every
  other profile, and every N = 1 run, must report `online=1
  ap_start=unsupported` with a reason;
- `SMP_STRESS_PASS` for the selected architecture with exactly the requested
  counts;
- after it, the kernel report the probe's exit prints; with more than one CPU
  online its `OK_SMP_CPUS` line must name CPUs 0..N-1 and each must have
  entered user mode during the probe (its `user_entries` above the last
  `OK_SMP_CPUS` before the probe, or nonzero without one).

`--allow-up` is for developing this tooling before AP start lands: it accepts
`online=1` on the three SMP profiles and then skips the per-CPU check. It does
not pass the gate. `result.json` records `cpus`, `smp`, `allow_up`,
`online_cpus`, the kernel lines, the per-CPU counters and
`per_cpu_user_entries` (`pass` or `skipped-up`), with `physical=false`. The
native PPC profile is single-CPU, so ppc runs only with `--smp 1`.

```sh
python3 -B tools/build_musl_probe.py --arch ARCH --musl-build MUSL --toolchain TC \
  --source tests/musl/smp_stress.c --linker-script tests/musl/bootstrap.ld --out PROBE
PYTHONDONTWRITEBYTECODE=1 python3 -B scripts/test_smp_stress.py --arch ARCH --mode debug --smp 2 \
  --qemu QEMU --kernel build/ARCH/debug/distro/kernel.bin --kernel-sdk SDK \
  --rootfs-tree build/ARCH/debug/rootfs --probe PROBE/bootstrap.elf --musl-build MUSL --out OUT
```

`--ext4-format journalled` packages the scratch root as the journalled image,
so the durable ext4 writer (JBD2 batches, page-cache write-back) serves the
probe's file races off the big kernel lock; the run then also requires the
`OK_STORAGE ... writer=durable` line.

`qemu_distro.py --smp N` (`xmake qemu-distro --smp=N`) applies the same
`OK_SMP` rule to the ordinary boot gates.

Results (QEMU 10.2.0 TCG, kernel `feat/smp-bringup` debug SDK at kernel
commit c0f82db): three runs per configuration, 6 workers x 40 rounds, every
run `files=480 messages=960 forks=480`, with user entries and TLB shootdowns
waited for on every online CPU (the address-space phase).

| Profile | vCPUs | Runs | Guest seconds |
| --- | --- | --- | --- |
| x86_64 | 2 | 3/3 | 35.6, 36.3, 36.7 |
| x86_64 | 4 | 3/3 | 33.7, 33.8, 34.0 |
| aarch64 | 2 | 3/3 | 50.9, 47.4, 45.8 |
| aarch64 | 4 | 3/3 | 41.5, 41.4, 40.3 |
| rv64 | 2 | 3/3 | 39.0, 43.3, 40.7 |
| rv64 | 4 | 3/3 | 34.2, 33.6, 34.1 |

With one vCPU the probe passes on x86_64. `qemu_distro.py --smp N` boots the
native distro to `OK_USERLAND scope=hardware acceptance=pass` on the three
profiles with N = 2 and 4.

## Lifting the bring-up limits (kernel ABI 80)

The kernel follow-up runs Linux identity, clock and ext4 regular-file calls as
kernel sections without the big lock, routes device lines to any CPU, makes
futex user words atomic, synchronizes x86 TSCs, tags user TLB entries and can
stop and restart secondary CPUs. The gate grew with it:

- Since kernel smp-scaling WP6 the step and the unlocked syscall rows run
  without the big lock on every profile, and the probe's exit report carries
  `OK_SMP_KERNEL` (free and locked syscalls, free steps, overlap, bail-outs;
  per CPU `free:concurrent:witnessed:bkl_acquired:bkl_contended:bkl_syscalls`),
  `OK_SMP_KERNEL_FREE_SYSCALLS` (the former section families' names),
  `OK_SMP_KERNEL_FREE_FAMILIES`, `OK_SMP_KERNEL_BKL_FAMILIES`,
  `OK_SMP_KERNEL_BAIL_FAMILIES` and `OK_SMP_KERNEL_CHECKS`. With
  `--smp-sections on` (the default) the free syscalls cover the probe's file
  traffic (`fsync >= files`; `read`, `write`, `lseek >= 2 * files`), the
  converted families (`CONVERTED_FAMILIES`) are never dispatched under the
  lock and each ran free at least once (bail-outs, calls a runtime check sent
  to the lock, count apart by family and add up to `bail_outs`), and with two
  or more vCPUs free syscalls run on two or more CPUs and overlap other CPUs'
  work (`free_concurrent > 0`, `max_free_parallel >= 2`). `--smp-sections off`
  (a `smp_unlocked=n` kernel; the flag keeps its name) requires that nothing ran free and nothing
  bailed out. Both require `debug=` to match `--mode`, every
  `OK_SMP_KERNEL_CHECKS` counter 0 and `max_lock_depth <= 12`. Every eighth
  round the probe also runs the `OK_SMP_MM` races (a read racing the munmap
  of its buffer, a fork storm, eight processes churning their address
  spaces), a close racing a sibling thread's reads of the file (that thread
  first reads and sets its own affinity by its tid) and two descriptions'
  positioned O_APPEND writes at once; `mm=` in the PASS line. The same round
  runs a thread in short futex waits beside a hundred maps and unmaps, and a
  child that write-protects or unmaps the code its other thread spins in: only
  that child may die, of SIGSEGV.
  Since WP7a the I/O families (`fd vfs pipe unix tty net poll`) are converted
  too, the report adds `OK_SMP_KERNEL_FREE_FAMILY_CPUS` (on how many CPUs
  each family ran free), and with two or more vCPUs the families the workers
  drive (`SPREAD_FAMILIES`: `fd vfs pipe unix tty net`) must each have run
  free on two or more CPUs. The pipe round waits for each answer in `poll()`
  first, so poll arms race the child's wakes every round. Since WP7b the
  signal calls are converted (`signal` joins `CONVERTED_FAMILIES`), and a
  cpuN/online write must never run under the kernel lock
  (`CONVERTED_OPTIONAL_FAMILIES`: `hotplug`, free only in runs that write
  the attribute).
  Before WP6 the same option named kernel sections (`OK_SMP_KERNEL_FAMILIES`,
  `OK_SMP_KERNEL_DECLINES`). The receipt records QEMU's TCG thread mode from
  its host thread names (`-name ...,debug-threads=on`).
- `--require-hotplug` (a `smp_hotplug_test=y` kernel): `OK_SMP_HOTPLUG`
  counters never go back, and between the last line before the probe and the
  probe's exit report the cycles advance with `failures=0` on a secondary CPU;
  a printed `OK_SMP_HOTPLUG_BOOT` must pass every check.
- `scripts/test_futex_smp_atomic.py` runs `tests/musl/futex_smp_atomic.c`:
  FUTEX_WAKE_OP updates of one word race user atomics on the same word from
  another thread, then a copy-on-write word is checked after fork; it prints
  `FUTEX_SMP_ATOMIC_PASS ... alternated=N`. `alternated` counts alternation
  of kernel and user updates, not proven simultaneity; the lost-update check is
  the evidence.
- `scripts/test_fork_race.py` runs `tests/musl/fork_race.c`: a thread stores
  a pass number into twelve copy-on-write pages in order while the main thread
  forks and two threads map, fill and unmap memory. Each child must find one
  moment of that sequence, must not see it change afterwards, and writes into
  its copy; the writer checks that nothing of it arrives in the parent. Every
  eighth child executes the program again. `moved` counts the forks during
  which the writer stored; a run with none fails.

Results (QEMU 10.2.0 TCG, kernel bf3c63c with this tree at 3ed4160, debug
unless noted, every run multi-threaded TCG with two or more vCPUs): 27 of 27
stress runs with sections (x86_64, aarch64, rv64 at 1, 2 and 4 vCPUs, three
runs each; `concurrent` 996-2027 and `max_parallel` 2-4 with two or more
vCPUs), 12 of 12 hotplug runs (two per profile at 2 and 4 vCPUs; 286-531
cycles during the probe, no failures), 6 of 6 futex runs, the
`smp_sections=n` arm and one release run per profile at 2 vCPUs. Guest
seconds with and without sections are about equal (x86_64 34.8-37.1 s with,
34.9 s without), so the section overlap brings no measurable speed-up under
TCG. Receipts: ObfuscationEvidence
`receipts/ObfuscationKernel@bf3c63c/feat/smp-bringup/smp-gates/`.

## Host flush stalls retired the disk (fix/smp-stress-eio)

After kernel smp-scaling (module ABI 85) the probe failed with
`worker-0-round-7-line-691-errno-5` on one vCPU (main, legacy ext4) and at
lines 298/302 in rounds 15-28 on the storage-durable branch (journalled and
legacy, one and four vCPUs): an `open(O_CREAT)` or an `fsync` returned EIO.
Every failure fell within one quarter hour of a loaded host (python3 and QEMU
segfaults, crash captures); the same kernel, OS, musl and probe builds pass
on a quieter host, and so do production and acceptance images.

The cause was the Virtio block driver, not the SMP work. A request had 5 s
to complete, measured on the guest monotonic clock, which under TCG is host
time; QEMU completes a request only when its host I/O returns, and a FLUSH
is a host `fdatasync`. A host flush stalling past 5 s timed the request out,
the driver retired the device for good (its static queue may still receive a
late DMA) and the mounted ext4 latched its write failure, so every later
create, write and fsync returned EIO (`DBG` instrumentation, not kept:
`io_status msg=Virtio block completion timed out`, then `Virtio block is not
ready` for every request). Injecting a 6 s stall into every 150th host
`fdatasync` of QEMU (an `LD_PRELOAD` shim) reproduces the failure on main at
the first stall (`worker-0-round-5-line-302-errno-5`, and line 300, the
write, in the control run below).

Requests now wait up to `detail::block_request_deadline_ns` (120 s,
`drivers/virtio/poll.hpp`), which still bounds a device that has stopped;
probe and reset register polls keep 5 s. `scripts/test_virtio_poll.py`
replays a 6 s interrupt-wait stall and a 30 s polling stall that complete
under the request deadline and fail under the former 5 s one, and a device
that never completes failing at the deadline (`host_stall=pass`).

Results (QEMU 10.2.0 TCG, kernel main 65fe7cc debug SDK, this tree at
27cb170, 6 workers x 40 rounds): the strict gate (`--smp-sections on`, the
acceptance image) passes twice at one and twice at four vCPUs on x86_64,
aarch64 and rv64 (12 of 12); the production image passes with the 6 s flush
stalls injected at one and four vCPUs on the three profiles (6 of 6, 6-9
stalls per run), and OS main f0ac25f under the same injection fails at its
first stall (control, one vCPU on x86_64). Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@27cb170/fix/smp-stress-eio/`.
