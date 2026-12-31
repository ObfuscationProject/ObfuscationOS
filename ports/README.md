# Ports framework

`ports/<name>/port.json` describes one pinned third-party source that the
distribution builds for the ten userland profiles with the musl toolchain family
(decision 0001). `tools/ports.py` validates the descriptors, prints the build
order from `depends` and builds one port for one profile (`xmake port-build`).
BusyBox supplies the shell and the utility set (decision 0004). Vim is the system editor.

The optional [GNU libc runtime](../docs/design/GLIBC.md) is a separate
Linux ABI producer. Its source descriptor pins the release for
[`xmake glibc-build`](../docs/qualification/GLIBC.md). Distribution
applications continue to target musl.

Descriptor fields:

| Field | Meaning |
| --- | --- |
| `name`, `version` | Upstream identity |
| `archive`, `sha256`, `url` | Pinned source archive, its SHA-256 and upstream location; a port without a hash is `planned` only |
| `license` | SPDX identifier; `review` means the licence decision record is still pending |
| `depends` | Ports that must be built first |
| `profiles` | Architecture profiles the port is qualified for; `[]` until the first guest run |
| `state` | `planned`, `builds`, `executes` (hosted vs guest execution are recorded separately in the ledger) |
| `build` | `system` selects the recipe; `kconfig` ports also name `config`, `program`, `testsuite`, optional `patches` (applied in order) and `clang_cflags` (added only when the ppc clang frontend compiles); `configure` ports name `configure` (arguments), `make` (steps), `programs` (staged name to build path), and optionally `include` (a directory of Linux UAPI shims, since musl ships none), `cppflags`, `configure_cache` (preset link-test results), `patches`, `licenses` and `skip_symlinks` (archive symlinks admitted but not extracted) |

A port's `state` is never advanced by a successful build alone; `executes` needs
guest execution evidence in ObfuscationEvidence.

## Building

```sh
python3 tools/ports.py fetch --name musl --dir /path/to/archives      # prints the admitted archive path
xmake port-build --name=musl --arch=x86_64 --mode=debug \
    --archive=/path/to/musl-1.2.5.tar.gz --toolchain=/path/to/x86_64-elf --out=/new/musl-x86_64-debug
xmake port-build --name=busybox --arch=x86_64 --mode=debug \
    --archive=/path/to/busybox-1.37.0.tar.bz2 --toolchain=/path/to/x86_64-elf \
    --musl-build=/new/musl-x86_64-debug --out=/new/busybox-x86_64-debug
```

`fetch` downloads the descriptor `url` to `<dir>/<archive>` under a temporary
name and keeps it only when its SHA-256 equals the pin; an existing file is
reused only when its bytes match and is never overwritten. Without `--toolchain`,
`port-build` uses the toolchain of the configured profile (`--systoolchain_dir`,
else the pinned SysToolchain package) and refuses any other `--arch`.

