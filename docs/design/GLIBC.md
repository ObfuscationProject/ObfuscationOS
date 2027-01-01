# Optional GNU libc for Linux programs

ObfuscationOS builds its applications and services against musl. A user who
needs a Linux distribution binary should be able to install a matching GNU
runtime alongside it. The executable's ELF interpreter selects the loader.
Both use the kernel's Linux personality. Each process and its plugins must
agree on one libc, including its allocator, TLS, stdio and threading ABI.

The producer builds unmodified glibc 2.44 for x86_64, aarch64, i386
(i686) and rv64. A build is a candidate until it passes the guest gate. **No default,
rescue or desktop image includes this runtime.** The
[guest qualification](../qualification/GLIBC.md) covers real execution and
lists the differences from Linux that remain.

## Installation and lifetime

After qualification the [port](../../ports/glibc/port.json) produces `glibc-2.44.oap`, a
[store package](../PACKAGES.md) with no command exports. The layout after
activation on x86_64 is

```text
/lib/ld-musl-x86_64.so.1 -> ../usr/lib/libc.so
/lib64/ld-linux-x86-64.so.2 -> ../var/pkg/store/glibc/cur/files/lib/ld-linux-x86-64.so.2
/var/pkg/store/glibc/cur -> 2.44
/var/pkg/store/glibc/2.44/files/
    lib/ld-linux-x86-64.so.2
    lib/libc.so.6  lib/libm.so.6  lib/libmvec.so.1
    lib/libpthread.so.0  lib/libdl.so.2  lib/librt.so.1
    lib/libresolv.so.2  lib/libutil.so.1  lib/libanl.so.1
    lib/libnss_files.so.2  lib/libnss_dns.so.2
    lib/locale/C.utf8/...
    share/licenses/glibc/...
```

The musl link belongs to the [shared musl installation](../qualification/SHARED_MUSL_LOADER.md)
where present. A static-only root need not have it. The GNU loader's built-in
search directory is `/var/pkg/store/glibc/cur/files/lib`. The reserved
interpreter link is the only GNU runtime path needed outside the store.
The package contains regular files and directories. OAP 1 can export
commands in `bin/` and cannot publish an arbitrary system path.

The guest runner materialises this layout in a disposable root. For rv64
the full relative link target exceeds the journalled root's 59-byte limit.
The fixture uses a second link inside the store, from `glibc/ld.so` to
`cur/files/lib/ld-linux-riscv64-lp64d.so.1`. Both links stay outside the OAP. Product
activation remains separate work. A signed catalogue and a privileged OS
operation must bind exactly the profile's reserved interpreter path to the
verified package, refuse collisions and remove the binding on deactivation.
Never grant packages arbitrary links into the system namespace. Keep the
loader and its libraries together on upgrade and rollback. With a mutable
`cur`, quiesce dependent processes and exclude new execs during the flip.
Otherwise an old loader can open a new libc or plugin. A future alternative
is generation-specific search paths and pinning until the last user exits.
Do not enable privileged foreign programs under this policy.

## Finding a distribution program's libraries

1. Check ELF class, machine, byte order, calling convention, ISA requirements,
   load addresses and the exact absolute `PT_INTERP`. The kernel resolves that
   path. A search path for DSOs cannot repair a failed exec.
2. Check the recursive `DT_NEEDED` and symbol-version requirements with
   `readelf -WdV`. Keep the matching loader and glibc family together. Preserve
   library SONAMEs, symlinks, ABI versions such as `GLIBC_*`, `GLIBCXX_*`
   and `CXXABI_*`, and any dynamically loaded modules or data the program needs.
   Rebuild and package missing dependencies for the GNU ABI. Never satisfy
   them from a musl library directory.
3. Names containing a slash name paths. For other names the stock loader
   considers applicable `DT_RPATH` when there is no `DT_RUNPATH`, the
   non-secure process's `LD_LIBRARY_PATH`, then the requester's `DT_RUNPATH`,
   the cache and built-in directories, subject to loader flags and hardware
   capability selection. RUNPATH covers direct dependencies. A private
   `$ORIGIN/../lib` on a main program does not give every child DSO that path.
   Keep the original relative tree and give each requester the paths it needs.
4. A distribution's multiarch directory such as `/lib/x86_64-linux-gnu` is
   absent from this producer's default search list. For an unchanged program
   use a per-application launcher with a private library directory, for example
   `LD_LIBRARY_PATH=/opt/example/lib/x86_64-linux-gnu`, scoped to its GNU
   process tree. Exclude alternate copies of glibc there. Leave the system
   environment and `/etc/ld.so.cache` alone. Direct `ld.so --library-path`
   requires standalone loader exec. The gate tests `ld.so --verify`. An application that
   really needs its original loader, cache or absolute paths needs an isolated
   matching root.

## Services and data

