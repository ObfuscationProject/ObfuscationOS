# Dynamic musl: ld.so, dlopen, TLS and pthread cancellation in the guest

First increment of WT3.1 `feat/shared-musl-loader`, paired with ObfuscationKernel
`feat/shared-loader-support` (kernel `docs/qualification/LINUX_DYNAMIC_LOADER.md`).
Static musl stays the default userland: the shared loader and the dynamic
programs are staged only with `--shared_musl_build`.

## Gap survey

What musl 1.2.5's dynamic loader (`ldso/dlstart.c`, `ldso/dynlink.c`) needs
from the kernel, against kernel main `ddd5c61` (module ABI 86):

| musl needs | Kernel at ABI 86 | This increment |
| --- | --- | --- |
| `execve` of a `PT_INTERP` image: map main program and interpreter, start at the interpreter | x86_64 only, interpreter pinned to `/lib/ld-musl-x86_64.so.1`; the other nine profiles return "dynamic Linux images require an architecture-qualified loader"; the MIPS o32/n64 and PPC e500v2 ELF admissions refuse `ET_DYN`, `PT_INTERP`, `PT_DYNAMIC` | kernel: `DynamicExec<Profile>` on ten profiles, path read from the image; MIPS/PPC admissions take a dynamic role |
| `AT_BASE`, `AT_PHDR`/`AT_PHENT`/`AT_PHNUM`, `AT_ENTRY`, `AT_PAGESZ`, `AT_RANDOM`, `AT_SECURE` | generic `encode_auxv` on ten profiles (`AT_BASE` only for the x86_64 path) | unchanged; now reached on ten profiles. No `AT_HWCAP` (musl's arm32 build is ARMv7 and reads TLS with `mrc`; no other profile needs it) |
| `open`, `read`, `pread64`, `fstat` of a library (fstat for dedup) | yes; Linux `stat` needs a root with maintained timestamps | the image mounts the root maintained when shared musl is staged (`OK_MAINTAINED_ROOT`) |
| `mmap(MAP_PRIVATE, fd)` of the whole library span, possibly past EOF; `MAP_FIXED` per segment; anonymous tail | eager private file mappings, but `PROT_EXEC` refused with `EINVAL` and complete pages past EOF refused | kernel: `PROT_EXEC`/`PROT_READ\|PROT_EXEC` for Linux processes (W^X kept), past-EOF pages inaccessible |
| `mprotect` RW to R (RELRO); RWX for `DT_TEXTREL` | R, RW, NONE | R+X added; RWX stays refused, so a text-relocated object fails `dlopen` cleanly; the built objects carry no text relocations |
| TLS: `set_thread_area`/`arch_prctl`/arm `set_tls`/thread pointer, static TLS image copy, `__tls_get_addr` for dlopen'd TLS | already used by static musl on ten profiles | exercised dynamically (main TLS, dlopen'd TLS in two threads) |
| Threads: `clone` with `CLONE_VM\|FS\|FILES\|SIGHAND\|THREAD\|SYSVSEM\|SETTLS\|PARENT_SETTID\|CHILD_CLEARTID`, `set_tid_address`, `set_robust_list`, `futex` | present (WT2.1, SMP scaling) | exercised |
| Cancellation: `tkill` of `SIGCANCEL`, `SA_SIGINFO` handler that rewrites the interrupted PC in `ucontext`, `sigreturn` | present per profile (signal frames and restart) | exercised: a thread blocked in `read` is cancelled and its cleanup handler runs |
| Enough VM areas | at most 16 per process | enough for the guest programs; a recorded limit |

OS gaps found and fixed here: no image staged a shared libc or any dynamic
program; the only probe builder and guest harness were x86_64-only; the
shared-build helper admissions (`gcc_pic_runtime`, `ppc_pic_runtime`,
`mips_pic_runtime`, the linker artifact) compared resolved paths with paths
recorded under `build/` before it became a symlink to
`ObfuscationEvidence/archive/`, so they refused their own retained artifacts;
powerpc-eabi GCC calls `__eabi` from `main` and links `-dn -Bstatic` unless
`-mshlib`.

## Build and staging