Every input is explicit and checked: the archive bytes must match the descriptor
pin (musl's must also equal the ledger reference), a dependent port names its
admitted musl build, the port compiler must be the one that built that musl
sysroot, and `--out` must not exist. A failed build keeps its logs and partial
output, labelled `build-failed` in its manifest. Nothing executes target code.

| `system` | Recipe |
| --- | --- |
| `musl` | `tools/musl_source.py build-static`: static libc, startup objects and headers |
| `kconfig` | `make allnoconfig`, merge `<config>`, then `make oldconfig` with default answers, switching every unrequested boolean back off until nothing changes (symbols forced by `select` stay on); every requested symbol must survive into `.config`; then the program and its install list are built through `tools/musl_cc.py` |
| `sources` | the dedicated tool named by `builder` handles the sources. For Vim, `xmake port-build` calls `tools/build_vim.py` with the archive directory. `wayland`, `wayland-protocols` and `pixman` use `tools/build_compositor.py` (docs/COMPOSITOR.md), which admits the same archive pins and patches |

| `configure` | autoconf cross-configure for `<linux_target>` with the musl driver as `CC` and the host gcc as `BUILD_CC`, the descriptor's make steps, then each program stripped and marked Linux into `stage/bin`; `ports.admit_programs` rechecks a build (e2fsprogs: `mke2fs` and `e2fsck` for the recovery image, docs/PACKAGES.md) |

`make` and `xmake` are accepted descriptor values with no recipe yet.

For optional store packages, see [Python](../docs/PYTHON.md) and
[the static store recipes](../docs/STORE.md). Use their dedicated
builders after fetching the pinned inputs.

Use `python3 tools/ports.py order git curl tmux less make tree htop tcc` to
list the command-line ports and their static inputs. None needs a desktop
launcher. The tmux 3.5a source version is distinct from the numeric package
version. Only TinyCC needs source patches among these ports. See
[compiler availability](../docs/STORE.md#tinycc) before building a profile.

`python3 tools/ports.py order neovim` lists the sources for the static
Neovim 0.13.0 package. The `lua51` port is private to the editor and its
host generators. The separate `lua` package stays on Lua 5.4. The store
builder applies the descriptor's patches in order to a fresh extraction.
They enable the bundled parser registry, remove host path examples from
the signed runtime, preserve module names when preloading Lua and select
slow-terminal startup on vt100. Each patch records its reason.
The libuv build uses the small UDP error queue layout in
`ports/neovim/include` because musl supplies no Linux UAPI headers.
See [Neovim](../docs/STORE.md#neovim) for the runtime subset, Linux
personality requirements and hosted and guest checks.

[PACE 1.3.11](../docs/PACE.md) uses `tools/build_pace.py` and the ordered
patches in `pace/port.json`. Its archive has the case-sensitive source root
`PACE-1.3.11` (`source_name`). OpenSSL 3.5.7 uses a local Configure target,
tomlplusplus 3.4.0 supplies gateway headers and doctest 2.5.3 supplies the
test harness. Use the matching shared musl and libstdc++ builds. The
i386-elf C++ headers adapt size_t and ptrdiff_t to GCC's built-in types
for both library and consumers. Rebuild the C++ runtime before using that
profile. This ABI is specific to this toolchain.

## Toolchain: freestanding-GCC fallback

Until SysToolchain 0.2.0 ships the `<arch>-linux-musl` family, ports build with
the `*-elf` compilers and `tools/musl_cc.py`. The driver compiles against the
admitted musl headers plus the compiler's builtin headers only, links a static
ET_EXEC with `ports/musl/static-exec.ld` (the probe layout from
`tests/musl/bootstrap.ld`, `USER_BASE` 0x10000000 on Arm, 0x40000000 elsewhere),
and marks `EI_OSABI` as Linux. It refuses shared, PIE and relocatable links.
`<arch>-linux-musl-gcc` in the toolchain directory is refused until the recipe
selects it. The Linux personality runs `vfork` and `CLONE_VM|CLONE_VFORK` as a
copy-on-write fork, so ports keep upstream's `vfork` calls.

Per-profile inputs:

| Profile | Extra input | Why |
| --- | --- | --- |
| ppc | `--ppc-clang` (the pinned clang 18.1.3) and a `powerpc-eabi` GCC whose `-msoft-float` multilib is `nof` | EABI GCC calls `__eabi` from `main`; the SysToolchain 0.1.0 `powerpc-eabi` archive is `--disable-multilib`, so its only libgcc is hard-float and cannot link soft-float code that uses `double` |
| mips64 | `--softfp-build` and `--softfp-manifest-sha256` (`xmake mips64-softfp`) | binary128 `long double` routines missing from the `mips64-elf` libgcc |

## Outputs and image staging

A `kconfig` build directory holds `manifest.json` (inputs, commands, `.config`
hash, applet list, ELF identity, every staged file's hash) and `stage/`:
`bin/<program>`, `share/<name>/{testsuite,.config,applets}` and
`share/licenses/<name>/`. BusyBox includes its upstream `LICENSE` and the
supplementary file notices in `NOTICES`. Image staging checks the current
recipe inputs and the admitted artifacts, then verifies the installed
program and notices against the manifest.

With the [Vim inputs](#system-vim) below, the admitted BusyBox build supplies
the default `/bin` of the `full` and `release` rootfs profiles
(`tools/stage_rootfs.py`): `/bin/<program>` plus one symbolic link per applet.
An okcrt program whose name an applet takes moves to `/rescue/<name>`; init,
oksh, login, posix-check and sync are never displaced (decision 0001). The full
profile also carries the upstream test suite under `/usr/share/<name>` and
guest scripts under `/usr/share/userland-tests`. `scripts/test_musl_shell.py`
runs the shell and utility checks. Run the Vim exercise interactively. Without the Vim inputs the
image has no `vim`. `vi` is BusyBox's in every image. It keeps UTF-8 text
intact but shows it as dots. The `rescue` profile (SimpleFS) stays okcrt-only.

The image can also take BusyBox and Vim independently from
[pinned ObfuscationPorts stages](../docs/IMAGE_STAGES.md).

## System Vim

Build Vim 9.2.1617 for each of the ten architectures. Its `sources` recipe
uses `tools/build_vim.py` through xmake. Use the same mode, musl build,
compiler and profile-specific inputs as BusyBox, including the ppc frontend
or mips64 supplement where applicable.

```sh
for name in vim ncurses; do
    python3 -B tools/ports.py fetch --name "$name" --dir "$A"
done
xmake port-build --name=vim --arch=x86_64 --mode=debug --archives="$A" \
    --toolchain="$TC" --musl-build="$D/musl" --out="$D/vim" --jobs=2
pin() { sha256sum "$1/manifest.json" | cut -d' ' -f1; }
xmake f -a x86_64 -m debug --kernel_sdk="$SDK" --systoolchain_dir="$TC" \
    --userland_build="$D/busybox" --userland_manifest_sha256=$(pin "$D/busybox") \
    --vim_build="$D/vim" --vim_manifest_sha256=$(pin "$D/vim")
```

The normal feature set with size optimization includes multibyte editing,
syntax, terminal colours and internal diff. It excludes GUI and clipboard
interfaces, external interpreters, NetBeans, channels, jobs and the embedded
terminal. The latter three lack guest PTY qualification. Vim and nano share
the ncursesw build recipe and host `tic`. The system database in
`/usr/share/terminfo` has `vt100`, `xterm`, `xterm-256color` and
`wlterm-256color`. Nano keeps
its private database so existing standalone packages still work.

The full, desktop and release musl images carry one stripped `/bin/vim`
and relative `view` and `vimdiff` links. The small native
`notes` remains available on rescue and recovery images. Vim has no store
package. Its manifest reports the stripped executable and total regular
file bytes. Compare the latter plus the change in BusyBox size, counting
links separately from file contents.

On x86_64 in release mode the stripped normal Vim is 2,683,144 bytes.
The runtime, terminfo and notices add 2,074,454 bytes for 4,757,598 bytes
in total. BusyBox shrank from 509,160 to 488,680 bytes. The net increase
in release file contents is 4,737,118 bytes (4.52 MiB), before filesystem
allocation. With the same placeholder native programs in two 32 MiB
journalled ext4 images, the increase was 1,257 blocks of 4 KiB (4.91 MiB).
The image capacities are unchanged. Measure other profiles with their own
manifests.

`ports/vim/runtime.txt` selects files under `/usr/share/vim`. The builder
filters the upstream help tags to the shipped manuals. The system vimrc
uses UTF-8, a dark background, no backup copies, `~/.vim/swap//` for
path-qualified swap names and `~/.viminfo` for history. Both kinds of
state files use mode 0600. The patch prevents upstream from widening
permissions and disables the provider implied by Vim script support.
The image carries the patch and the Vim and ncurses licence texts in
`/usr/share/licenses`. See [interactive checks](../docs/qualification/INTERACTIVE_TOOLS.md)
for the hosted PTY tests and the guest steps.