* Use the OS's `/etc/nsswitch.conf` with `hosts: files dns`, `passwd: files`
  and `group: files`. Supply `/etc/hosts`, `/etc/resolv.conf`, accounts and
  `/etc/services` as OS configuration. Files and DNS are built into this glibc.
  Retain the compatibility DSOs for older consumers. No nscd daemon or external
  NSS plugins are required. Further NSS providers need ABI-matched modules.
  The guest uses its own loopback DNS peer, with no external resolver.
* C and POSIX are built in. Generate C.UTF-8 from the pinned source using the
  newly installed target localedef and loader (under QEMU user mode
  for a cross build). The package includes the locale
  directory and uses built-in iconv conversions. Additional locales, locale
  archives and gconv modules need separately versioned, target-compatible
  data. Do not reuse a producer's locale archive.
* Use `TZ=UTC0` for a data-independent baseline. System local time needs
  `/etc/localtime` and named zones need `/usr/share/zoneinfo` from separately
  pinned tzdata. Share the OS's TZif data with musl. This package carries no
  host time zone, resolver configuration or accounts.
* The compiler runtime is a separate dependency. In particular supply a
  compatible shared `libgcc_s.so.1` for forced unwinding, cancellation and
  backtraces before claiming full pthread support. The exception probe links
  the producer's static C++ and unwinding archives into a test executable
  only. Neither those archives nor the tests ship in the OAP.

## Producer and redistribution

[The builder](../../tools/build_glibc.py) verifies the archive against the
port before extraction and retains a checked copy. It builds out of tree,
fixes the epoch, locale, time zone and debug source paths, installs serially
under DESTDIR, then strips only explicitly named glibc ELF files. Check
architecture, SONAME, dependencies, relocation and search-path flags before
packing. The staged sysroot, toolchain, logs, probes and OAP are separate.
The build manifest records producer versions and hashes, commands, source
and probe digests and a runtime inventory with modes. It contains local
paths. Only a complete guest pass permits packing the verified snapshot
used to make the disk. The result records the OAP producer and digest.
Reproducibility compares the OAP.

The x86_64 producer uses Ubuntu GCC/G++ 13 targeting `x86_64-linux-gnu`,
GNU binutils and installed Linux userspace headers as build inputs. The OS
image and its SDK still use SysToolchain. SysToolchain 0.1.0's GCC 14.2
`x86_64-elf` is configured without headers or a hosted libstdc++, with the
single thread model. It lacks Linux predefined macros, `libgcc_eh.a` and
`libgcc_s.so.1`. These checks isolate the driver problem without glibc

```sh
cc="$TC/bin/x86_64-elf-gcc"
"$cc" -v
"$cc" -dM -E - </dev/null
"$cc" -print-file-name=libgcc_s.so.1
"$cc" -print-file-name=libgcc_eh.a
echo '__thread int i; int f(void) { return i; }' |
    "$cc" -fPIC -x c - -shared -nostdlib -o "$work/t.so"
readelf -Whd "$work/t.so"
```

The last command reports ET_EXEC with no dynamic section. Passing
`-Wl,-shared` alone would leave the Linux ABI and unwind dependencies
unresolved. Prefer a project Linux-targeting toolchain once available.
Bootstrap target binutils, a Linux driver with the correct shared/PIE and
TLS specs, exported Linux UAPI and an isolated sysroot. Bootstrap glibc
headers and start files with the initial compiler, then target PIC libgcc
and its unwind support, glibc, and the final POSIX-threaded GCC/G++ runtimes.
Use the release's INSTALL requirements (GCC 12.1+, binutils 2.39+).
The cross profiles use Linux GCC/G++ 13 for `aarch64-linux-gnu`,
`i686-linux-gnu` and `riscv64-linux-gnu`, with matching target binutils,
Linux UAPI, libgcc and libstdc++. The compiler sysroot supplies bootstrap
inputs. Probe links explicitly name the new glibc start files, libc,
libc_nonshared and interpreter. The i686 stack protector needs
`__stack_chk_fail_local` from libc_nonshared. Only x86_64 and aarch64 build
libmvec by default in this release.
These are userspace build inputs. The distribution consumes a validated
Kernel SDK exclusively at its kernel boundary.

Treat the library as LGPL-2.1-or-later. Ship `COPYING.LESSERv2` (the target
of upstream `COPYING.LIB`), `LICENSES`, `COPYINGv2`, `COPYINGv3` and the
README from the same release. Preserve component-specific terms and notices.
Alongside any binary publication provide the complete corresponding source
archive, changes if any, build and installation recipes and configuration.
Keep replacement and relinking possible. Supply relinkable application objects
when distributing statically linked combinations that require them. Review
separately licensed tools, data and compiler runtimes before adding them.
This build creates a local package and source copy, with no publication.

## Kernel interface

Use the Kernel SDK's matching machine, mode and compiler ABI. Module ABI 111
supports fixed loads at 0x400000 on aarch64, i386 and rv64, including
the classic i386 base at 0x08048000. The first 64 KiB remain reserved.
Automatic interpreter and PIE placement retain their previous bases.
The kernel documents `qualification/LINUX_DYNAMIC_LOADER.md`,
`qualification/LINUX_EXEC_BOOTSTRAP.md`, `qualification/PC_DEADLINES_USER_CLOCK.md`
and `modules/{syscalls,procfs,tty}.md` describe the underlying contracts.

