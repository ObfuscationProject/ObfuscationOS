# ObfuscationOS

ObfuscationOS owns the distribution: user programs, libc shim, root filesystem,
external drivers and compatibility code, external kernel extensions, and the
user-space desktop. ObfuscationKernel owns core kernel mechanisms, native interfaces,
boot/runtime code, the window service and the low-level debug GUI.

For the test release, start with the [user guide](docs/USER_GUIDE.md).
The release ZIP runs in QEMU. The [live installer](docs/INSTALLING.md) uses
a separate kernel and writable volume. Neither volume boots by itself.

For development, start with [how the system runs](docs/ARCHITECTURE.md), the
[documentation index](docs/README.md) or [contributing](CONTRIBUTING.md).

The [worktree implementation plan](docs/PLAN.md) and the [decision records](docs/decisions/README.md)
describe how work is organised; the generated [capability matrix](docs/plans/STATUS.md)
is the per-requirement state.
[Workstation milestones](docs/plans/README.md) record the original goals
and acceptance criteria. See the [system map](docs/ARCHITECTURE.md)
for the implemented desktop, filesystems, networking and services.

## Wired Ethernet

Add `--wired_nics=all` to `xmake f` for PCI selection at boot, or choose
`e1000`, `e1000e`, `igb` or `rtl8168` for a smaller archive. The default
`none` keeps the Virtio network image unchanged. See [wired NICs](docs/qualification/WIRED_NICS.md)
for the supported identities, SDK limits and guest checks.

## Application SDK

To build and package a static musl program outside this repository, use the
[application SDK](docs/APP_SDK.md). The [oksdk tutorial](docs/SDK_TUTORIAL.md)
builds and signs a bilingual native window in C and C++. The [examples](examples/app-sdk) build a
command and a native desktop window from an exported SDK. OS maintainers
produce it with `xmake app-sdk` for each architecture and build mode. See the
[interface contract](docs/SDK_INTERFACE.md) and [AppKit](docs/APPKIT.md).

## Independent kernel SDK

There is no kernel source checkout or submodule in this repository. Build and
export the independent kernel repository first:

```sh
cd ../ObfuscationKernel
xmake f -y -a x86_64 -m debug
xmake -y -b kernel-sdk
cd ../ObfuscationOS
xmake f -y -a x86_64 -m debug --kernel_sdk=../ObfuscationKernel/build/sdk/x86_64/debug
xmake -y -b kernel-sdk-check
xmake -y -b distro_image
```

The default input is `../ObfuscationKernel/build/sdk/<arch>/<mode>`. It can be
copied anywhere and selected explicitly with `--kernel_sdk=/path/to/sdk`.
ObfuscationOS never builds kernel sources. The SDK contains public headers,
`libokernel.a`, boot/runtime archive, linker script, boot image, and a manifest
with architecture, build mode, ABI/compiler information and SHA-256 hashes.
Missing, modified, or mismatched artifacts fail validation; no source-header
fallback or architecture globbing is used. The manifest content hash also enters
the compiler signature, so replacing an SDK invalidates consumer objects even
when copied headers retain old timestamps.

The current consumer requires native module ABI 110, UAPI 0.25.0, manifest schema 1,
window interface version 3 and matching hashed feature contracts. Earlier ABI-pinned qualification records
remain historical evidence. The distribution storage extension additionally
requires the exported mounted FAT32/exFAT headers; rebuild the matching SDK
before building this consumer. The export must also hash the device and
seat layouts (`ok/display/device.hpp`, `ok/display/seat.hpp`) and their
input and display UAPI headers.

Both UAPI checks pin `poll` 7, `fork` 57, `wait4` 61 and `child_events`
1036 (version 1). Every syscall number must be a unique integer literal
from 0 through 2147483647 so it fits the signed `long` of every profile.
SDK exports use decimal literals with the `ULL` suffix.

