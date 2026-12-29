# Hosted libstdc++ over dynamic musl

Slice of WT3.1, stacked on `feat/shared-musl-loader` as `feat/hosted-libstdcxx`
(OS), with kernel `feat/shared-loader-support` (module ABI 89). It closes the
"hosted libstdc++ for applications" part of WT3.1 where the toolchains allow
it; [SHARED_MUSL_LOADER](SHARED_MUSL_LOADER.md) holds the loader itself.

## Source and build

- `ports/libstdcxx/port.json` pins the GCC 14.2.0 archive by SHA-256 (the
  same archive and hash as SysToolchain's GCC pin, the compilers' own
  version). `tools/ports.py fetch --name libstdcxx` admits it; the descriptor
  raises the download budget to 128 MiB (`download_limit_bytes`, bounded at
  256 MiB) because the archive is about 90 MiB.
- `xmake libstdcxx-build` (`tools/build_libstdcxx.py`) extracts only what
  libstdc++-v3 needs (libstdc++-v3, the libgcc thread and unwinder sources,
  libiberty, the GCC headers and config files) and configures libstdc++-v3 for
  `<arch>-linux-musl` against one admitted shared musl build, with the
  freestanding `*-elf` compiler that built that musl. A generated compiler
  adapter gives configure what a Linux musl GCC would give it: musl's headers
  (never the compiler's freestanding C++ headers), `-D_GNU_SOURCE` for C++ as
  Linux g++ defines it, the POSIX thread model (`gthr-posix.h`, so
  `std::thread`, `std::mutex`, futures and `call_once` exist) and static musl
  links for configure's link probes. The result is a static `libstdc++.a`
  with `libsupc++.a` and the headers; the manifest records every staged file,
  the configure host, the flags and the exact archives an application links
  after `libstdc++.a`.
- Exceptions use the compilers' libgcc unwinder. It finds frames only through
  `__register_frame_info`, and static constructors may be in `.ctors`, which
  musl's loader does not run; `tests/musl/shared/cxx_crt.c` provides the begin
  and end objects that register the program's `.eh_frame`, run `.ctors` and
  define `__dso_handle` (the compilers' own crtbegin.o does not link with the
  Linux linker on MIPS).
- MIPS and MIPS64: the compilers' libgcc is not `-mabicalls` code and the
  Linux linker refuses it, so the recipe builds the unwinder
  (`unwind-dw2.c`, `unwind-dw2-fde.c`) from the same GCC source with the
  generated GCC headers that the shared build retains from its PIC libgcc
  inputs.
- The compilers' libgcc is not position independent, so a C++ program is a
  dynamic ET_EXEC linked at `user_begin + 4 MiB`: it starts through musl's
  `ld.so`, calls musl through `libc.so`, and carries libstdc++ statically.
  The kernel admits a non-PIE dynamic main program without `PT_PHDR`
  (kernel `816e694`).

## Guest test

`xmake shared-musl-tests-build --libstdcxx-build=DIR
--libstdcxx-manifest-sha256=SHA` adds `cxx-probe`
(`tests/musl/shared/cxx_probe.cpp`) to the shared musl guest programs, and
`xmake shared-musl-test` runs it after the C programs: static initialization,
exceptions through six frames with destructors run during unwinding,
`std::out_of_range` from the library, `throw 42`, iostream and string
streams, `std::map`, four `std::thread` workers with a mutex and condition
variable, `std::async`, an exception carried from a thread through
`std::promise`, `std::function` and `std::unique_ptr`.

## Results

OS `feat/hosted-libstdcxx` `b3aed30`, kernel `feat/shared-loader-support`
`141342a` debug SDKs (module ABI 89), the shared musl builds of the restack
round, SysToolchain 0.1.0 (QEMU 10.2.0). Each profile: `xmake libstdcxx-build`,
`xmake shared-musl-tests-build --libstdcxx-build`, `distro_image` and
`rootfs-ext4` with `--shared_musl_build` (64 MiB root),
`qemu-distro --fs=ext4 --require-native`, then `xmake shared-musl-test`.
Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@b3aed30/feat/hosted-libstdcxx/` and
`receipts/ObfuscationKernel@141342a/feat/shared-loader-support/`.

| Profile | libstdc++ host | Library dir | Unwinder | Guest checks | cxx |
| --- | --- | --- | --- | --- | --- |
| i386 | blocked (below) | - | - | 6/6 | not built |
| x86_64 | `x86_64-linux-musl` | `lib` | compiler libgcc | 7/7 | pass |
| aarch64 | `aarch64-linux-musl` | `lib` | compiler libgcc | 7/7 | pass |
| arm32 | `arm-linux-musleabi` | `lib` | compiler libgcc | 7/7 | pass |
| rv64 | `riscv64-linux-musl` | `lib/rv64imafdc/lp64d` | compiler libgcc | 7/7 | pass |
| rv32 | `riscv32-linux-musl` | `lib` | compiler libgcc | 7/7 | pass |
| loongarch64 | `loongarch64-linux-musl` | `lib64` | compiler libgcc | 7/7 | pass |
| mips | `mips-linux-musl` | `lib` | built from GCC source | 7/7 | pass |
| mips64 | `mips64-linux-musl` | `lib` | built from GCC source | 7/7 | pass |
| ppc | `powerpc-linux-muslsf` | `lib/nof` | built from GCC source | 7/7 | pass |

C++ on hosted libstdc++ runs in the guest on nine of ten profiles (exceptions,
iostream, `std::thread`, futures), each with the six shared musl checks; i386
runs the six C checks only. Getting there needed three kernel admission fixes
found by these guests: a non-PIE dynamic main program without `PT_PHDR`, a
zero-fill-only `PT_TLS` with an incongruent offset (RISC-V), the PPC
struct-return attribute; and more VM areas (a process ran out of 16 at its
fourth `std::thread`). mips64 needed the 64 MiB root. Guest runs that never
reached a check (boot timeouts while the host was loaded) were rerun once;
the reruns are listed in the receipt.

## Blockers and limits

These results describe the recorded revision. The later [PACE port](../PACE.md)
adds an i386-elf C++ type header for a consistent toolchain-specific static
build. It leaves the Linux C++ ABI issue and guest qualification open.

- i386: blocked by the compiler. The SysToolchain 0.1.0 `i386-elf` GCC types
  `size_t` as `long unsigned int` and `ptrdiff_t` as `long int`
  (`__SIZE_TYPE__`, `__PTRDIFF_TYPE__`), while musl's i386 ABI and Linux use
  `unsigned int` and `int`. libsupc++ does not compile against musl
  (`reference to 'ptrdiff_t' is ambiguous` in `libsupc++/tinfo.h`), and
  `operator new(size_t)` and every mangled `size_t` signature would differ
  from a Linux i386 C++ ABI. It needs an `i386-linux-musl` compiler (the
  SysToolchain 0.2.0 family). The i386 guest still runs the C programs of
  the shared musl lane. Evidence: the failed build's logs in the receipt.
- No `libstdc++.so` and no C++ PIEs: the x86_64, aarch64 and arm32 compilers
  ship only a non-PIC libgcc, and no generated GCC headers are retained for
  them to build a PIC unwinder (`libgcc_s`). Programs link libstdc++
  statically and are dynamic ET_EXECs; a shared libstdc++ waits for the
  SysToolchain 0.2.0 family.
- The unwinder's frame registry is single-threaded, as in the compilers' own
  libgcc (`gthr-single`); frames are registered once at startup.
- Debug mode only; no locale support beyond the generic "C" model
  (`--enable-clocale=generic`), no `<stacktrace>` (`--disable-libstdcxx-backtrace`).
