# GNU libc 2.44 on x86_64

**Partial execution, gate red.** The debug SDK with module ABI 109 can
start glibc 2.44 as the interpreter of a Linux-tagged PIE. Six checks fail,
including ordinary System V ELF exec and a blocking pthread join. See the
[design](../design/GLIBC.md) for package scope and the ten-profile plan.
No kernel change, glibc patch, preload, tunable or syscall shim is involved.

## Reproduce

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
xmake glibc-build --arch=x86_64 --jobs=3 --archive="$archive" --out="$work/runtime"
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
`python3 -B tools/build_glibc.py --arch x86_64 --jobs 3 --archive "$archive" --out "$work/runtime"`.
Use the manifest hash from a trusted build. The runner checks the OAP
producer hash, package and probe identities and individual program hashes.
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
timestamps. The runner copies the staged root, extracts the actual OAP,
creates the interpreter link and supplies isolated NSS files and probes.
It builds and checks a disposable journalled ext4 image. QEMU 10.2.0 uses
`-accel tcg -nic none`, one CPU, 512 MiB and virtio block and RNG. The
runner requires a durable writable mount and completed boot. It checks
program output and a separate shell success line, continues after failed
commands and exits nonzero on any failure. Inspect `serial.log` and
`result.json` in the result directory. Keep receipts outside the source tree.

## Execution evidence

Two independent build directories on the same producer yielded byte-identical
OAPs and probe files. The first used a manual configure, build and parallel
install with the same packaging code. That install reported races on temporary
dependency files. The scripted clean build installed serially without those
errors. `cmp` and `sha256sum` agreed for the complete 4,961,799-byte OAP
(`d7c0ebd190edab85de1dd3feca00261590d94fe732daa5933998a2205be909b5`).
The hosted OAP parser accepted the 29 regular files. The package contains
12 ELF files, 12 locale files and five notices. Different compiler or
distribution versions have not been compared.

The plain root run passed 13 of 19 checks. With shared musl 1.2.5 staged,
14 of 20 passed. Its dyn-hello reported interpreter, auxv, relocation, TLS,
errno and stdio success with three loaded objects between the two GNU libc
executions. The ABI survey requires completion, working basic futex,
resource, randomness, signal, statx, robust-list, executable link and
clone/wait controls. The result also records the unsupported individual
operations below. The other successes were

* Static ET_EXEC at 0x40400000 and dynamic PIE, both reporting 2.44. They
  check arguments, auxv, relocations, TLS, malloc, formatted stdout,
  buffered file input from /etc/hosts, monotonic time and getrandom.
  AT_BASE was absent for static and 0x60000000 for dynamic.
* dlopen by name via `$ORIGIN` RUNPATH, a constructor, dlsym, plugin TLS
  and dlclose. Two pthread workers independently changed TLS and errno,
  yielded and reported back through atomics. This exercise intentionally
  ends the process without joining. The separate blocking join fails.
* C and C.UTF-8, a multibyte character, UTF-8 to WCHAR_T iconv, SIGUSR1 on
  an alternate stack and return, and a C++ throw with destructor and catch.
  The C++ test uses static GCC 13 libstdc++ and unwinding support with
  dynamic glibc. It exercises no shared C++ runtime.
* getaddrinfo with AF_INET and SOCK_STREAM found glibc-files.test at
  192.0.2.41 via files. For glibc-dns.test. a child bound 127.0.0.1:53,
  checked the IN A question, returned 192.0.2.42 and exited successfully.
  The DNS name was absent from hosts.
* The native `hello | cat` pipeline and a second dynamic glibc start
  still succeeded after the failures.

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
8 differs, from 0 to 3. The low fixed-address and standalone interpreter
controls remain in the gate. No Ubuntu executable was marked or relinked.

## Kernel gaps in order of impact

These are the differences observed for these inputs. Numbers below are raw
x86_64 returns. For guest reproducers expand `T` to
`/usr/libexec/glibc-tests` and `L` to `/lib64/ld-linux-x86-64.so.2` before
typing the commands at oksh. `T/abi` is a freestanding syscall probe.
With arguments it passes the first path and all following arguments to
execve, including that path as argv[0], and inherits the shell environment.
It prints a result only when exec fails. Linux comparisons used
6.18.58.1-microsoft-standard-WSL2.

