# GNU libc 2.44 guest qualification

## Cross builds and the release gate

All four producers use the same SHA-256 pin and stock glibc. The Linux
cross packages were unpacked under `CROSS_ROOT` on x86_64, with
`usr/bin`, `usr/lib/x86_64-linux-gnu`, `usr/lib/gcc-cross` and
`usr/TRIPLE-linux-gnu/{include,lib}`. They supplied GCC/G++ 13.3.0,
Linux 6.8 UAPI, binutils, libgcc, libgcc_eh and static libstdc++.
For i386 use i686. The Ubuntu compiler defaults to CET, which glibc
rejects for this ABI. Configure uses `--disable-cet` and CFLAGS includes
`-fcf-protection=none`. For cross builds install QEMU user emulators
on PATH for target localedef. The system emulator comes from the
matching SysToolchain directory.

| Profile | GNU triple | SysToolchain | QEMU suffix | Interpreter |
| --- | --- | --- | --- | --- |
| aarch64 | aarch64-linux-gnu | aarch64-elf | aarch64 | /lib/ld-linux-aarch64.so.1 |
| i386 | i686-linux-gnu | i386-elf | i386 | /lib/ld-linux.so.2 |
| rv64 | riscv64-linux-gnu | riscv64-elf | riscv64 | /lib/ld-linux-riscv64-lp64d.so.1 |
| x86_64 | x86_64-linux-gnu | x86_64-elf | x86_64 | /lib64/ld-linux-x86-64.so.2 |

Set `arch`, `triple` (the SysToolchain column), `qemu_suffix`, `mode`,
`cpus`, `SDK`, `TC` (the directory containing the target bin directory),
`archive` and `CROSS_ROOT`. The example uses Bash and a fresh output
directory. Use `cpus=1` for the three cross profiles. For x86_64 run with
one and two CPUs in release and two in debug. Reuse the runtime and pin
when changing mode or processor count.

```sh
export PYTHONDONTWRITEBYTECODE=1
work="$PWD/.codex-tmp/gnu-$arch"
mkdir -p "$work/tmp"
export TMPDIR="$work/tmp"
cross=()
if [ "$arch" != x86_64 ]; then cross=(--cross-root "$CROSS_ROOT"); fi
nice -n 10 python3 -B tools/build_glibc.py --arch "$arch" --jobs 2 "${cross[@]}" \
    --archive "$archive" --out "$work/runtime"
pin=$(sha256sum "$work/runtime/manifest.json" | cut -d' ' -f1)
python3 -B tools/kernel_sdk.py validate --sdk "$SDK" --arch "$arch" --mode "$mode" \
    --compiler "$TC/bin/$triple-g++" --require-fat-filesystem
nice -n 10 xmake f -P . -c -y -a "$arch" -m "$mode" --systoolchain_dir="$TC" \
    --kernel_sdk="$SDK" --native_console_login=n
nice -n 10 xmake build -P . -j2 glibc-guest-image
nice -n 10 xmake build -P . -j2 rootfs-ext4
nice -n 10 xmake glibc-test --build="$work/runtime" --manifest-sha256="$pin" \
    --qemu="$TC/bin/qemu-system-$qemu_suffix" --smp="$cpus" --out="$work/$mode-$cpus"
```

The new build manifest has schema 2 and status `staged`. The gate verifies
its identity, inventory and probes, then runs on a private journalled root.
All 19 checks must pass, including C++ exceptions. If shared musl is staged,
its additional check must pass too. Only then does the gate write
`packages/glibc-2.44.oap` under the **result** directory and add the
producer record to `result.json`. A schema 1 x86_64 build already contains
an OAP. The runner still validates and extracts that OAP for regression
runs. The port's profiles list does not advertise failed candidates.

## QEMU results

### Module ABI 111

The cross builds used the pinned schema 2 glibc 2.44 runtimes and probes
with new distribution images linked to matching Kernel SDKs. The public
UAPI is 0.25.0. Each run used one QEMU CPU and a private journalled root.
All 19 commands in the table below passed on aarch64, i386 and rv64 in
debug, including the dynamic ET_EXEC at 0x400000. Each successful run
produced a local OAP. On the first rv64 debug run, a kernel child-wait
trace interrupted the line printed by `hello | cat`. The command exited
zero but the exact-line check failed. An unchanged repeat passed.
All 19 also passed in release on the three architectures, each on the
first run, with the kernel rebased onto its main branch.