- `xmake musl-shared-build` (`tools/build_shared_musl.py`, unchanged recipe)
  builds the shared libc and loader. RISC-V, LoongArch and MIPS use the
  retained Linux-capable binutils 2.42 artifacts and PIC libgcc runtimes, PPC
  the secure-PLT PIC runtime, MIPS64 the binary128 supplement (the matrix-v7
  inputs under `ObfuscationEvidence/archive/prototypes/`), with the
  `ObfuscationKernel/toolchains/<triple>` compilers those artifacts admit. The
  MIPS `DT_TEXTREL` and PPC secure-PLT blockers are resolved by those inputs:
  every `libc.so` and every program passes `-z text` and has no W+X load.
- `xmake shared-musl-tests-build` (`tools/build_shared_musl_tests.py`) builds,
  against one admitted shared build, `dyn-hello`, `dyn-dlopen`, `dyn-pthread`,
  `dyn-missing` (its `PT_INTERP` names no file) and `libdlprobe.so`
  (`tests/musl/shared/`). Programs are PIEs with `EI_OSABI` 3 (and
  `EI_ABIVERSION` 1 on MIPS); every ELF is checked for its interpreter, W^X,
  a nonexecutable stack, a `libc.so` dependency and no text relocations.
- `xmake f --shared_musl_build=DIR --shared_musl_manifest_sha256=SHA` stages,
  in the full profile only (refused for rescue, release and the console-login
  tree), `/usr/lib/libc.so`, `/lib/ld-musl-<arch>.so.1 -> ../usr/lib/libc.so`,
  `/usr/libexec/shared-musl-tests/` and `/usr/lib/shared-musl-tests/`, from an
  exact inventory checked against the manifest.

## Guest test

`xmake shared-musl-test` (`scripts/test_shared_musl_guest.py`) boots the full ext4
image and runs from the native console shell, each as its own process:

| Check | What passes |
| --- | --- |
| `dynamic` | `dyn-hello`: ld.so startup, `AT_BASE`/`AT_PHDR`/`AT_ENTRY`, a relocated pointer, main-program TLS, errno, stdio, `dl_iterate_phdr` sees main and libc, malloc |
| `dlopen` | `dyn-dlopen`: refusal of a missing object, `dlopen` of `libdlprobe.so` (executable file mappings), its constructor, `dlsym`, dynamic TLS in the main and a second thread, `dladdr`, `dlclose` |
| `pthread` | `dyn-pthread`: three threads with per-thread TLS and joins; deferred cancellation of a thread blocked in `read` on an empty pipe, its cleanup handler, `PTHREAD_CANCELED` |
| `missing_interpreter` | `dyn-missing`: `execve` fails with `ENOENT` before commit, the shell reports it and continues |
| `native_after` | `hello \| cat` (native okcrt pipeline) still runs |
| `dynamic_again` | `dyn-hello` once more |

## Results