The SDK validator reads the process and descriptor limits from the hashed
scheduler headers. Validation, image identity, limits and probe compilation
each parse buffers checked against that manifest's digests. Only an unconditional include selects a split, hashed
`file_limits.hpp`. The selected limits must agree with the scheduler's
bitmap assertions. The hashed `resources.hpp` must declare one unconditional
`max_process_children` using the canonical decimal assignment. PID 1 needs
at least `max_processes - 1` child slots for adoption.
The sessions, group signal and job control profiles and
the futex requeue waiter count must agree with the task table.
The `okcrt` target passes `OK_SDK_MAX_PROCESSES`
and `OK_SDK_MAX_PROCESS_FDS` to its consumers. These bounds cover shutdown
sweeps, session membership and descriptor cleanup. The notify protocol
still reserves descriptors 3 through 31 for the readiness writer.

Pass `--kernel-sdk=DIR` to `xmake musl-bootstrap-probe` or
`tools/build_musl_probe.py` for the bootstrap, process, paths and fds probes.
Their manifests record the validated SDK manifest SHA-256 and scheduler
limits. The distribution build embeds these values, architecture and mode
after the boot archive, outside its extent. Assembly verifies that record.
`scripts/test_musl_userland.py` checks the retained kernel bytes against the
probe before boot. For these four probes the object command always records
local dependencies. Qualification checks the current C source and shared
headers against their repository-relative digests, including `heap_pressure.h`,
`pressure_wait.h` and, for fds, `pipe_probe.h`. Heap qualification requires
two complete `OK_MUSL_HEAP_VM` records with `rlimit_as=v2`. Rebuild older
probes before qualifying them. The runner records the staged probe and native runner
digests and rechecks them after packaging. Rebuild both for the same export.
For multi-mode qualification, place probes under `ARCH/MODE` in the
`--musl-probes` tree.
Each probe runs heap pressure in a child with a soft `RLIMIT_AS` of the
current mapping size plus 128 KiB. It reads the limit back, requires a
132 KiB mapping to fail with `ENOMEM` and retries the same mapping successfully
after restoring the original limit. A separate allocator check verifies
integrity and reuse under the quota. The parent's limits remain unchanged.
The process gate accepts a positive count below that capacity on either
`EAGAIN` or early `ENOMEM`.
The descriptor probe checks local `EMFILE` with duplicates. It then uses
holders with separate descriptor tables until the guest reports `ENFILE`,
checks allocation before copyout, releases and reaps every holder, and
retries allocation. Both pressure loops collect every child before reporting
a failure. A failed wait allocation switches to nonblocking collection with
a 1 ms pause while retaining the same PID.
The cumulative descriptor probe ignores SIGPIPE for the broken-pipe
errno check and restores the original disposition immediately afterwards.
The poll and select gates require `mask=pass` for admission of an empty
temporary signal mask. A valid mask with excessive `ppoll` descriptor
count still yields `EINVAL`. Signal delivery has separate tests.

The `distro_image` target links the OS boot, storage and driver-module
support and distribution extension with the SDK archives. Only the separate
`system-gui-fixture-image` target links the former `modules/system-gui`
renderer. The product desktop runs in user space.

## Build

The userland targets are `i386`, `x86_64`, `aarch64`, `arm32`, `rv64`, `rv32`,
`loongarch64`, `mips`, `mips64` and `ppc`, matching all ten kernel profiles.
Export the matching kernel SDK before configuring each OS architecture/mode.
`arch-matrix` uses this default per-architecture layout; it rejects a single
`--kernel_sdk` override. A local toolchain override used by that matrix must
contain all ten compiler triples in its `bin` directory.

```sh
xmake -y -b sysroot
xmake -y -b apps
xmake -y -b rootfs-simplefs
xmake -y -b rootfs-ext4
xmake -y -b rootfs-ext4-legacy
xmake -y -b rootfs-release
xmake -y -b linux-driver-compat
```