A separate i386 check relinked the dynamic probe with
`-Wl,-Ttext-segment=0x08048000`, verified the first PT_LOAD with
`readelf -Wl` and ran `T/abi T/classic probe` on a fresh guest root.
The loader ran the program and it printed `GLIBC_PASS dynamic` and
exited zero. This extra check leaves the pinned 19 probes unchanged.

The i386 release desktop passed `scripts/test_desktop_shell.py` on the same
kernel with virtio-gpu and ramfb: first account, login, terminal, Settings,
Files, lock, logout and shutdown.

### Module ABI 110 baseline and candidate patches

The first three profiles ran release with one CPU. The first result in
each pair uses the supplied release SDK. The second uses an SDK exported
from a private copy of ObfuscationKernel at
`94845cb9fa5e9b77270eb13482b5bc880c30b706` with the candidate fixes
below. The supplied SDKs predate that revision. Unmodified main at that
revision was not tested separately. All SDKs reported module ABI 110.
The candidate tests used four local kernel patches. To reproduce those runs,
apply them to a private kernel copy, export the SDK there, then repeat the
OS image and gate steps above with that SDK.

```sh
nice -n 10 xmake f -P . -c -y -m release -a "$arch" --systoolchain_dir="$TC"
nice -n 10 xmake build -P . -j2 kernel-sdk
```

The x86_64 column covers **each** of release with one CPU, release with
two and debug with two, on the supplied SDKs. Both SMP boots reported two
online processors, SIPI startup, passing IPIs and synchronised TSCs.
These runs reused the original schema 1 runtime and probes with manifest
SHA-256 `eae4775918b8201fabff93bcc89f37167c6296789d098967b206bdc7a642be13`.

`T` means `/usr/libexec/glibc-tests` and `L` is the interpreter in the
profile table. The runner appends ` && echo EXIT_ZERO` to each command
and checks for that line as well as the expected program output.

| Check | Guest command | aarch64 | i386 | rv64 | x86_64 |
| --- | --- | --- | --- | --- | --- |
| `abi_survey` | `T/abi` | pass / pass | pass / pass | pass / pass | pass |
| `static` | `T/static probe` | pass / pass | FAIL / pass | pass / pass | pass |
| `dynamic` | `T/dynamic probe` | pass / pass | FAIL / pass | pass / pass | pass |
| `dlopen` | `T/features dlopen` | pass / pass | FAIL / pass | pass / pass | pass |
| `tls` | `T/features tls` | pass / pass | FAIL / pass | pass / pass | pass |
| `threads` | `T/features threads` | pass / pass | FAIL / pass | pass / pass | pass |
| `clocks` | `T/features clocks` | pass / pass | FAIL / pass | pass / pass | pass |
| `locale` | `T/features locale` | pass / pass | FAIL / pass | pass / pass | pass |
| `iconv` | `T/features iconv` | pass / pass | FAIL / pass | pass / pass | pass |
| `files` | `T/resolve files` | pass / pass | FAIL / pass | pass / pass | pass |
| `dns` | `T/resolve dns` | pass / pass | FAIL / pass | pass / pass | pass |
| `signals` | `T/features signals` | FAIL / pass | FAIL / pass | pass / pass | pass |
| `terminal` | `T/features terminal` | pass / pass | FAIL / pass | pass / pass | pass |
| `exceptions` | `T/exceptions` | pass / pass | FAIL / pass | pass / pass | pass |
| `sysv` | `T/abi T/sysv probe` | pass / pass | FAIL / pass | pass / pass | pass |
| `low` | `T/abi T/low probe` | FAIL / FAIL | FAIL / FAIL | FAIL / pass | pass |
| `loader_cli` | `T/abi L --verify T/sysv` | pass / pass | pass / pass | pass / pass | pass |
| `native_after` | `hello \| cat` | pass / pass | pass / pass | pass / pass | pass |
| `dynamic_again` | `T/dynamic probe` | pass / pass | FAIL / pass | pass / pass | pass |
| **Passed** | **out of 19** | **17 / 18** | **3 / 18** | **18 / 19** | **19 each** |