OS `83afbec`, kernel `feat/shared-loader-support` `52fa35d` debug SDKs (module
ABI 86 on the branch), musl 1.2.5, QEMU 10.2.0 from the SysToolchain 0.1.0
packages, debug mode. Each profile: `xmake musl-shared-build`,
`xmake shared-musl-tests-build`, `distro_image` and `rootfs-ext4` with
`--shared_musl_build`, `qemu-distro --fs=ext4 --require-native`, then
`xmake shared-musl-test`. Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@83afbec/feat/shared-musl-loader/` and
`receipts/ObfuscationKernel@52fa35d/feat/shared-loader-support/`.

| Profile | Loader | Compiler | Retained runtime inputs | Checks | Result |
| --- | --- | --- | --- | --- | --- |
| i386 | `/lib/ld-musl-i386.so.1` | SysToolchain 0.1.0 `i386-elf` | - | 6/6 | pass |
| x86_64 | `/lib/ld-musl-x86_64.so.1` | SysToolchain 0.1.0 `x86_64-elf` | - | 6/6 | pass |
| aarch64 | `/lib/ld-musl-aarch64.so.1` | SysToolchain 0.1.0 `aarch64-elf` | - | 6/6 | pass |
| arm32 | `/lib/ld-musl-arm.so.1` | SysToolchain 0.1.0 `arm-none-eabi` | - | 6/6 | pass |
| rv64 | `/lib/ld-musl-riscv64.so.1` | kernel `toolchains/riscv64-elf` | GCC PIC libgcc, binutils 2.42 ld | 6/6 | pass |
| rv32 | `/lib/ld-musl-riscv32.so.1` | kernel `toolchains/riscv32-elf` | GCC PIC libgcc, binutils 2.42 ld | 6/6 | pass |
| loongarch64 | `/lib/ld-musl-loongarch64.so.1` | kernel `toolchains/loongarch64-elf` | GCC PIC libgcc, binutils 2.42 ld | 6/6 | pass |
| mips | `/lib/ld-musl-mips.so.1` | kernel `toolchains/mips-elf` | MIPS PIC libgcc, binutils 2.42 ld and as | 6/6 | pass |
| mips64 | `/lib/ld-musl-mips64.so.1` | kernel `toolchains/mips64-elf` | MIPS PIC libgcc, binary128, binutils 2.42 ld and as | 6/6 | pass |
| ppc | `/lib/ld-musl-powerpc-sf.so.1` | kernel `toolchains/powerpc-eabi` | PPC secure-PLT PIC libgcc | 6/6 | pass |

Ten of ten profiles, 60 of 60 guest checks; `qemu-distro --require-native`
passes on all ten with the shared loader staged. The kernel hosted model admits
all 30 built programs (three per profile) with their `libc.so` as interpreter.
Host tool tests: 1441 run, 35 skipped, one load-sensitive failure
(`test_fat_media_runner`: a synthetic QEMU was killed with SIGKILL instead of
exiting 7 while two guest lanes ran) that passes on rerun. Host crashes on the
way (Python segfaults in `tools/kernel_sdk.py validate`) were rerun once each
and are listed in the receipt.

### Restack onto module ABI 89

The branch was merged with OS main (drivers-as-modules, ABI 87) and
`feat/display-input-drivers` (ABI 88) and requires SDK module ABI 89 from
kernel `feat/shared-loader-support`, which carries display-input's ABI 88 and
bumps to 89. Rerun at OS `0292b8c` and kernel `1423d77` (UAPI 0.17.0), the
shared musl builds and probes rebuilt against the new SDKs: ten of ten
profiles, 60 of 60 guest checks, `qemu-distro --require-native` passing on
all ten. x86_64 and mips first timed out during boot while the host was
loaded and passed on their rerun. The OS CI distro jobs (x86_64, arm32, ppc)
pass. The musl-userland jobs (x86_64, arm32) time out within the CI's 300 s
guest budget before the first sh check on this host; OS main `08d39dd` with
kernel main `92d4885` does the same on the same host at the same time,
and x86_64 passes with a 1500 s budget (54 sh checks, BusyBox testsuite
pass). arm32 does not pass locally with 1500 s either: main runs no sh check
in two attempts; the branch passed all 54 once and then met ext4 `I/O error`
in the BusyBox testsuite, and met it after 21 checks on another run, with
guest timer lateness of 12-14 s. The branch changes no storage, file system
or driver code; the GitHub CI lane is the arbiter for arm32. Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@0292b8c/feat/shared-musl-loader/` and
`receipts/ObfuscationKernel@1423d77/feat/shared-loader-support/`.

## Not done in this increment

- C++ on hosted libstdc++: the SysToolchain 0.1.0 `*-elf` packages ship a
  freestanding libstdc++ (`_GLIBCXX_HOSTED 0`), so libstdc++-v3 is built from
  the pinned GCC 14.2.0 source against this shared sysroot on the stacked
  branch `feat/hosted-libstdcxx` (nine profiles; i386 blocked by its
  compiler's `size_t`).
- Release mode, BusyBox linked dynamically, and a dynamic default `/bin`.
- The kernel has no ASLR, at most 64 VM areas per process (16 before
  `feat/shared-loader-support`), and past-EOF pages
  fault with SIGSEGV rather than SIGBUS; `dlopen`ed objects are not admitted
  by any kernel check (the PPC soft-float attribute proof covers the main
  program only).
- The x86_64-only `scripts/test_dynamic_startup.py` lane stays as it was.