* Exec must distinguish native and Linux code, accept ordinary Linux System V
  and GNU ELF encodings where appropriate, map a fixed ET_EXEC or biased PIE
  and interpreter, and enter the interpreter with a properly aligned Linux
  stack. Provide argc, argv, envp and a terminated auxiliary vector with
  relocated AT_PHDR, AT_PHENT, AT_PHNUM, AT_ENTRY, AT_BASE, AT_PAGESZ,
  real/effective UID/GID, AT_SECURE, AT_EXECFN and 16 random bytes at AT_RANDOM.
  Also provide accurate AT_FLAGS, AT_CLKTCK, AT_PLATFORM, AT_HWCAP/HWCAP2
  and AT_MINSIGSTKSZ where defined. CPU feature selection is ABI-specific.
  Supply rseq size/alignment only with a working implementation.
* Support private executable file mappings, zero-filled tails, anonymous
  stacks, fixed replacement within reserved mappings, RELRO via mprotect,
  munmap, brk, openat, newfstatat, statx, read, pread64 and directory I/O.
  Respect W^X. glibc probes MADV_GUARD_INSTALL and can use mprotect on
  older kernels. Supply real entropy through getrandom, including nonblocking
  requests. Support prlimit64 for stack sizing and resource queries.
* On x86_64 set FS with arch_prctl, implement set_tid_address and
  set_robust_list, and support rseq registration or an honest ENOSYS.
  NPTL needs clone3 with TLS, shared VM, signal handlers, file tables,
  thread group and parent/child TID pointers. On ENOSYS glibc can try legacy
  clone. Honour clear-child-tid and wake on thread exit, including the
  separate join word used by 2.44. Implement shared and private futex
  WAIT/WAKE and WAIT_BITSET/WAKE_BITSET with masks, absolute deadlines,
  realtime and monotonic clocks, mismatch and interruption semantics.
  Robust owner death and PI are separate capabilities.
* Support rt_sigaction, rt_sigprocmask, sigaltstack, tgkill, correct signal
  frames and rt_sigreturn. Implement terminal ioctls including TCGETS2.
  A vDSO is optional. Without AT_SYSINFO_EHDR glibc uses syscall paths.
  An advertised versioned symbol must handle its defined cases or fall back
  internally to the syscall. A vDSO returning ENOSYS can defeat a working
  clock_gettime syscall. Check gettimeofday, time and getrandom fallback
  separately when adding vDSO symbols.
* Keep /proc/self/exe useful for origin expansion. Applications also rely on
  /proc/self/auxv, maps, status, fd and fd/N links, task/TID, /proc/cpuinfo
  and /sys/devices/system/cpu/online. NSS needs normal file and socket I/O,
  including loopback UDP, polling and TCP for DNS fallback.

## Profile plan

The archive's README lists Linux 3.2 as a general minimum. Some ports and
ABI variants require newer interfaces. A Linux version string alone cannot
establish compatibility. The table follows the release's Linux
`shlib-versions` and configure files and the OS's current userland flags.
Use a separate producer, sysroot, loader name, DSO allowlist and execution
gate per ABI. The port descriptor lists qualified package profiles.
See the [results](../qualification/GLIBC.md) for the distinction between
a working cross build and a qualified runtime.

| OS profile | Upstream Linux target and ABI | Expected interpreter |
| --- | --- | --- |
| i386 | `i[4567]86`, use i686 here, no original 386 | `/lib/ld-linux.so.2` |
| x86_64 | x86_64 LP64 | `/lib64/ld-linux-x86-64.so.2` |
| aarch64 | AArch64 LE LP64 | `/lib/ld-linux-aarch64.so.1` |
| arm32 | ARM EABI soft float, hard float uses ld-linux-armhf.so.3 | `/lib/ld-linux.so.3` |
| rv64 | riscv64 LP64D | `/lib/ld-linux-riscv64-lp64d.so.1` |
| rv32 | riscv32 ILP32D | `/lib/ld-linux-riscv32-ilp32d.so.1` |
| loongarch64 | LoongArch LE LP64D | `/lib64/ld-linux-loongarch-lp64d.so.1` |
| mips | MIPS BE o32 hard float, legacy NaN | `/lib/ld.so.1` |
| mips64 | MIPS BE n64 hard float, legacy NaN | `/lib64/ld.so.1` |
| ppc | powerpc32 BE soft float | `/lib/ld.so.1` |

All ten have upstream architecture families. Verify actual ABI flags per
binary, especially MIPS NaN2008 (`ld-linux-mipsn8.so.1`), PPC e500v2
instruction support, soft float and the project's 64-bit long double.
A different float ABI, endianness, ELF class or long double format can
require a separate runtime even for the same CPU. Check 32-bit time64
syscalls and architecture-specific TLS, signal, rseq and vDSO conventions.