Only rv64 yielded a new OAP. It requires the low-address kernel change.
Two guest runs, including one through xmake, packaged the same staged
runtime byte for byte. SHA-256 is
`6bfe2085e1dda919158b2e9cd3036fa0e184f1b67a3a0859a092c8dba4ef34af`
for 2,759,624 bytes, with 11 ELF objects, 12 locale files and five
notices. This compares two packaging runs from one build. The aarch64
and i386 candidates remain unpackaged. All three had usable libgcc and
libstdc++ archives. No glibc source change, preload or syscall shim was
used. The cross runs did not exercise shared musl coexistence, product
activation, a desktop session, multiple processors or physical hardware.

### Kernel gaps and controls

* **Fixed executable.** `execve("T/low", {"T/low", "probe", NULL}, envp)`
  (221 on aarch64 and rv64, 11 on i386) returned `-22 EINVAL` on all
  three supplied SDKs. Linux replaces the process image and does not
  return on success. The same ET_EXEC at 0x400000 ran successfully in
  all three Linux QEMU user-mode controls. The normal static and survey
  executables use 0x10400000 on aarch64 and 0x40400000 elsewhere.
  The candidate `rv64-low-exec.patch` adds the second private Sv39 middle
  table, tracks both sets of leaves and allows fixed loads from 64 KiB,
  retaining the automatic layout base. The M-mode kernel accesses physical
  memory untranslated. On those kernels the aarch64 user window started
  at 0x10000000 above low virt MMIO in TTBR0. On i386 the first GiB held
  supervisor identity mappings. The kernel's `docs/design/LOW_USER_ADDRESSES.md`
  describes the changes to both mappings for ABI 111.
* **i386 startup.** The supplied kernel advertised `AT_SYSINFO_EHDR` (33)
  without a callable `AT_SYSINFO` (32). QEMU interrupt tracing showed
  faults at EIP 0 before the trap for static `set_tid_address(0x404ac5a0)`
  (258, Linux returns the thread ID) and dynamic
  `ugetrlimit(RLIMIT_STACK=3, 0x7feffab8)` (191, Linux returns 0 and
  writes the limits). This prevented 15 checks from completing. The
  syscall entry part of `i386-sysinfo.patch` supplies the vDSO `int 0x80`
  entry and records it in auxv. With that part alone on the newer SDK,
  16 checks passed and DNS, signals and low failed.
* **Signals.** After installing a 65536-byte alternate stack,
  `rt_sigaction(10, {handler=handle, flags=SA_ONSTACK, mask=empty}, NULL, 8)`
  (134 on aarch64, 174 on i386) should return 0 on Linux. With no
  SA_RESTORER, the guest reported errno 95 (EOPNOTSUPP) on aarch64 and
  after restoring i386 syscall entry. `aarch64-sigreturn.patch` supplies
  a mapped RX rt_sigreturn trampoline. The full `i386-sysinfo.patch`
  supplies both signal return entries in the vDSO. Both guests then ran
  the handler on the alternate stack and returned successfully.
* **i386 DNS.** Tracing after the startup fix showed `socketcall` (102),
  selector 9 (SYS_SEND). The expected four words from glibc's resolver
  and the test question are `[3, query, 32, MSG_NOSIGNAL=0x4000]` for
  the IN A query for `glibc-dns.test.` on connected UDP to 127.0.0.1:53.
  The trace identified the selector, without capturing the pointed-to
  words. Linux returns 32 on successful send. The guest decoder rejected
  the selector as unsupported, the peer timed out (wait status 512) and
  getaddrinfo returned EAI_AGAIN (-3). `i386-udp.patch` decodes the four
  words for connected send and recv (9 and 10) and supplies null address
  arguments. The guest then resolved 192.0.2.42.
* **Registration.** `rseq(&record, 32, 0, signature)` with 32-byte
  alignment and cpu_id=-1 returned `-38 ENOSYS` on all supplied SDKs.
  Linux with rseq enabled returns 0 on fresh registration. The syscall
  number and signature are 293 and 0xd428bc00 on aarch64, 386 and
  0x53053053 on i386, 293 and 0xf1401073 on rv64, 334 and 0x53053053
  on x86_64. The survey records this optional result. The newer kernel
  already implements registration and all three new SDKs returned 0.

## Original x86_64 debug qualification

**All 19 checks pass.** With the debug SDK of the kernel with module
ABI 110 stock glibc 2.44 starts programs, threads, locales, name lookup
and C++ exceptions. The check `low` is a program linked at 0x400000. It
needs that kernel, whose x86_64 user range starts at 64 KiB. See the
[design](../design/GLIBC.md) for package scope and the ten-profile plan.
No kernel change, glibc patch, preload, tunable or syscall shim is involved.