The images are rootfs profiles: `rootfs-ext4` packs the configured full tree (`build/<arch>/<mode>/rootfs`) into the journalled ext4 image the kernel
mounts with its durable writer, `rootfs-ext4-legacy` stages the same tree into
the non-journalled format, `rootfs-simplefs` packs the okcrt-only rescue tree
and `rootfs-release` omits the acceptance programs (non-journalled).
The graphical targets are separate. Use `rootfs-desktop` for development,
`rootfs-product` for the [release disk](docs/RELEASES.md) and
`setup_image` for the live pair. With
`--userland_build` and `--vim_build` the musl images include BusyBox for
the shell and utilities and Vim for console and Terminal editing on all ten
architectures. See [ports](ports/README.md) for both manifest pins.
To select prebuilt BusyBox, Vim or Wayland inputs, see the
[pinned stage options](docs/IMAGE_STAGES.md). Local recipes remain the default.
Rescue and recovery retain the small native `notes` command.

Outputs are isolated by architecture and mode under `build/<arch>/<mode>/`:

- `sysroot/include` and `sysroot/lib/libokcrt.a`
- `apps/*.elf`
- `lib/liblinux-driver-compat.a`
- `rootfs.simplefs.img`, `rootfs.ext4.img` (journalled), `rootfs.ext4-legacy.img` and `rootfs.release.img`
- `distro/kernel.elf` and `distro/kernel.bin`

Validation:

```sh
python3 -B -m unittest discover -s tests/tools -p 'test_*.py'
xmake -y -b uapi-test
xmake -y -b libc-test
xmake -y -b compat-test
xmake distro-test --no-qemu
```

`compat-test` is an x86_64 host model test. Linux driver compatibility remains a
model, not a complete implementation of Linux kernel driver APIs. CI builds
and uploads the kernel SDK in a separate job; the OS job consumes only that
artifact. See [docs/CI.md](docs/CI.md).

## Toolchain

By default both projects resolve `systoolchain 0.1.1` from ObfuscationRepo,
which downloads the checksum-verified SysToolchain release archive; the packaged
QEMU needs the host GLib, Pixman and SDL2 shared libraries. For an already
installed toolchain, configure both projects with the explicit opt-in:

```sh
xmake f -y -a x86_64 -m debug --systoolchain_dir=/path/to/systoolchain
```

The directory must contain `bin/<target>-gcc`, G++, Binutils, and the matching
QEMU executable for QEMU tasks. The OS extension compiler must match the SDK
compiler target and GCC version. This avoids silently mixing C++ object ABIs.

## User programs and GUI

The release product stages `init-login.elf` as `/init`. It reads
`/etc/services.conf` from [the desktop service configuration](config/services-desktop.conf)
and starts an independent serial console login through `getty`. `devd` applies device policy
while `seatd` starts independently. `sessiond` needs both. PID 1 then starts
the compositor and, on native windows, `audiod`. `admind` runs commands as the administrator
for [`admin`](docs/ADMIN.md). The greeter handles enrolment and login
before the desktop session starts. BusyBox supplies the shell and utilities. Vim is the system editor.
The product omits startup acceptance programs.

Native login, supervision and rescue programs use okcrt. The serial login
starts `oksh`. New applications and services use musl and the Linux
personality. Both kinds of program use the same files and credentials and
can exchange messages over Unix sockets. The desktop terminal runs
BusyBox `/bin/sh`. See the [process and service map](docs/ARCHITECTURE.md).

The desktop is user-space programs on the kernel's window service (or, in an
image built with `--desktop_backend=wayland`, over Wayland): the compositor, the login
screen, the panel and the applications, each in a process of its own
([WINDOW_COMPOSITOR](docs/WINDOW_COMPOSITOR.md),
[DESKTOP_SHELL](docs/DESKTOP_SHELL.md), [DESKTOP_APPS](docs/DESKTOP_APPS.md)).
An image configured with the compositor, desktop and userland builds boots into
it; [RUNNING_THE_DESKTOP](docs/RUNNING_THE_DESKTOP.md) has the commands. Without graphical
builds, `rootfs-desktop` provides a console login. The maintenance profile
can start `oksh` directly.
The former prelinked desktop in `modules/system-gui` is a renderer fixture now
([GUI](docs/GUI.md)).

