# GNU libc 2.44 on x86_64

**18 of 19 checks pass, so the gate is still red.** With the debug SDK of
kernel a7174dd1 (module ABI 109) stock glibc 2.44 starts
programs, threads, locales, name lookup and C++ exceptions. The check `low`
fails: a program linked at 0x400000 lies below the user range. See the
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

The gate ran with one processor. All checks but `low` passed. An earlier run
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
  still succeeded after the failure.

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

## Differences from Linux that remain

`T` is `/usr/libexec/glibc-tests` and `L` is `/lib64/ld-linux-x86-64.so.2`. `T/abi` is a freestanding system call
probe. With arguments it passes the first path and all following arguments
to execve, including that path as argv[0], and inherits the environment.
It prints a result only when exec fails.

| Reproducer | Operation | Linux | Guest and impact |
| --- | --- | --- | --- |
| `T/abi T/low probe` | execve of a dynamic ET_EXEC with its first PT_LOAD at 0x400000 | Reaches main at the linked layout | -22 EINVAL. The user range begins at 0x40000000. Ordinary programs that are not position independent do not start. |
| `T/abi` | rseq(334) on a fresh thread, 32-byte aligned 32-byte record with cpu_id=-1, flags=0, signature=0x53053053 | 0 | -38 ENOSYS. Stock glibc disables registration. Programs that require restartable sequences cannot use them. |

The kernel's `docs/design/LOW_USER_ADDRESSES.md` describes what the first
one takes.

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

### Successful kernel controls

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
| `/usr/bin/python3` | does not start, linked at 0x400000 |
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