### Reproduce on x86_64

Use a fresh output directory per invocation. Start from an x86_64 Linux
build host with GCC/G++ 13, binutils, exported Linux headers, GNU make,
gawk, bison, Python 3, xmake and e2fsprogs. The local producer used Ubuntu
GCC/G++ 13.3.0-6ubuntu2~24.04.2, binutils 2.42-4ubuntu2.12 and
linux-libc-dev 6.8.0-155.155. Configure reported missing msgfmt. Upstream
install logged 40 missing translated .mo catalogues and returned success.
The runtime allowlist excludes translations. The generated C.UTF-8 data
is separate and passed in the guest. Set `TC` to SysToolchain 0.1.0's x86_64-elf
directory, `SDK` to the matching debug SDK and `archive` to the verified
release tarball. The owner verified its signature. The recipe checks
SHA-256 `37f600f2bef3c5e8300147059568b2a2e40a7ad6ccc65ce942556d49429cc667`.

```sh
export PYTHONDONTWRITEBYTECODE=1
work="$PWD/.codex-tmp/gnu"
mkdir -p "$work/tmp"
export TMPDIR="$work/tmp"
xmake glibc-build --arch=x86_64 --jobs=2 --archive="$archive" --out="$work/runtime"
pin=$(sha256sum "$work/runtime/manifest.json" | cut -d' ' -f1)
python3 -B tests/tools/test_glibc.py
python3 -B tools/kernel_sdk.py validate --sdk "$SDK" --arch x86_64 --mode debug \
    --compiler "$TC/bin/x86_64-elf-g++" --require-fat-filesystem
xmake f -c -a x86_64 -m debug --systoolchain_dir="$TC" --kernel_sdk="$SDK" \
    --native_console_login=n
xmake build -j1 glibc-guest-image
xmake build -j1 rootfs-ext4
xmake glibc-test --build="$work/runtime" --manifest-sha256="$pin" \
    --qemu="$TC/bin/qemu-system-x86_64" --out="$work/guest"
```

The builder can also run directly with
`python3 -B tools/build_glibc.py --arch x86_64 --jobs 2 --archive "$archive" --out "$work/runtime"`.
Use the manifest hash from a trusted build. For the original schema 1 build the runner checks
the OAP producer hash,
package and probe identities and individual program hashes.
For a separate staged root use

```sh
b=build/x86_64/debug
python3 -B scripts/test_glibc_guest.py --arch x86_64 --qemu "$TC/bin/qemu-system-x86_64" \
    --kernel "$b/fixtures/glibc/kernel.bin" --root "$b/rootfs" \
    --build "$work/runtime" --manifest-sha256 "$pin" --out "$work/another-run"
```

When the full root includes the [shared musl probes](SHARED_MUSL_LOADER.md)
via `--shared_musl_build` and `--shared_musl_manifest_sha256`, the runner also
executes musl's dyn-hello after glibc. The local image configuration retained
the reference tree's admitted static musl network services. The gate needs
no network service or external network. Use a maintenance shell with
console login and startup acceptance disabled.

To reproduce the two-loader check, build musl first and add both options
to the maintenance `xmake f` invocation above, then rebuild the staged root.

```sh
python3 -B tools/build_shared_musl.py --arch x86_64 --mode debug --jobs 1 \
    --archive "$musl_archive" --toolchain "$TC" --out "$work/musl"
python3 -B tools/build_shared_musl_tests.py --arch x86_64 --mode debug \
    --toolchain "$TC" --shared-build "$work/musl" --out "$work/musl-tests" \
    --shared-manifest-sha256 "$(sha256sum "$work/musl/manifest.json" | cut -d' ' -f1)"
musl_pin=$(sha256sum "$work/musl-tests/manifest.json" | cut -d' ' -f1)
xmake f -c -a x86_64 -m debug --systoolchain_dir="$TC" --kernel_sdk="$SDK" \
    --native_console_login=n --shared_musl_build="$work/musl-tests" \
    --shared_musl_manifest_sha256="$musl_pin"
```

