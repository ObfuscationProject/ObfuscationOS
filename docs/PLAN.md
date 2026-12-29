# ObfuscationOS implementation plan

Status: active plan, written 2026-10-24 from the architecture review. The target
and the M0–M12 exit gates are in [plans/README.md](plans/README.md); the
per-requirement state is the generated [plans/STATUS.md](plans/STATUS.md). This
document is the OS-side execution plan, organised as worktrees paired with the
kernel worktrees in ObfuscationKernel `docs/PLAN.md`.

The worktree entries below record the SDK and program set of each slice.
For the current defaults and ABI see [the running system](ARCHITECTURE.md).

## Rules

1. One worktree per topic under `../wt/os-<topic>`, branch `feat/<topic>`,
   `fix/<topic>` or `chore/<topic>`. Lifetime at most 4–6 weeks.
2. An OS worktree never compiles kernel sources. It consumes the paired kernel
   worktree's export with
   `xmake f --kernel_sdk=../kernel-<topic>/build/sdk/<arch>/<mode>`.
3. Fast lane: x86_64, arm32, ppc with `kernel-sdk-check`, `distro_image`,
   `rootfs-ext4` and `qemu-distro --fs=ext4 --require-native`. Before merge: all
   ten profiles (`xmake arch-matrix`) and the four primary Release profiles.
4. Receipts go to ObfuscationEvidence under `receipts/ObfuscationOS@<sha>/<branch>/`;
   per-slice notes to `docs/qualification/`; `docs/plans/STATUS.md` is regenerated,
   never edited.
5. Decisions in `docs/decisions/` bind this plan: musl is the primary userland
   (0001), the kernel-space desktop is frozen (0002), evidence lives outside the
   product tree (0003).

## P0 (done on `chore/land-2026-10`)

- Landed five weeks of uncommitted work as eight area commits; tag
  `sdk-abi74-uapi0.16`.
- F1 repaired without changing the SimpleFS format: `rootfs-simplefs` omits the
  eight ext4-only service programs (`tools/mksimplefs.py --omit`), the unfiltered
  38-entry root is still rejected.
- CI: three-architecture fast lane (x86_64, arm32, ppc) consuming the
  SysToolchain release archives (installed package cached per architecture,
  QEMU runtime libraries installed, 60/90-minute job timeouts), SDK artifact per
  architecture.
- `xmake/README.md` documents which Lua files are included and which are
  standalone fixture projects; the two fixture projects carry header comments.
- `qemu-distro --require-native` re-passes the saved `systoolchain_dir` and
  `kernel_sdk` options when it reconfigures; the previous partial `xmake f`
  dropped them and resolved (and built from source) the systoolchain package.
- 46 per-slice notes moved to `docs/qualification/`; `IMPLEMENTATION_PROGRESS.md`
  trimmed to the current continuation, history frozen in ObfuscationEvidence;
  `STATUS.md` generated from the ledger; decision records 0001–0003.

## P1

### WT1.5 `feat/musl-primary` (L)

Scope
- Static musl 1.2.5 sysroot for all ten profiles through the Linux personality,
  built by an xmake task from the pinned archive (needs the `<arch>-linux-musl`
  toolchain family from SysToolchain 0.2.0; until then the documented
  freestanding-GCC recipe in `docs/qualification/SHARED_MUSL_BUILD.md` is the
  fallback).
- Port a POSIX shell and a utility set (toybox or busybox; licence review
  recorded in a decision record) and make them the default `/bin` contents.
- okcrt keeps `init`, `login`, `posix-check`, `sync` and the rescue utilities;
  no new okcrt wrappers beyond what those need.
- Rootfs profiles: `ext4` (full), `simplefs` (rescue subset), `release`.

Exit gate: on ten profiles a musl `sh` runs scripts with expansion, pipelines,
redirection and command lists; the utility set passes its own test suite in the
guest. Depends on kernel WT1.1 (quotas); job control arrives with WT2.2.

Scaffold (merged to main from `feat/musl-primary`):
- `ports/README.md`, `ports/{musl,dash,toybox}/port.json`: pinned-source descriptors
  (archive hash, licence, dependencies, qualified profiles, state). musl 1.2.5 is
  pinned from `tools/musl_source.py`; dash and toybox stay `planned` until the
  licence decision record selects the shell and utility set.
- `tools/ports.py` (validate, order) and `tests/tools/test_ports.py`.

Status (`feat/musl-primary`, notes in `docs/qualification/MUSL_USERLAND.md`,
receipts in ObfuscationEvidence `receipts/ObfuscationOS@213d2e4/feat/musl-primary/`):
- Decision 0004 selects BusyBox 1.37.0 for `sh` and the utility set (toybox's
  suite needs bash); the dash and toybox descriptors are removed; the musl
  descriptor pin is corrected to the ledger archive hash.
- `xmake port-build` builds musl and BusyBox on all ten profiles through the
  freestanding-GCC fallback driver `tools/musl_cc.py`. ppc needs a `nof`
  soft-float multilib `powerpc-eabi` GCC (the SysToolchain 0.1.1 archive has
  none) and the pinned clang; mips64 needs the binary128 supplement.