| Priority and reproducer | Exact operation | Linux | SDK 109 guest and impact |
| --- | --- | --- | --- |
| 1. `T/abi T/sysv probe` | execve(59) with path T/sysv, argv=[T/sysv,"probe",NULL], envp inherited. ELF64 PIE, PT_INTERP=L, EI_OSABI=0 | Replaces the image and reaches main | -38 ENOSYS before main. Its byte-7 GNU/Linux twin runs. This blocks common distribution programs. Preserve native image selection when admitting System V Linux binaries. |
| 2. `T/abi T/low probe` | execve(59) with path T/low, argv=[T/low,"probe",NULL], same envp. EI_OSABI=3, dynamic ET_EXEC with first PT_LOAD at 0x400000 | Reaches main at the linked layout | -22 EINVAL. The linked address is below the guest's 0x40000000 user base. A normal non-PIE needs low fixed mappings. |
| 3. `T/abi L --verify T/sysv` | execve(59) with path L, argv=[L,"--verify",T/sysv,NULL], same envp. GNU ET_DYN with no PT_INTERP | Loader runs and exits 0 | -38 ENOSYS. The same loader works as an interpreter. Standalone verification and direct loader launch are unavailable. |
| 4. `T/features threads` | futex(202) on &pd->joinstate, op=0x109 (WAIT_BITSET with CLOCK_REALTIME), expected=2, timeout=NULL, uaddr2=NULL, mask=0xffffffff | Waits for clear-child-tid and returns 0, or -11 EAGAIN on a value race. pthread_join succeeds | -38 ENOSYS. glibc terminates the program with “The futex facility returned an unexpected error code.” This blocks a waiting join even though clone3 and TLS work. |
| 5. `T/features clocks` | __vdso_clock_gettime@LINUX_2.6(id,&ts) and syscall 228 with identical arguments, id=2 (process CPU) and 3 (thread CPU) | Both paths return 0 for both IDs | vDSO -38, syscall 0. glibc returns -1 with errno 38. IDs 0 and 1 succeed on all paths. |
| 6. `T/features terminal` | ioctl(16) on fd 1 attached to a terminal, request TCGETS2=0x802c542a, writable 44-byte termios2 buffer | 0 on a Linux PTY. tcgetattr returns 0 and isatty returns 1 | -25 ENOTTY on the guest console. tcgetattr fails with errno 25 and isatty returns 0. Legacy TCGETS=0x5401 succeeds on both. Terminal detection and stdio buffering are affected. |
| 7. `T/abi` | mmap(NULL,0x801000,3,0x20022,-1,0), then madvise(28) on its first page, length=4096, advice=102 (MADV_GUARD_INSTALL) | 0 on this Linux release | -22 EINVAL. Stock glibc falls back to mprotect for stack guards. A successful pthread_create may leave errno changed. |
| 8. `T/abi` | rseq(334) on a fresh thread, 32-byte aligned 32-byte record with cpu_id=-1, flags=0, signature=0x53053053 | 0 | -38 ENOSYS. Stock glibc disables registration. Programs requiring restartable sequences cannot use them. |
| 9. `T/abi` | Static exec initial stack, enumerate type/value pairs after envp until AT_NULL | Includes AT_BASE=0, FLAGS=0, PLATFORM, HWCAP, HWCAP2, CLKTCK, MINSIGSTKSZ, RSEQ_FEATURE_SIZE and RSEQ_ALIGN | All nine keys absent. No startup failure in this run. CPU metadata, signal sizing and rseq discovery are incomplete. |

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

The join trace used QEMU CPU logging at the kernel syscall entry and the
user return PC. For this link, `-d cpu -dfilter 0x7532ab+1,0x41092832+1`
showed RAX=202, RDI=0x419e9ce8, RSI=0x109, RDX=2, R10=R8=0,
R9=0xffffffff. Matching RCX and RSP=0x7feffc48 on return gave
RAX=0xffffffffffffffda. Match the stack too because another thread uses the
same syscall stub. Resolve `ok_x86_syscall_entry` in the fixture kernel ELF
with nm and collect the return PC from RCX again if the image changes.

### Additional futex controls

Run `T/abi` with no arguments. For the following calls `u` is an aligned
32-bit word initially zero, `futex(&u,op,val,timeout,NULL,mask)` is syscall
202, and the absolute expired timespec is {0,0}.

| op | val | timeout | mask | Linux | Guest |
| --- | --- | --- | --- | --- | --- |
| 9, 137, 265, 393 (WAIT_BITSET, shared/private, monotonic/realtime) | 2 | NULL | 0xffffffff | -11 EAGAIN | -38 ENOSYS |
| 265 (WAIT_BITSET with CLOCK_REALTIME) | 0 | expired | 0xffffffff | -110 ETIMEDOUT | -38 ENOSYS |
| 10, 138 (WAKE_BITSET, shared/private) | 1 | NULL | 0xffffffff | 0 | -38 ENOSYS |
| 128 (WAIT_PRIVATE) | 1 | NULL | 0 | -11 EAGAIN | -11 EAGAIN |
| 129 (WAKE_PRIVATE) | 1 | NULL | 0 | 0 | 0 |

### Successful kernel controls

* `T/abi` reported auxv types 3, 4, 5, 6, 9, 11, 12, 13, 14, 23, 31, 25
  and 33. This boot advertised a vDSO at 0x7fffd000. It did not exercise a
  boot with no vDSO. Both 8-byte getrandom calls (flags 0 and 1) returned 8.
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
  The trace shows successful child and parent returns.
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
with `e2fsck -fn`. Python had only startup modules and encodings staged.
The failures below occurred at exec before any Python import.

| Command with unchanged Ubuntu binary | Result |
| --- | --- |
| `/usr/bin/ls /etc` | execve -38, System V PIE |
| `/usr/bin/bash --noprofile --norc -c 'echo BashOK'` | execve -38, System V PIE |
| `/usr/bin/python3 -c 'print(42)'` | execve -38, System V ET_EXEC, also linked at 0x400000 |
| `/lib64/ld-linux-x86-64.so.2 /usr/bin/ls /etc` | execve -38 on the standalone Ubuntu loader |
| `/usr/bin/x86_64-linux-gnu-dwp --version` | GNU dwp 2.42, exit 0 |
| `/usr/bin/x86_64-linux-gnu-ld.gold --version` | GNU gold 1.16 (binutils 2.42), exit 0 |
| `/usr/bin/rsync --version` | rsync 3.2.8 protocol 31, exit 0 |

The three successful programs are GNU-tagged PIEs. They also returned 0
on a second disk using the packaged 2.44 loader and libc with only the
non-glibc dependencies in /opt/vendor. A local exec helper set
`LD_LIBRARY_PATH=/opt/vendor` and `PATH=/bin`. No Ubuntu binary, library,
Python file or local helper is an input to the builder or gate. Version
output proves startup only. No linking, synchronisation or interactive shell
workload was qualified.