The special image links the validated SDK with the OS's maintained root
timestamps. The original run copied the staged root, extracted the actual OAP,
created the interpreter link and supplied isolated NSS files and probes.
It builds and checks a disposable journalled ext4 image. QEMU 10.2.0 uses
`-accel tcg -nic none`, one CPU, 512 MiB and virtio block and RNG. The
runner requires a durable writable mount and completed boot. It checks
program output and a separate shell success line, continues after failed
commands and exits nonzero on any failure. Inspect `serial.log` and
`result.json` in the result directory. Keep receipts outside the source tree.

### Original execution evidence

Two independent build directories on the same producer yielded byte-identical
OAPs and probe files. The first used a manual configure, build and parallel
install with the same packaging code. That install reported races on temporary
dependency files. The scripted clean build installed serially without those
errors. `cmp` and `sha256sum` agreed for the complete 4,961,799-byte OAP
(`d7c0ebd190edab85de1dd3feca00261590d94fe732daa5933998a2205be909b5`).
The hosted OAP parser accepted the 29 regular files. The package contains
12 ELF files, 12 locale files and five notices. Different compiler or
distribution versions have not been compared.

The gate ran with one processor. An earlier run
with shared musl 1.2.5 staged beside it had musl's dyn-hello report
interpreter, auxv, relocation, TLS, errno and stdio success between two GNU
libc executions. The ABI survey requires completion, working basic futex,
resource, randomness, signal, statx, robust-list, executable link and
clone/wait controls. The result also records the unsupported individual
operations below. The other successes were

* Static ET_EXEC at 0x40400000 and dynamic PIE, both reporting 2.44. They
  check arguments, auxv, relocations, TLS, malloc, formatted stdout,
  buffered file input from /etc/hosts, monotonic time and getrandom.
* dlopen by name via `$ORIGIN` RUNPATH, a constructor, dlsym, plugin TLS
  and dlclose. Pthread workers independently changed TLS and errno, and a
  blocking `pthread_join` waits for them. CPU clocks and `tcgetattr` work.
* C and C.UTF-8, a multibyte character, UTF-8 to WCHAR_T iconv, SIGUSR1 on
  an alternate stack and return, and a C++ throw with destructor and catch.
  The C++ test uses static GCC 13 libstdc++ and unwinding support with
  dynamic glibc. It exercises no shared C++ runtime.
* getaddrinfo with AF_INET and SOCK_STREAM found glibc-files.test at
  192.0.2.41 via files. For glibc-dns.test. a child bound 127.0.0.1:53,
  checked the IN A question, returned 192.0.2.42 and exited successfully.
  The DNS name was absent from hosts.
* A System V PIE straight from the linker, and the loader started by itself.
* The native `hello | cat` pipeline and a second dynamic glibc start
  still succeeded after a program that failed on the earlier kernel.

The existing `scripts/test_shared_musl_guest.py` passed all six checks
on a second copy containing both loaders, including the musl pthread join
and cancellation case. The ordinary `distro_image` with its own
`--native_init_acceptance=y` ext4 root passed
`scripts/qemu_distro.py --fs ext4 --require-native`. Its maintenance root
booted to oksh but does not emit the startup acceptance markers. The
ordinary disk had no GNU interpreter link, glibc store or probes.

The generated main programs carry EI_OSABI 3 like the shared musl probes.
The linker-produced PIE is also saved unchanged as `sysv`. Verify with
`cmp -l tests/sysv tests/dynamic` in the runtime build directory. Only byte
8 differs, from 0 to 3.

### Differences from Linux on the original debug SDK

`T` is `/usr/libexec/glibc-tests` and `L` is `/lib64/ld-linux-x86-64.so.2`.
`T/abi` is a freestanding system call
probe. With arguments it passes the first path and all following arguments
to execve, including that path as argv[0], and inherits the environment.
It prints a result only when exec fails.

| Reproducer | Operation | Linux | Guest and impact |
| --- | --- | --- | --- |
| `T/abi` | rseq(334) on a fresh thread, 32-byte aligned 32-byte record with cpu_id=-1, flags=0, signature=0x53053053 | 0 | -38 ENOSYS. Stock glibc disables registration. Programs that require restartable sequences cannot use them. |

The kernel's `docs/design/LOW_USER_ADDRESSES.md` describes the user ranges.
On the other profiles that begin at 1 GiB, a program linked below it cannot start.

The Linux exec controls use the host's standard interpreter at L. The two
main programs print the host libc version and then reject it because they
require 2.44. This distinguishes a successful exec from a passed 2.44 test.
The standalone `--verify` control also succeeds with the freshly built
loader on Linux.