## Root filesystems and QEMU

The distro loads its drivers from an embedded archive. The ABI 110 SDK
requires playback UAPI v1 alongside global UAPI 0.25.0. Sound hardware
is optional. See [Virtio playback](docs/qualification/AUDIO_PLAYBACK.md)
for maintenance image and capture checks.

An eligible ext4 volume is mounted before native startup, so `/init` and applications execute from
real device-backed files. The external Virtio driver supports all ten profiles, including Malta
MIPS/MIPS64 PCI and ppce500 PPC PCI. The [storage modules](docs/STORAGE.md)
also support NVMe, AHCI and USB mass storage on the six PCI profiles.
Boot checks whole disks and Linux data partitions. The durable desktop
root can also host one [removable volume](docs/STORAGE.md#removable-media)
at a time under `/media/DISK`. Use **Disks** to mount and eject it.
Select `--storage=nvme` or `--storage=ahci` on the distro and desktop
QEMU tasks. A [release desktop](docs/RELEASES.md)
embeds only drivers and stops if the disk cannot supply a usable ext4 root.
Development images keep the archive rescue root when no supported disk is present.

When a development boot retains the archive root, a supported whole-volume
FAT32 or exFAT disk can mount at `/media`. It supports reads, writes,
creation, deletion and directory operations. See
[FAT data media](docs/FAT_MEDIA.md) for fixed permissions, supported geometry,
limits and the native QEMU/fsck test runner.

`rootfs-ext4` and the desktop images use journalled ext4 with metadata
checksums and directory indexing. `rootfs-ext4-legacy` retains the smaller
non-journalled feature set. `tools/mkext4.py` checks images with `e2fsck`.
See [storage](docs/STORAGE.md) and [driver](docs/VIRTIO_BLOCK.md).

```sh
xmake qemu-distro --fs=simplefs
xmake qemu-distro --fs=ext4
# After configuring the graphical builds in docs/RUNNING_THE_DESKTOP.md
xmake qemu-desktop
```

These tasks build the OS image from the configured kernel SDK. They never
reconfigure or rebuild a kernel repository. For `qemu-distro`,
`--kernel=/path/to/image` overrides the boot image. The task normally uses a
temporary rootfs copy. `xmake qemu-distro --fs=ext4 --persist --interactive`
preserves writes to the generated image. Rebuilding `rootfs-ext4` replaces
that image. `qemu-desktop` keeps a separate writable disk across runs.
Use the panel to shut down the desktop.
A debug boot marker verifies the kernel model tests; it is not proof that real
user-mode execution, hardware SMP, or dynamic native module loading works.
The OS runner requires `OK_DISTRIBUTION boot=complete` after extension startup;
kernel boot/test markers alone do not complete distribution validation.

For actual userland acceptance, build a debug image and run:

```sh
xmake qemu-distro --fs=simplefs --require-native --timeout=90
```

The native option also requires real timer preemption and the init/POSIX/pipeline
acceptance marker. The frozen renderer has its own test image.
Here `scope=hardware` identifies executed QEMU guest instructions and device
transactions; physical machines and hardware SMP are separate validation work.
See the Kernel SDK provider's `docs/NATIVE_EXECUTION.md` for syscall limits and
per-architecture evidence, and [frozen renderer screenshots](docs/gui/README.md).

## Source format

C and C++ sources follow the PACE clang-format style in `.clang-format`, with
clang-format pinned to one version because releases format differently:

```bash
pip install clang-format==22.1.8
python3 scripts/format.py          # rewrite in place
python3 scripts/format.py --check  # what CI runs
```

`scripts/format.py` lists the files it leaves alone (generated sources and
three signal tests written around assembly). The commit that reformatted the tree
is in `.git-blame-ignore-revs`:

```bash
git config blame.ignoreRevsFile .git-blame-ignore-revs
```