- Rootfs profiles `full` (`rootfs-ext4`), `rescue` (`rootfs-simplefs` and the
  boot archive, okcrt only) and `release` (`rootfs-release`,
  `qemu-distro --fs=release`). With `--userland_build` and `--vim_build`, BusyBox and Vim supply
  the default `/bin` and the root is mounted with maintained timestamps (Linux `stat`
  needs them), using the provisional last-write clock where no RTC exists.
- Guest gate (`scripts/test_musl_shell.py --suite-plan
  ports/busybox/testsuite-gate.txt`): on i386, x86_64, aarch64, arm32, rv64,
  rv32, loongarch64 and ppc all 35 sh checks pass and the BusyBox suite for 13
  applets (151 cases) passes except its 9 reviewed failures. mips and mips64
  pass the native boot gate with BusyBox as `/bin`, but the kernel stops the
  guest (`private MIPS/n64 handler resume unverified`) when ash's SIGCHLD
  handler is due. Release mode passes on the four primary profiles.
Kernel worktrees `fix/mips-signal-resume` (#8), `fix/ext4-node-cache` (#7) and
`feat/linux-personality` (#6) lift most of those limits
([LINUX_PERSONALITY_GATE](qualification/LINUX_PERSONALITY_GATE.md)): on all ten
profiles all 54 sh checks pass and the 13-applet suite passes except 8 reviewed
failures, without patches 0001/0002 or `-Dvfork=fork`, with `ln`, `touch`,
`uname`, `hostname`, `uptime`, `chown`, `chgrp`, `bc`, `dc` and `bzip2` in `/bin`.
The kernel branches merge with one module ABI bump to 77; admission and the
SDK suites here require ABI 77 and refuse 76/78, and land right after the kernel.
Exit gate still open: path components are limited to 31 bytes, and `mknodat`
(FIFOs) are not routed, so `mkfifo` and `mknod` stay held back, and `df` waits
for a mount table. The boot module now mounts the kernel's `/proc`
(`feat/ds-procinfo`), so `ps`, `top`, `free` and `pidof` can be selected.
CI (`chore/musl-ci`, issue #7): the `musl-userland` job fetches the pinned
archives by URL and SHA-256 (cached), builds musl, BusyBox and Vim with ncurses, stages
`rootfs-ext4` with `--userland_build` and `--vim_build`, boots it with `qemu-distro --fs=ext4
--require-native` and runs `xmake musl-shell-test` (sh acceptance and the gate
suite with its 8 reviewed failures) on x86_64 and arm32; the x86 disk boot now
runs with 512 MiB, as QEMU's default 128 MiB left the debug kernel too few user
pages for `bzip2`. ppc stays on the okcrt lane until SysToolchain has the `nof` multilib
(SysToolchain #1); the rescue and release profiles and the other seven profiles
stay local ([MUSL_USERLAND](qualification/MUSL_USERLAND.md)).
Next: kernel 255-byte path components and FIFOs, then the whole suite
per profile; flip the default image to the musl `/bin`; ppc in CI once the
multilib exists; switch to the `<arch>-linux-musl` family when SysToolchain
0.2.0 ships.

### WT1.6 `chore/sdk75-consumer` (S)

Consume the ABI 75 SDK from kernel WT1.1/WT1.2: `tools/kernel_sdk.py` admission,
`check_uapi.py`, SDK header lists, `tests/tools/test_kernel_sdk.py`. Exit: all
twenty architecture/mode SDKs pass admission; `distro_image` links on ten profiles.

Status (paired with kernel `feat/mm-general`): admission, its SDK suites and the
object-pressure tool require ABI 75 and refuse 74/76. `posix-check` runs its
pressure phase against a lowered `RLIMIT_AS` and prints `OK_VM_QUOTA`, and a
fork copy probe in which parent and child each write a still-shared private page
by CPU store and by kernel copy (`OK_VM_FORK_COPY`); `qemu_distro.py
--require-native` requires both. Its bulk probe maps 1024 more pages, which the
former per-space record bound refused, and expects `ENOMEM` only beyond the
user window. Admission requires shared-file profile v3, whose header no longer
declares a file capacity or page bound. The probe passes against the default
copy-on-write and the eager (`--native_cow_fork=n`) kernel SDKs on all ten
profiles. `test_musl_userland.py` validates `OK_BOOT_MEMORY` provenance and
`OK_NATIVE_FRAMES` version 3; the shared-file and object-pressure parsers accept
version 2 receipts and version 3 (shared kernel allocator) records, and the
SDK 75 parsers admit the `OK_NATIVE_COW` line of copy-on-write kernels. All twenty architecture/mode SDKs pass admission and link
`distro_image`; the ten debug images boot natively with
`qemu-distro --require-native`.

### WT1.7 `refactor/ext4-layout` (S)

Consume the kernel WT1.3 ext4 module headers (`ok/fs/ext4/<module>.hpp`):
`modules/boot/storage.cpp`, `tests/native`, the `tools/kernel_sdk.py` header lists,
the `tools/jbd2` manifest checks and the ledger implementation paths. The two ext4
SDK profile marker headers keep their paths. Exit: `kernel-sdk-check`,
`artifact-test` and the ext4 two-boot persistence test pass on the fast lane
against the kernel worktree SDK. Admission and the SDK suites require ABI 76 and
refuse 75/77; lands right after the kernel merge.

### WT1.8 `feat/irq-wait-time` (M)

Paired with kernel WT1.2 (Kernel issue #4). The virtio block, net and RNG
drivers complete through their device's interrupt line once the kernel's
interrupt service runs. They look the line up with the kernel's board routing
(`virtio_mmio_line`, `pci_intx_line`), clear `VIRTQ_AVAIL_F_NO_INTERRUPT` and
the PCI INTx disable bit, and let the bottom half acknowledge the device.
Requests sleep in `wait_for_interrupt()` instead of spinning and recheck the
used ring only after their own line fired; with the line bound only the
bottom half reads the ISR. The NIC's bottom half posts the kernel's network
event source, so the kernel's network poll touches the device only after an
interrupt. The kernel starts its interrupt service before it mounts the root,
so the root's disk and the entropy source complete through their lines from
the first request, and the NIC binds its line as the link starts. A driver
polls only without the service, without a line, or when the build selects
`virtio_polling`; the kernel counts every polled wait (`OK_IRQ_COMPLETIONS`).
On ten profiles the ext4 native boot and the shell gate pass with the disk
and the RNG completing through their lines; `test_native_udp_socket.py`
passes on x86_64 with the NIC bound. `tests/musl/linux_timers.c` with
`scripts/test_linux_timers.py` checks the kernel's Linux interval timers on
the guest and passes on ten profiles
([LINUX_TIMERS](qualification/LINUX_TIMERS.md)). `tests/musl/clock_drift.c`
with `scripts/test_clock_drift.py` measures the guest clocks against the
host's ([CLOCK_DRIFT](qualification/CLOCK_DRIFT.md)). The kernel branch
merges with one module ABI bump to 78; admission and the SDK suites here
require ABI 78 and refuse 77/79, and land right after the kernel.

## P2

### WT2.1 `feat/smp-bringup` (M)

Paired with kernel WT2.1, whose exit gate is concurrent filesystem, socket and
fork stress on 2–4 vCPUs on x86_64, aarch64 and rv64. `qemu_distro.py --smp N`
(`xmake qemu-distro --smp=N`) boots N vCPUs and then requires the kernel's
`OK_SMP` line to fit them: all N online on those three profiles, an honest UP
report everywhere else. `tests/musl/smp_stress.c` with
`scripts/test_smp_stress.py` is the gate: it requires every vCPU online, the
probe's pass and user code entered on every online CPU during the probe
(`OK_SMP_CPUS`) ([SMP_STRESS](qualification/SMP_STRESS.md)). `--allow-up`
checks the tooling before AP start lands and never passes the gate.
The follow-up that lifts the bring-up limits adds to the gate: the kernel's
section evidence (`OK_SMP_KERNEL`, `--smp-sections on|off`), CPU hotplug
cycles during the probe (`--require-hotplug`), the futex atomicity probe
`tests/musl/futex_smp_atomic.c` (`scripts/test_futex_smp_atomic.py`), atomic
virtio completion flags, raised by bottom halves, so they stay correct if a
bottom half runs on another CPU, a poll loop that serves the polling CPU's
interrupts inside a kernel section (where waits run without the kernel lock),
and the ABI 80 kernel SDK.

Follow-up `feat/smp-scaling`, paired with the kernel's (most kernel work off
the big kernel lock): `/sys` (the kernel's CPU tree) mounted after `/dev`,
`chcpu`, the CPU sysfs probe and `--user-hotplug` (cpuN/online cycles during
the stress probe), stress workers for open/stat/rename/unlink, pipes, PTYs
and UDP, a stricter `OK_SMP_KERNEL` parser (every converted family free on
two or more CPUs, never under the lock but as a bail-out, every check
counter 0; `--smp-sections off` is the kernel's `smp_unlocked=n` arm),
virtio-blk/rng request gates and a virtio-net device lock, and the ABI 85
kernel SDK (planned as 84; `feat/net-config` merged first with 84 and the
kernel branch restacked onto 85).

### WT2.2 `feat/getty-login` (M)

`login` and a getty run on a PTY with termios from kernel WT2.2; console login
stops being opt-in once ten profiles pass. Session, foreground group and
SIGHUP-on-hangup tests move from hosted fixtures to guest execution.

Status (`feat/getty-login`, notes in
[GETTY_LOGIN](qualification/GETTY_LOGIN.md), rebased onto main at ABI 82):
okcrt and the SDK headers have the POSIX terminal API (termios, window size,
devpts helpers, job wait macros); `/bin/getty` is the login profile's PID1
console service and runs `login` and `oksh` on `/dev/pts/N`; `oksh` has
bounded job control (`&`, `jobs`, `fg`, `bg`, Stopped/Done reports). Guest execution under single-CPU
QEMU 10.2, debug, kernel main fd8abee SDKs, on all ten profiles: the 20-case
TTY session/job-control probe (`xmake tty-sessions-test`, also in CI on
x86_64, arm32 and ppc), the maintenance-console job runner
(`scripts/test_oksh_jobs.py`; mips and mips64 need kernel
`fix/jobctl-native-stop`, which fixes a dropped SIGSTOP in orphaned groups),
and the login lane (`xmake getty-login-test`: enrollment, the shell leading
its pts session, own job groups, ^C, ^Z with `jobs` and `fg`, `&`, the
stopped-jobs warning, hangup at logout, getty's restart, wrong and right
passwords, an ordinary account and a second boot). Console login is now the
default for the journalled product image (`native_console_login` unset =
auto); acceptance, simplefs, ext4, boot-archive and rescue images keep the
maintenance console, `y` and `n` force either. The hosted models stay beside
the guest tests. Not claimed: physical hardware, SMP, release-mode guests,
BusyBox `ASH_JOB_CONTROL` (decision 0004), and recovery from background jobs
that hold all eight pts pairs after logout. Receipts follow in
ObfuscationEvidence.

### WT2.3 `feat/net-services` (L)

IRQ-driven virtio-net path, `netd` with a DHCP client, DNS resolver replacing the
hosts-only `resolved`, `sntp`, an `ip`-style configuration tool. Exit:
guest-to-host HTTP fetch under loss/reordering on ten profiles.

Status (opened 2026-10-31, paired with kernel `feat/net-core`): the kernel
pairing is done ([NET_PROBE](qualification/NET_PROBE.md)). Admission and the
SDK suites require ABI 79 and refuse 78 and 80. The `net_probe` build gives
the kernel a routed interface (192.0.2.2/24, gateway resolved through ARP,
IPv6 autoconfiguration) and asks for the kernel link probe;
`scripts/test_net_probe.py` runs it on a socket netdev against
`tools/net_probe_peer.py` and passes on all ten profiles, also with ten
percent TCP loss. The UDP fixture peers set the kernel's IPv6 link-control
frames apart. The default image keeps the static link.

Services (`feat/net-services-userland`, kernel main 770b264, ABI 83;
[NET_SERVICES](qualification/NET_SERVICES.md)): `netd` (DHCPv4 client, static
fallback, published state and resolver configuration), `resolve` (hosts
first, then DNS A/AAAA over UDP with timeouts and retries), `sntp`, `ip` and
`fetch` are static musl programs over `lib/netproto`; `xmake
f --net_services_build` stages them in the full and release trees. The HTTP
gate (`scripts/test_net_services.py` on the net-services fixture against
`tools/net_services_peer.py`: DHCP, DNS, SNTP and HTTP servers, loss and
reordering) passes its eight steps on all ten profiles, clean and with 10 %
loss and 10 % reordering: name resolution, a clock step and three fetches
with SHA-256 verification (IPv4, chunked through a CNAME, IPv6). The hosted
protocol tests run the C codecs against the peer's servers. The address was
not DHCP-acquired then: kernel ABI 83 refused UDP port 68 (EACCES),
`SO_BROADCAST` (ENOTSOCK) and limited broadcast (ENETUNREACH) and had no
interface configuration call, so netd fell back to the static configuration.

DHCP-acquired addressing (`feat/net-config`, paired with kernel
`feat/net-config`, module ABI 84; admission refuses 83 and 85): netd binds
0.0.0.0:68 with `SO_BROADCAST`, runs DHCP from 0.0.0.0 on an unconfigured
link, applies the lease through the kernel's interface ioctls (address,
netmask, default route; name servers to `/run/netd/resolv.conf`), renews at
T1/T2, deconfigures an expired or refused lease and falls back to the static
configuration; `ip addr|route|link add|del|set` change the interface. The
DHCP fixture (`net-services-dhcp-fixture-image`) boots with the interface
unconfigured, and `scripts/test_net_services.py --require-dhcp` (with
`--renew`, a unicast renewal at T1) and `--no-dhcp-server` (the static
fallback) gate it. Results and limits: [NET_SERVICES](qualification/NET_SERVICES.md).
The DHCP part of the exit gate is met when kernel `feat/net-config` merges
(kernel `feat/smp-scaling`, which also planned ABI 84, merged second and
restacked onto 85). netd as a supervised service and replacing the okcrt `resolved`
of the console login product belong to WT3.5.

### WT2.4 `fix/mkfs-e2fsprogs` (M)

Replace `tools/mkext4_journalled.py`'s pinned Linux kernel image with e2fsprogs
1.47.2 (`mke2fs`, `tune2fs`, `e2fsck`) and make the journalled image the default
`rootfs-ext4` output once kernel WT2.4 lands. Keep the non-journalled image as
`rootfs-ext4-legacy` for the retained qualification lanes.

Status on `fix/mkfs-e2fsprogs` (paired with kernel `feat/storage-durable`,
module ABI 86 over smp-scaling's 85 and net-config's 84; admission refuses
84, 85 and 87; see [storage](STORAGE.md)):
- `tools/e2fsprogs.py` builds the pinned 1.47.2 host tools from the
  ledger-pinned archive and admits a build only by its manifest hash
  (`--e2fsprogs_build`, `--e2fsprogs_manifest_sha256`); `ports/e2fsprogs`
  records the guest port as planned.
- `rootfs-ext4` is the journalled durable image (has_journal, metadata_csum,
  dir_index; guest metadata applied through debugfs, `e2fsck -fn` checked);
  `rootfs-ext4-legacy` keeps the non-journalled image. No Linux kernel is used.
- Boot mounts journalled disks with the kernel's durable writer;
  `--journal_root=mounted-metadata` keeps the Linux-activated 1 KiB image and
  its bounded provider (still built by `rootfs-ext4-journalled` with the
  pinned Linux image) as a retained lane.
- `scripts/test_durable_ext4.py`: kill/replay rounds on QEMU with an atomic
  prefix check and `e2fsck -fn`; `test_persistent_ext4.py` runs on the
  journalled image.
- Open: the guest e2fsprogs port (configure recipe and guest run) and moving
  the console-login product image off the Linux-activated lane.

### WT2.5 `feat/drivers-as-modules` (M)

Consumes the kernel module loader at planned module ABI 87 (86 is
storage-durable).

Build `drivers/virtio/*` and `drivers/net/*` as relocatable `.okmod` modules
against the module loader from kernel WT2.5; `distro_image` stops linking them
statically. Exit: load / unload / unload-refusal tests on ten profiles.

Consumes kernel `feat/module-loader` (module ABI 87 over main's 86,
storage-durable; display-input moves to 88). GitHub CI's `kernel-sdk` job builds the
kernel's default branch, so this branch's OS CI stays red until the kernel
branch merges. Behavior: `docs/DRIVER_MODULES.md`. Status:

- Landed: the SDK module contract (`module_profile`, module flags,
  `module/exports.txt`) validated by `tools/kernel_sdk.py`, whose `module`
  command packages and checks each module; `virtio-blk`, `virtio-rng` and
  `virtio-net` built as modules (`drivers/virtio/*_module.cpp`, interfaces in
  `drivers/module_interfaces.hpp`) and staged in the boot archive's
  `/lib/modules`; boot glue that loads them through the kernel loader and
  acquires their devices; `distro_image` and the fixture images link no
  driver; debug images unload, reload and refuse to unload `virtio-rng` on its
  real device, and `qemu-distro --require-native` requires it.
- `drivers/net/static_udp*` is a packet model with no device and links into
  no image; it stays a host-tested library, not a module.
- Remaining: unloading the block and NIC modules at run time (the block
  module carries the root and has no exit; the NIC exit refuses while the
  link is up), driver modules for the WT2.6 display and input devices, and a
  user-space unload request.

### WT2.6 `feat/display-input-drivers` (L)

Consumes the kernel display/input UAPI at planned module ABI 88 (87 is the
module loader).

virtio-gpu, virtio-input, ramfb, PS/2 and USB HID drivers move here from the
kernel and are exposed through the display/input UAPI from kernel WT2.6; `seatd`
hands leases to the compositor. Exit: a user-space program allocates a buffer and
presents it; input events reach user space.

Scaffold (merged to main from `feat/display-input-drivers`): `drivers/display/README.md` and
`drivers/input/README.md` record which kernel backends migrate (ramfb, virtio-gpu,
virtio-input, PS/2, USB HID), the contract against the draft `ok/uapi/display.h`
and `input.h`, and the exit gate. Code follows the kernel display mechanism.

Consumes kernel `feat/display-input-uapi` (module ABI 88 over kernel
`feat/module-loader`'s 87, on main's 86 with storage-durable; display/input
UAPI version 1, public UAPI 0.17.0). The kernel SDK
admission requires 88 and refuses 84 to 87 and 89.
Behavior and per-profile device coverage: `docs/DRIVER_MODULES.md`. Status:

- Landed: `virtio-gpu` (three modes), `ramfb`, `virtio-input` (interrupt
  wakeups), `ps2` (keyboard and mouse), `xhci` and `usb-hid` driver modules
  implementing the kernel's scanout and input interfaces; boot glue that
  loads them, binds the HID class driver to the USB host and attaches their
  devices to seat0; `apps/seatprobe` (lease, dumb buffers, draw, present,
  vblank wait, events by blocking read and poll, mode switch, isolation of a
  lease-less child, keyboard and relative input, lease revocation by the rescue
  chord); `scripts/test_display_input.py`, which runs seatprobe in a guest
  and checks QMP screendumps, QMP key and mouse input and the revocation.
  Every profile presents through `virtio-gpu` and reads keys from
  `virtio-input`; ramfb on the seven fw_cfg profiles, PS/2 keyboard and mouse
  on the PC and Malta, USB keyboard and mouse on the six PCI profiles.
- USB root and downstream port hotplug rebinds HID devices on persistent seat nodes. Physical
  node removal needs a kernel detach interface and generation-aware open
  files (see [USB input hotplug](DRIVER_MODULES.md#usb-input-hotplug)).
- SMP: every seat device (display, input, xHCI, USB HID) is acquired by the
  boot glue under the kernel lock, after the Ethernet driver and before the
  code synchronization check; the kernel keeps seat0 under the lock. The
  modules carry no private kernel lock state (the packaging check refuses
  one), and the virtio-input interrupt handler only acknowledges the line.
  The seat0 gate also runs with four CPUs on x86_64, aarch64 and rv64.
- Remaining: USB on the Arm and RISC-V virt boards (the kernel maps no PCIe
  window there), `seatd` handing leases to the compositor (WT3.5),
  and unloading the display/input modules.

## P3

### WT3.1 `feat/shared-musl-loader` (L)

`ld.so`, TLS, `dlopen`, pthread cancellation on ten profiles; fix the MIPS PIC
runtime (`DT_TEXTREL`) and PPC secure-PLT blockers; hosted libstdc++ for
applications.

First increment (`feat/shared-musl-loader` with kernel `feat/shared-loader-support`,
notes in [SHARED_MUSL_LOADER](qualification/SHARED_MUSL_LOADER.md)): the gap
survey against kernel ABI 86; the kernel admits `PT_INTERP` images on ten
profiles and maps shared objects (`PROT_READ|PROT_EXEC`, past-EOF private
pages); `xmake shared-musl-tests-build` builds dynamic guest programs against
a shared musl build; `--shared_musl_build` stages `/usr/lib/libc.so`, the
loader link and the programs in the full profile; `xmake shared-musl-test`
runs them in QEMU. On all ten profiles a dynamically linked program, `dlopen`
with dynamic TLS, threads with deferred cancellation and the
missing-interpreter control pass. The MIPS `DT_TEXTREL` and PPC secure-PLT
blockers are resolved by the retained PIC runtimes (no text relocations, no
W+X loads). Static musl stays the default.
Hosted libstdc++ (`feat/hosted-libstdcxx`, stacked; notes in
[HOSTED_LIBSTDCXX](qualification/HOSTED_LIBSTDCXX.md)): libstdc++-v3 from the
pinned GCC 14.2.0 source against the shared musl, and a C++ guest program
(exceptions, iostream, `std::thread`, futures) on nine profiles as a dynamic
ET_EXEC over musl's `libc.so`. i386 is blocked by the `i386-elf` compiler's
`size_t`/`ptrdiff_t` types; a shared `libstdc++.so` waits for a PIC unwinder
(SysToolchain 0.2.0). Still open: release mode, dynamic BusyBox. The kernel branch takes module ABI 89 over
display-input's 88; this branch (merged with main and
`feat/display-input-drivers`) requires 89 and refuses 84 to 88 and 90.

### WT3.2 `feat/compositor` (XL)

Wayland compositor (libwayland, xdg-shell, wl_shm, pixman software renderer),
seat/session manager, greeter, panel. `modules/system-gui` rendering is disabled
once the compositor reaches the completion marker; renderer tests stay as visual
fixtures. Depends on WT2.6, WT3.1, WT2.2.

Increments (`feat/compositor`; design and next steps in `docs/COMPOSITOR.md`,
results in `docs/qualification/COMPOSITOR.md`). Static linking keeps it
independent of the unmerged WT3.1.

- First (on kernel main 92d4885, module ABI 88): ports `wayland` 1.26.0,
  `wayland-protocols` 1.50 and `pixman` 0.46.4 (pinned, hash-checked, built
  by `tools/build_compositor.py` as static musl libraries; host
  wayland-scanner; libwayland without libffi); `apps/compositor`
  (wl_compositor, wl_shm, wl_output, wl_seat keyboard and pointer,
  xdg_wm_base toplevels, pixman composition); `apps/wlprobe`; the compositor
  fixture image; the hosted model test and the guest gate
  `scripts/test_compositor.py`, 10/10. The Linux personality lacked seat0,
  epoll, eventfd, flock, mremap and other calls, bridged by a native
  `seatbridge` and user-space shims.
- Second (paired with kernel `feat/linux-desktop-abi`, module ABI 90 over
  shared-loader-support's 89; this branch requires 90 and refuses 84 to 89
  and 91): the compositor holds the seat0 lease
  itself (`apps/compositor/backend_seat0.c`) and runs on the kernel's epoll,
  eventfd, flock and mremap; `seatbridge`, `lib/epoll-shim` and two
  libwayland patches are gone; `apps/wlgrow` grows an unsealed wl_shm pool.
- Third (`feat/compositor-2`, paired with kernel `feat/linux-desktop-abi-2`,
  inside the same module ABI 90): damage tracking, a software cursor plane and
  `wl_pointer.set_cursor`, `xdg_popup`, `wl_subcompositor`, server-side
  decorations with interactive move and resize, an XKB keymap (port
  `libxkbcommon` 1.7.0 and a staged `xkeyboard-config` 2.43 subset), key
  repeat on a timerfd in the clients, and libwayland's timerfd and signalfd
  sources in the compositor; the guest gate checks each feature.
- Fourth (`feat/desktop-session`, kernel module ABI 97, UAPI 0.19.0;
  [DESKTOP_SESSION](plans/DESKTOP_SESSION.md), results in
  [qualification/DESKTOP_SESSION](qualification/DESKTOP_SESSION.md)): the
  greeter, the panel, sessions over `seatd` and `sessiond`, input methods, the
  clipboard, absolute pointers, wallpapers. The distribution's graphical image
  boots into it and no longer ships the prelinked `modules/system-gui`
  desktop, which stays as a renderer fixture. Not yet: shared libraries.

### WT3.3 `feat/desktop-apps` (L)

Terminal (PTY), Files, Editor, Settings, Tasks, Logs as separate processes;
toolkit; FreeType + HarfBuzz with UTF-8/CJK text. Exit: the novice workflow
(login, network, copy, save, reopen, lock, shut down) passes scripted.

- First increment (`feat/desktop-apps`, on `feat/compositor`;
  docs/DESKTOP_APPS.md, docs/qualification/DESKTOP_APPS.md): the okgui
  toolkit (label, button, entry, list, scroll view, menu; focus and pointer),
  FreeType 2.14.3 and HarfBuzz 15.1.0 with subset Noto Sans / Noto Sans Mono
  CJK SC (decision 0006), `wlterm` (PTY, BusyBox `sh`, VT100/xterm subset,
  double-width cells) and `wledit` (durable save) as static musl clients.
  Guest gate on the journalled ext4 root: terminal command output and CJK
  cells, editor save/reopen across a power cut, every frame equal to the
  hosted reference renderer.
- Second increment: `wlfiles` (browse, open in wledit, copy, rename,
  delete, mkdir on the durable root), `wllogs` (kernel log when readable,
  logd's decoded service log, files; follow mode) and the display-name
  registry (docs/NAMING.md, decision 0007) with `desktop-settings`; guest
  gate on ten profiles with kernel `fix/ext4-names-and-sockets` (57-byte
  names and a compositor socket on ext4).
- Third increment: the 朱印夜墨 look from one theme header
  (docs/design/ART_DIRECTION.md, decision 0008), client chrome with focus,
  and `wlsettings`; the gate locks the look by digest and theme pixels on
  ten profiles.
- Fourth increment (decision 0009): plain names by default, fun names
  opt-in in Settings, proper names only for platform technology (纯血,
  混血层; 马良 reserved); guest gate on ten profiles.
- Fifth increment (decision 0010): root names after HarmonyOS (葫芦 / LArk
  for Ark: 葫芦UI / LArkUI, 葫芦编译器 / LArk Compiler; 哄蒙内核 /
  Obfuscation Kernel); no HarmonyOS counterpart, no name, so the desktop is
  just 桌面 / Desktop. With it, an okgui leak LeakSanitizer found (a frame
  callback pending when a window closes); guest gate on ten profiles.
- Sixth increment (`feat/ds-clipboard`): text selection, the clipboard and
  undo in okgui, wledit and wlterm over `wl_data_device` in the compositor,
  and `wltasks` over the kernel's `/proc`; guest gate
  `scripts/test_desktop_clipboard.py`.
- Remaining: a serif CJK title face; a kernel log read interface
  (kernel); shared libraries once WT3.1 merges.
- Exit reached on `feat/desktop-session`: `scripts/test_desktop_workflow.py`
  runs login, network, copy, save, reopen, lock and shut down
  ([results](qualification/DESKTOP_SESSION.md)).

### WT3.4 `feat/packages-installer` (L)

Package format and repository, installer and recovery image, update rollback.

Status (`feat/packages-installer`, kernel main ddd5c61 SDK, module ABI 86, then
kernel main 92d4885, module ABI 88; no kernel change; design [PACKAGES](PACKAGES.md), decision 0005, results
[qualification/PACKAGES](qualification/PACKAGES.md)):
- `OKPKG 1` packages (text manifest with per-file SHA-256, then the payload)
  in local repositories whose `INDEX` is Ed25519-signed and carries a serial
  (replays of older indexes are refused); `tools/okpkg.py` is the host
  reference and signer, `lib/okpkg` the C parser and verifier.
- `pkg` (static musl, `apps/pkg`) unpacks store packages under
  `/var/pkg/store/NAME/VERSION`, switches versions by renaming the `cur`
  symlink inside a recorded transaction, keeps `prev` for `rollback`, and
  `recover` rolls an interrupted switch back or forward; `--packages_build`
  stages pkg, its key and the gate repositories (`tools/build_packages.py`).
- `recovery_image` (`OS_RECOVERY_TARGET`) boots the rescue tree with pkg and a
  signed recovery repository and mounts the disk at `/target`; `pkg
  bootstrap` lays the base system package down on an empty journalled
  volume, which the ordinary kernel then boots.
- Exit evidence (OS d8fb9cc, QEMU 10.2 TCG, debug): on all ten profiles the
  package gate (install from a local repository onto the durable root, a
  power cut, upgrade, rollback, refused tampered and replayed indexes, and
  recovery of switches interrupted before and after the commit point; six
  boots, `e2fsck -fn` clean after each) and the installer gate (recovery
  image bootstrap onto a blank volume, then the ordinary kernel boots the
  installed root) pass; hosted model tests 19/19.
- Round 2 (kernel main 92d4885, module ABI 88, after merging OS main and
  `feat/display-input-drivers`): the guest e2fsprogs port (`ports/e2fsprogs`,
  mke2fs and e2fsck on ten profiles) lets the recovery image format a zeroed
  disk itself (`/disk/vda`, `pkg format`); halt seals the recovery image's
  `/target` and flushes its raw disk, so every installer boot ends with a
  clean halt; oksh finds installed commands in `/usr/pkg/bin`. Exit evidence
  at e09c79b: the package gate (6 boots) and the guest-format installer gate
  (3 boots, clean halts) pass on all ten profiles; hosted 20/20 and the OS
  hosted suite module by module.
- Package delivery adds a required signed seed to the desktop product,
  HTTP refresh from an operator-selected origin and a separate signing
  step with public-key rotation. The hosted cut and contention models are
  described in [qualification/PACKAGES](qualification/PACKAGES.md).
  The earlier guest results above cover the local repositories only.
- Remaining work includes guest qualification of downloads and recovery,
  hosting and release key custody, dependencies, configuration outside the
  store, partitioning, a run-time mount after formatting (installing takes
  a reboot), and why a used UDP socket
  keeps the kernel's halt refused on ppc and loongarch64 (avoided by
  `pkg format`; see the qualification note).

### WT3.5 `feat/services-complete` (M)

`devd`, `seatd`, `sessiond`, `netd` integration; log rotation; generic shutdown
backends (ACPI, PSCI, SBI, board) on ten profiles replacing the x86_64-only
PC/8042 and PIIX4 backends.

Status (`feat/services-complete`, validated on kernel main 92d4885 at module
ABI 88; with kernel `feat/platform-power` it requires module ABI 91 over
linux-desktop-abi's 90 and refuses 84 to 90 and 92; results and kernel gaps in
[SERVICES_COMPLETE](qualification/SERVICES_COMPLETE.md)):

- Shutdown backends (round 1, kernel main): blocked on the kernel. The final power action is the
  kernel's (`ok::arch::TerminalBackend`, compiled in; no module hook), and
  only x86_64 has opt-in PC/8042 and PIIX4 backends. The OS gate
  `scripts/test_power_actions.py` passes poweroff (QEMU exit 0) and reboot
  (second boot of the same disk) with those opt-ins and, on every profile
  without a backend, shows the clean EOPNOTSUPP refusal and a sealed root.
  The per-profile mechanisms and missing kernel primitives are listed in
  the qualification note.
- `seatd` (seat0 lease broker with forced revocation), `sessiond` (sessions
  bound to kernel session IDs, runtime directories, seat activation through
  seatd) and their clients: [SEAT_SESSION](SEAT_SESSION.md), including the
  compositor's client contract.
- `devd` (device inventory with hot changes by rescan, `/dev` policy with
  recorded results): [DEVICE_MANAGER](DEVICE_MANAGER.md).
- netd under PID1 in the net-services fixture (`--net_services_supervised`,
  `config/services-net.conf`), restart through PID1 re-acquiring the lease.
- logd rotation generations (`/etc/logd.conf`); qualified on the retained
  mounted-metadata lane, because the durable writer does not implement
  `OK_SYS_SYNC_PERSISTENT`, so logd cannot start on the default root.
- Round 2 (kernel branches from main 92d4885, unmerged): `fix/module-load-credentials`
  (load_module needs an effective root), `fix/durable-persistent-sync`
  (persistent sync on the durable root: the logd gate passes 10/10 on the
  default root) and `feat/platform-power` (power-off and reset on all ten
  profiles: the power gate passes 10/10, QEMU exiting by itself and reboot
  booting the same disk); `tools/kernel_sdk.py` admits the backend names.
- Round 3 (`feat/ds-services`, paired with the kernel branch of that name): the
  graphical session of [DESKTOP_CONTRACT](plans/DESKTOP_CONTRACT.md).
  `sessiond` checks passwords in a child, starts the greeter and the desktop
  with their credentials, locks, ends and shuts down; the console login
  registers its session; the seat nodes belong to the `display` user; the
  account stores have a writer lock; `config/services-desktop.conf` and
  `xmake -b rootfs-desktop`. Gate: `scripts/test_desktop_services.py`.
- Remaining: netd and the resolver in the console-login product manifest,
  per-service output collection, the seat0 broker revoke and lease query, the
  devd event channel.

## P4

M10 ext4 feature matrix, M11 physical reference machines, M12 ledger closure and
release media. Each opens its own worktree; none closes a milestone gate without
the evidence described in `plans/README.md` section 8.