Directly invoking ld.so on `tests/dynamic` supplies AT_BASE=0 on Linux.
The startup test deliberately rejects that. A separate Linux control
relinked the same dynamic.o with PT_INTERP set to the absolute path of
the built loader and LD_LIBRARY_PATH scoped to the package's lib directory.
It reported a nonzero interpreter base and passed. Guest executables always
use the standard interpreter path.

For Linux controls run the following from the runtime output. Use a
terminal for the last check. The raw exec controls print the host version
and return 1 on a 2.39 host. The other tests below expect success.

```sh
tests/abi
tests/abi "$PWD/tests/sysv" probe
tests/abi "$PWD/tests/low" probe
tests/abi /lib64/ld-linux-x86-64.so.2 --verify "$PWD/tests/sysv"
tests/static probe
export LOCPATH="$PWD/package/lib/locale"
loader="$PWD/package/lib/ld-linux-x86-64.so.2"
"$loader" --verify "$PWD/tests/sysv"
"$loader" --inhibit-cache --library-path "$PWD/package/lib" tests/exceptions
for test in dlopen tls threads clocks locale iconv signals terminal
do
    "$loader" --inhibit-cache --library-path "$PWD/package/lib" tests/features "$test"
done
```

### Original successful kernel controls

* This boot advertised a vDSO. A boot without one was not exercised.
  Both 8-byte getrandom calls (flags 0 and 1) returned 8.
  The loader's 16-byte nonblocking request returned 16.
* set_robust_list(&head,24) with an empty list, prlimit64(0,3,NULL,&old)
  with soft stack limit 8388608, statx(-100,"/",0,0x7ff,&st) and
  sigaltstack(NULL,&old) returned 0. Registration does not prove owner death
  handling. The signal test installed a 65536-byte stack, used SA_ONSTACK,
  verified a local address in the handler and disabled the stack on return.
* clone3(&args,88) with exit_signal=17 and other fields zero returned a PID
  to the parent and zero to the child. wait4(pid,NULL,0,NULL) returned that
  PID. The pthread test used glibc 2.44's 88-byte clone3 request with
  flags 0x3d0f00, pidfd and parent_tid pointing at pd->tid, child_tid at
  pd->joinstate, stack and size, TLS pointer and zero exit signal.
* readlink("/proc/self/exe",buf,256) returned 28 bytes for T/abi.
  openat(-100,path,0x80000,0) returned fd 3, closed each time, for
  /proc/self/{auxv,maps,status,fd,task}, /proc/cpuinfo and
  /sys/devices/system/cpu/online. These are existence checks. Contents and
  descriptor magic-link semantics need deeper tests. Missing optional
  ld.so cache, preload and nscd endpoints are ordinary filesystem misses.

## Local distribution observations

Two temporary disks were used outside the package and normal image paths.
The first used Ubuntu's loader and libc6 2.39-0ubuntu8.14 with each
program's resolved shared libraries in their usual paths. Files were
compared byte-for-byte after insertion with debugfs and the disk checked
with `e2fsck -fn`.

| Command with unchanged Ubuntu binary | Result |
| --- | --- |
| `/usr/bin/ls /etc` | lists the directory, exit 0 |
| `/usr/bin/bash --noprofile --norc -c 'echo BashOK'` | prints BashOK, exit 0 |
| `/lib64/ld-linux-x86-64.so.2 /usr/bin/ls /etc` | lists the directory, exit 0 |
| `/usr/bin/python3`, linked at 0x400000 | Python 3.12.3 runs a program with `json` and `os`, exit 0 (module ABI 110) |
| `/usr/bin/x86_64-linux-gnu-dwp --version` | GNU dwp 2.42, exit 0 |
| `/usr/bin/x86_64-linux-gnu-ld.gold --version` | GNU gold 1.16 (binutils 2.42), exit 0 |
| `/usr/bin/rsync --version` | rsync 3.2.8 protocol 31, exit 0 |

The last three are GNU-tagged PIEs. They also returned 0
on a second disk using the packaged 2.44 loader and libc with only the
non-glibc dependencies in /opt/vendor. A local exec helper set
`LD_LIBRARY_PATH=/opt/vendor` and `PATH=/bin`. No Ubuntu binary, library,
Python file or local helper is an input to the builder or gate. Version
output proves startup only. No linking or interactive shell workload was
qualified.
