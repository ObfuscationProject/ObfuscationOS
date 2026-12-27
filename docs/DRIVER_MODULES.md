# Driver modules

The distribution's device drivers are native kernel modules (WT2.5): ELF
relocatable objects built against the exported Kernel SDK, carried in the boot
archive and loaded at boot through the kernel's module loader
(`ObfuscationKernel/docs/modules/native-module-loader.md`). No driver is linked
into `distro_image` or the fixture images.

## Build

| Module | Sources | Device | Interface |
| --- | --- | --- | --- |
| `virtio-blk` | `drivers/virtio/block.cpp`, `block_module.cpp` | `virtio-blk0` (block) | `os.driver.block.v2` |
| `virtio-rng` | `drivers/virtio/rng.cpp`, `rng_module.cpp` | `virtio-rng0` (entropy) | `os.driver.entropy.v2` |
| `virtio-net` | `drivers/virtio/net.cpp`, `net_module.cpp` | `virtio-net0` (network) | `os.driver.ethernet.v4` |
| `virtio-gpu` | `drivers/display/virtio_gpu.cpp` | `virtio-gpu0` (display) | `ok.display.scanout.v1` |
| `ramfb` | `drivers/display/ramfb.cpp` | `ramfb0` (display) | `ok.display.scanout.v1` |
| `virtio-input` | `drivers/input/virtio_input.cpp` | `virtio-input0` to `virtio-input3` (input) | `ok.input.device.v2` |
| `ps2` | `drivers/input/ps2.cpp` | `ps2-keyboard0`, `ps2-mouse0` (input) | `ok.input.device.v2` |
| `xhci` | `drivers/usb/xhci.cpp` | `xhci0` (generic) | `os.usb.host.v2` |
| `usb-hid` | `drivers/usb/usb_hid.cpp` | `usb-hid` (generic); then `usb-keyboard0`, `usb-mouse0`, `usb-tablet0` (input) | `os.usb.class-driver.v1`; `ok.input.device.v2` |
| `files-fixture` (test) | `drivers/test/files_fixture.cpp` | `/dev/okfixture/files0` (character device) | module files (`files_fixture.h`); staged only in the module-files fixture image |

`module-<name>` object targets compile the sources with the SDK manifest's
`cxxflags`, `module_cxxflags` and `defines` (and `OS_VIRTIO_POLLING` when
configured). `driver-modules` calls `tools/kernel_sdk.py module`, which merges
each object set with `<triple>-ld -r` and the manifest's `module_ldflags`,
strips debug information, and refuses the module unless its `.ok_module`
descriptor carries the expected name and the SDK's ABI and every undefined
symbol is in the SDK's `module/exports.txt`. A driver that needs a kernel
function the kernel does not export fails here, at build time, not at boot.
The SMP desktop drivers require the matching kernel SDK even while the
module ABI remains 100. SDK admission checks the headers and exports for
`ok::arch::pci_config_read`, `pci_config_write`, `pci_config_update` and
`ok::display::settle_rescue_console` on every profile. Packaging checks
the exact linkage names emitted for that profile. Rebuild all modules
together with the matching SDK.

Since module ABI 94 (ObfuscationKernel `feat/gpu-k1`) the SDK also exports
the kernel memory, kernel mapping and blocking-context services
(`native_module_*`), and the kernel resolves an import from another module
when the importing module names it with `OK_MODULE_REQUIRES`. Packaging still
checks every undefined symbol against `module/exports.txt` alone, so no driver
here imports from another module yet.

Since module ABI 95 (ObfuscationKernel `feat/gpu-k2`, GPU plan stage K2,
kernel `docs/modules/module-files.md`) the SDK also exports module files:
character device regions with `/dev` nodes (the DRM major 226 is free for
them), copies from and to the calling process, anonymous file descriptors
and the sysfs description of a module device. The display UAPI is version 2
(public UAPI 0.18.0): `/dev/displayN` moved from 226:N to 240:N
(`OK_DISPLAY_NODE_MAJOR`); the seat0 records and requests did not change, so
the compositor, `seatprobe` and `devd` need only the rebuild (they compare
`OK_DISPLAY_UAPI_VERSION` at compile time and name nodes by path).

Since module ABI 96 (ObfuscationKernel `feat/gpu-k2-mmap`, GPU plan stage K2
row 15) a module file can back user mappings: `ModuleFileOperations` gains
`mmap`, `fault`, `map_open` and `map_close` and the SDK exports
`native_module_unmap_mapping_range`. Public UAPI stays 0.18.0. The module
files gate (`scripts/test_module_files.py --require-mmap`) exercises them with
the files-fixture module. In the same unreleased ABI 96 (ObfuscationKernel
`feat/gpu-k2-signals`) signals end a module call's interruptible waits and a
module's `module_restart_syscall` (`-ERESTARTSYS`) restarts the call under
`SA_RESTART` or fails it with `EINTR` (`OK_MODULE_FILE_SIGNALS`); the gate's
`--require-signals` exercises them.

Module ABI 97 (ObfuscationKernel `fix/ds-base`) changes the layout of the RAM
namespace (`RamNode`, `VirtualFileSystem`, `Kernel`): 512 nodes instead of
128, ENOSPC instead of ENOMEM when they run out, and `statfs` on RAM
filesystems. A boot archive may hold at most 256 entries; `tools/mkarchive.py`
refuses more at build time and the kernel at boot. Modules need only the
rebuild.

The same ABI 97, with public UAPI 0.19.0 (ObfuscationKernel
`feat/ds-abs-input`), adds the virtual `InputDevice::axis(code)` (the range of
an absolute axis; the default refuses) and `OK_INPUT_IOC_GET_AXIS` for user
space.

Module ABI 98 (ObfuscationKernel `fix/ds-followups-2`) changes the layout of
`SchedulerState` (the UNIX listen backlog grows to 16) and adds the second PCI
driver window on i386 and x86_64, which the VirtIO drivers take when another
device covers the first. Modules need only the rebuild.

Module ABI 99, with public UAPI 0.20.0 (ObfuscationKernel
`feat/native-windows`), adds the kernel's window service: `ok/uapi/window.h`
and the node `/dev/windows`, a module file that belongs to the kernel itself.
The module file and module memory tables gain one slot for the kernel, which
changes their layout. No module may register character device 10:243. Modules
need only the rebuild.

Module ABI 100 (ObfuscationKernel `fix/linux-write-and-net`) changes the layout
of `ProcessResources` (stack and open-file limits, a main stack that grows).
`native_module_user_range` now brings in pages the caller has not written yet,
so a module must hold no spin lock across it. Modules need only the rebuild.

The drivers take kernel locks since smp-scaling (the `block_request` gates and
the `device` locks), whose header-inline code keeps state in inline variables
(`ok::smp::lock_debug_cpus`, `check_cpus`, `spin_service` and others). Each
module object defines its own weak or unique copy; the kernel loader binds
those copies to the kernel's definitions when the kernel exports them, so a
driver's lock holds join the kernel's order checks and its serving gates serve
interrupts. Packaging therefore also refuses a module that defines an `ok::`
vague-linkage object (`nm` type `V` or `u`) missing from `module/exports.txt`:
such a copy would stay private to the module.

The rescue tree stages the modules in `/lib/modules`, so the default boot
archive and every fixture archive built from that tree carry them. SimpleFS
images omit them.

## Interfaces

`drivers/module_interfaces.hpp` declares the interfaces the modules publish and
the boot glue consumes (`EntropyDriver`, `BlockDriver`, `EthernetDriver`).
The display and input modules implement the kernel's own driver interfaces
(`ok/display/device.hpp`, WT2.6) because the kernel, not the boot glue, calls
them; the glue only attaches their devices to seat0.
Both sides compile against the same SDK and these declarations; the kernel only
transports the object pointer and checks the interface name. They are virtual:
this is a runtime device boundary.

## Boot

1. The kernel mounts the boot archive as the root.
2. `ok_boot_filesystem` first calls `os::boot::preload_driver_modules()`: each
   module is loaded from `/lib/modules/<name>.okmod` and reported as
   `OK_DRIVER_MODULE name=<name> state=loaded|absent|failed`. A module whose
   init reports a missing device (`not_found`, `unsupported`) is unloaded by the
   kernel and reported `absent`; any other failure stops the boot. Preload then
   waits (bounded) until every online CPU has synchronized with the new module
   code (`arch::published_code_pending()`; on x86_64, aarch64 and rv64 the
   kernel's publication IPI makes the other CPUs synchronize) and reports
   `OK_DRIVER_MODULE code_sync=pass|fail online_cpus=<n>`.
   Preload also acquires the network device: its first user is a UDP or TCP
   call, which runs without the kernel lock, while the loader's device table
   is kernel-lock state (`check_bkl("module.acquire_device")`). Every driver
   is therefore acquired at boot under the lock, and the seams the free paths
   call (`block_driver()`, `entropy_driver()`, `ethernet_driver()`,
   `acquire_ethernet_driver()` after boot) only read the cached slot.
3. Storage mounts the root on the cached block device. The entropy glue
   publishes the original source to POSIX after a successful probe.
   `DistributionRuntime` starts networking on the cached Ethernet device.
   The loader retains these references through seal. Only a known absence
   can leave an optional slot empty. A failed acquisition blocks shutdown.
4. Debug images (kernel test points) also exercise the lifecycle on the real
   entropy device during preload: unload `virtio-rng` (its exit resets the
   device; the module's frames return), load it again (a fresh probe in fresh
   memory), and after the entropy glue holds the device, require the unload to
   be refused. The result is
   `OK_DRIVER_MODULE name=virtio-rng load=pass unload=pass reload=pass unload_refusal=pass`.

`scripts/qemu_distro.py --require-native` (`xmake qemu-distro --require-native`)
requires `virtio-blk` and `virtio-net` loaded, `virtio-rng` loaded or absent,
and on a debug kernel the virtio-rng cycle line; any `state=failed` or `=fail`
field fails the run.

## Display and input (WT2.6)

After the three Virtio drivers, `preload_driver_modules` loads `virtio-gpu`,
`ramfb`, `virtio-input`, `ps2`, `xhci` and `usb-hid` (a failure is reported
`state=failed` but does not stop the boot), binds the HID class driver to the
xHCI host (`OK_USB host=xhci0 devices=N hid=bound`), and attaches
`virtio-gpu0`, `ramfb0`, `virtio-input0` to `virtio-input3`, `ps2-keyboard0`,
`ps2-mouse0`, `usb-keyboard0`, `usb-mouse0` and `usb-tablet0` to the kernel's
seat0 in that order (seat0 holds eight input devices; a ninth is refused and
reported), printing `OK_SEAT_DEVICE name=<device> node=<node>`. The attach order
numbers `/dev/displayN` and `/dev/input/eventN`. User space reaches the
devices only through the kernel UAPI (`ok/uapi/display.h`, `ok/uapi/input.h`;
kernel `docs/modules/display-input.md`): seat lease, dumb buffers, modes,
present, vblank, poll and blocking reads, input events, the rescue chord.
`apps/seatprobe` is the minimal client.

- `virtio-gpu`: 2D, control queue polled; modes 640x480, 800x600 and
  1024x768 over module memory (a host resource per mode, switched in place);
  it starts in the largest that fits the host's display (QEMU `xres=`,
  `yres=`), or in the first when the host names none;
  `set_scanout` on activate, transfer and flush per present, scanout
  disabled on deactivate. No hardware vblank. A two-second command timeout
  or clock failure after submission retires the queue, including for lease
  cleanup. The framebuffer is inaccessible until activation resets the
  same transport and recreates the queue and resource in the selected mode.
  GPU and input queues use module-charged coherent DMA memory. Failed
  initialization or unload releases it only after observing status zero.
  A stuck reset leaves the charge in place so the loader retains the image.
  A GPU awaiting reset completion advertises no modes, allowing another
  display to be selected until the device reports status zero. If a rebuild
  fails before its first successful flush, ordinary selection skips the GPU
  for 30 monotonic seconds so ramfb can take over. A retained handle can
  retry activation directly. A successful flush restores normal selection.
- `ramfb`: fw_cfg `etc/ramfb` (PC I/O ports; Arm, RISC-V and LoongArch virt
  MMIO); activate points the firmware at the module's 640x480 framebuffer.
  The kernel rescue console scans out through the same device and points it
  back when the lease ends or is revoked. Before activation, the driver
  calls `settle_rescue_console(false)` under the kernel lock. A busy platform
  descriptor blocks the new write until a later present can retry.
  Capability also refuses a busy platform descriptor. After the kernel
  has excluded remaining leases, final preflight defers platform busy to
  the bounded wait in stop. Both checks still refuse
  the module's own outstanding DMA. Stop and unload ask the kernel to finish
  or retry the platform transfer, even after a GPU-only lease. A descriptor
  still busy at the bound blocks retirement. A firmware refusal releases
  the platform descriptor and permits the module's own rescue write.
  After any successful activation the module must complete that write
  before stop or unload, even after lease release. A failed final write
  prevents seal and schedules no timer. The driver orders the DMA request
  before the doorbell and waits up to one monotonic second. A timed-out
  descriptor stays unavailable until the firmware releases it. A module
  timer checks abandoned writes and restores the boot firmware record
  after a late success, blocking activation until restoration completes.
  This requires a running monotonic clock. If it fails after submission,
  the kernel timer clock stays at zero and a positive deadline never fires.
  The paired Kernel SDK needs a scanout service callback even with no lease
  and no clock. Run one bounded poll per service pass under the device
  lifetime lock, serialize it with activation and withdrawal, and retire
  the timer path when switching to that hook. Keep both DMA buffers pinned
  until a late write and any rescue write have completed. The hosted ramfb
  model supplies those passes explicitly. It cannot establish liveness.
- `virtio-input`: up to four Virtio input devices that nobody has claimed;
  the kernel rescue console keeps the first keyboard and mouse of a virt
  board (a claimed device has a nonzero status). Events are evdev numbered
  and pass through. The event queue has 64 buffers (QEMU's queue size) and
  QEMU drops an event that finds no posted buffer, so completed buffers are
  reposted as soon as their events arrive. A bottom half acknowledges its
  own device, harvests under the queue lock and reports only newly staged
  records through its input binding after unlocking. Even dropped events
  return their descriptors. Polling, activation and the post-enable harvest
  post no IRQ records. The driver rechecks completions after enabling
  notifications. The same device lock excludes the interrupt handler while
  acquisition discards old completions and staged input. An event that finds
  the staging ring full is dropped and counted; the buffer is still reposted
  (`virtio_input_queue.hpp`, hosted test
  `tests/drivers/virtio_input_queue_tests.cpp`). A device with absolute
  axes (`virtio-tablet`) reports each axis's range from its configuration
  space (`VIRTIO_INPUT_CFG_ABS_INFO`), which user space reads with
  `OK_INPUT_IOC_GET_AXIS`.

  `scripts/test_input_burst.py` (guest) sends 100 key events to a seat0
  client that spins between reads (`seatprobe --input-burst`). The harness
  accepts 1 to 1638 letter events and checks the sequence length against
  the guest's key count before comparing delivery. The current
  seat queue holds 512 records per device, enough for 100 keys with their
  SYN reports. See `docs/qualification/VIRTIO_INPUT_QUEUE.md` for the earlier
  64-record queue and the ten-profile burst results.
- `ps2` exposes `ps2-keyboard0` and `ps2-mouse0`. On PCs both IRQs share
  the rescue lines across leases. Either handler can pump both devices and
  report their surviving records separately. The first user borrows the
  existing stream, preserving IRQ enables and three- or four-byte framing.
  The last user returns it without draining the FIFO. Failed binding keeps
  polling available. Malta uses polling and three-byte packets.

  Both PS/2 and virtio-input report staging loss in the input stream as
  SYN_DROPPED (type 0, code 3). Its value is the cumulative driver drop
  count for the device, including discarded backlog. Both discard staged
  records preceding the loss and follow the marker with releases of both
  Ctrl and Alt keys so the kernel rescue chord forgets its modifiers.
  The burst probe reports the last observed `driver_dropped` alongside
  seat0's `dropped`. Only letter presses and releases count toward the burst.
  The `recovery` field counts Ctrl and Alt releases separately for that
  device. The workload injects none. A seat overflow can discard a marker.
  Neither counter measures events lost inside hardware.
- `xhci`: polled xHCI host for qemu-xhci on the PCI profiles: controller
  reset, command and event rings, root-port reset, a slot per device,
  descriptors, SET_CONFIGURATION; root-hub devices only; publishes
  `os.usb.host.v2` (`drivers/usb/usb.hpp`). `drivers/pci/pci.hpp` is its PCI
  helper. All Virtio PCI transports and xHCI access configuration space
  through `drivers/pci/config.hpp`. The kernel serializes each access across
  modules, including IRQ retries. Command changes use one masked update
  that preserves latched status. Bus mastering starts only after the module
  charges coherent memory for the rings and contexts. If halt or reset
  times out, mastering stays disabled even when the saved firmware
  command enabled it. Clean probe failures restore that bit too.
  Startup and publication failures require halt and reset before release.
  An unconfirmed reset retains the allocation and pins the image.
  Boot remembers the first failed probe and only a missing device
  qualifies as absence.
  PREPARE checks the controller through MMIO. PCI ownership checks wait
  for drained preflight so live requests can use the configuration ports.
- `usb-hid`: the boot keyboard and boot mouse class driver, bound to the
  host by the boot glue (modules cannot import from each other through the
  SDK export list); publishes `usb-keyboard0` and `usb-mouse0`. A HID device
  that is neither but whose report descriptor describes a pointer with
  absolute X and Y (`usb-tablet`) is `usb-tablet0`: `drivers/usb/hid_report.hpp`
  parses the descriptor (field offsets, sizes, logical ranges, buttons,
  wheel) and refuses what it cannot represent; its hosted model test is
  `tests/drivers/hid_report_tests.cpp` (`tests/tools/test_hid_report.py`).

Device coverage per profile in QEMU (`scripts/test_display_input.py` adds a
`virtio-gpu`, a seat keyboard bound to the GPU console and, on the PCI
profiles, a second unused GPU console, `qemu-xhci`, `usb-kbd` bound to that
console and `usb-mouse`, to the usual `qemu_distro.py` machine; scope=hardware
means emulated devices):

| Profile | Machine | Displays the client presents on | Input devices it reads |
| --- | --- | --- | --- |
| i386, x86_64 | pc | `virtio-gpu0` (virtio-gpu-pci, 3 modes), `ramfb0` | `virtio-input0`, `ps2-keyboard0`, `ps2-mouse0` (i8042, lent by the kernel), `usb-keyboard0`, `usb-mouse0` |
| aarch64, arm32 | virt | `virtio-gpu0` (virtio-gpu-device, 3 modes), `ramfb0` | `virtio-input0` (the kernel keeps the first keyboard and mouse) |
| rv64, rv32 | virt | `virtio-gpu0` (virtio-gpu-device, 3 modes), `ramfb0` | `virtio-input0` (the kernel keeps the first keyboard and mouse) |
| loongarch64 | virt | `virtio-gpu0` (virtio-gpu-pci, 3 modes), `ramfb0` | `virtio-input0`, `usb-keyboard0`, `usb-mouse0` |
| mips, mips64 | malta | `virtio-gpu0` (virtio-gpu-pci, 3 modes); no fw_cfg, so no ramfb | `virtio-input0`, `ps2-keyboard0`, `ps2-mouse0` (Malta i8042), `usb-keyboard0`, `usb-mouse0` |
| ppc | ppce500 (`--native-profile`) | `virtio-gpu0` (virtio-gpu-pci, 3 modes); no fw_cfg, so no ramfb | `virtio-input0`, `usb-keyboard0`, `usb-mouse0`; no i8042 |

Not covered, and why: ramfb needs fw_cfg, which Malta and ppce500 lack;
ppce500 has no i8042. USB is not covered on aarch64, arm32, rv64 and rv32:
QEMU can attach a qemu-xhci to their PCIe host, but the kernel maps no PCIe
ECAM or memory window on those boards (aarch64 maps only the low 256 MiB of
platform MMIO) and the distribution's drivers there use virtio-mmio; that
needs a kernel mapping change first.

`scripts/test_display_input.py` runs `seatprobe` on the serial shell and
requires, per profile: the client presenting on every expected display with
`present=pass vblank=pass event=pass blocking_read=pass poll=pass`, the
switch of virtio-gpu0 to 800x600 (`mode_set=pass`), the isolation line (a
child without the lease is refused the lease, presenting and the parent's
buffer, and sees POLLERR), a QMP screendump of each display showing the
pattern's four quadrant colours at the expected size, KEY_A (30) read with a
blocking read from the seat keyboard, and through poll: KEY_B (48) and a
motion from the PS/2 keyboard and mouse where there is an i8042, KEY_C (46)
and a motion from the USB keyboard and mouse on the PCI profiles. Finally
the rescue chord (Ctrl+Alt+Backspace) on the seat keyboard: the kernel
reports `OK_SEAT_REVOKE ... rescue_input=returned`, the client's blocked
read returns `LEASE_REVOKED` and presenting is refused, and ramfb shows the
rescue console again. With `--smp N` (x86_64, aarch64 and rv64, which start
secondary CPUs) the guest has N CPUs and the test also requires
`OK_DRIVER_MODULE code_sync=pass online_cpus=N` and every counter of the
`OK_SMP_KERNEL_CHECKS` report seatprobe's exit prints at 0 (`bkl_asserts`,
`lock_violations` and `poll_audit_ready` included): the kernel keeps seat0
under its big lock and the display, input and seat descriptor calls bail
out to it.

## Module files gate (GPU plan K2)

The kernel's module files (ObfuscationKernel `docs/modules/module-files.md`:
character devices, user copies, anonymous files, and later driver-backed
mappings) are what the Linux DRM drivers will serve user processes through.
`scripts/test_module_files.py` proves them from real user processes in a
booted guest, in both personalities, before any DRM code exists.

- `files-fixture` (`drivers/test/files_fixture.cpp`, requests in
  `drivers/test/files_fixture.h`) is a test module. `driver-modules` builds
  and checks it with the drivers on every profile, but no rescue, product or
  other fixture tree stages it. It registers a dynamic major (254 down to
  234; never 226, which DRM takes) with the node `/dev/okfixture/files0` and
  per-open state, and answers ioctls that copy a struct in and out (a bad
  pointer is `EFAULT`), make an anonymous file and install it in the caller,
  get a file back from a descriptor (fget) and report whether it is the
  anonymous kind, arm a delayed work item that fills the open's buffer and
  calls `native_module_file_wake` from a worker task, and copy out its
  counters (opens, releases, anonymous creates and releases, ioctls, reads,
  `EAGAIN`s, polls, wakes, and the mapping counters). `read` returns
  `-EAGAIN` while empty, so the kernel parks a blocking reader until the
  module's wake; `poll` reports `POLLIN` while filled.
- Driver-backed mappings (GPU plan row 15) are compiled only when the SDK's
  `ok/core/module_files.hpp` defines `OK_MODULE_FILE_MAPPINGS`: a two-page
  buffer object (`native_module_allocate_pages`, order 1) holding a pattern,
  `mmap` at a fake offset (`MAP_SHARED` only; the offset selects the first
  object page), `fault` answering each page's frame
  (`native_module_page_of` for the tail page, cached), `map_open` and
  `map_close` counted, and an evict request that moves the buffer as TTM
  does: under the object's module mutex it calls
  `native_module_unmap_mapping_range` for the whole object, writes the next
  pattern into a second page run and makes that run current, so a
  translation that survived the zap on any CPU would show the previous
  pattern (`fault` takes the same mutex, a DRM driver's reservation lock).
  Against an SDK without them the mapping requests are `ENODEV`.
- Signals are compiled only when the SDK defines `OK_MODULE_FILE_SIGNALS`
  (else those requests are `ENOTTY`): `OK_FILES_FIXTURE_WAIT_COMPLETE` waits
  interruptibly in place for a per-open completion that
  `OK_FILES_FIXTURE_ARM_COMPLETE` has a delayed work item give, and returns
  `module_restart_syscall` when a signal ends the wait;
  `OK_FILES_FIXTURE_LOCK_MUTEX` locks a module mutex interruptibly (`-EINTR`
  when a signal ends it, as Linux's `mutex_lock_interruptible`) while
  `OK_FILES_FIXTURE_HOLD_MUTEX` has a work item of a second ordered queue hold
  it. The counters add `signals_built`, `waits`, `waiting`, `interrupted` and
  `held`.
- `write` stores what it is given at `position % 16` of a per-open scratch
  and records the position, and `read` records its position too
  (`OK_FILES_FIXTURE_SCRATCH`), for positioned and vector I/O.
- `tests/native/module_files_probe.c` is one probe source built twice: the
  okcrt build `/bin/module-files-native` (native personality; the native ABI
  has no epoll and okcrt no threads, so those fields read `n/a`) and the
  static musl build `/bin/module-files-musl` (Linux personality). Each opens
  the node, checks it is a character device (musl: with a dynamic major),
  ioctls with real user copies and two bad pointers, reads non-blocking
  (`EAGAIN`) and blocking (woken by the module after 60 ms, not earlier),
  polls (musl also epolls) before and after the module fills the buffer,
  makes an anonymous file (close-on-exec), checks it with fget directly and
  through `dup`, passes it by `SCM_RIGHTS` over a socket pair to a forked
  child that checks it with fget and its own ioctl, maps the buffer object
  when the kernel allows it (pattern, a store the module sees, private
  mappings refused, evict and refault, fork, a mapping of the second page
  alone, `munmap`, exit with a mapping alive, each checked against the
  `map_open`/`map_close`/fault counters; the musl probe also has three
  threads read the mapping while the evicting thread moves the buffer 24
  times, and no read may see a generation older than the last evict that
  returned), checks positioned and vector I/O (`pwrite` and `pread` reach the
  module with their offset, a blocking `pread` is woken by the module,
  `writev` makes one write per segment with the position advancing, `readv`
  returns what its first segment read), `lseek` (0, `EINVAL` for a bad
  whence) and `fstat` of an anonymous file (mode 0600 with no file type, and
  for musl the shared inode), signals (a forked signaller child watches the
  module's counters so its signal lands inside the call; musl: a parked
  blocking read and the in-place completion wait interrupted by a caught
  `SIGUSR1`, `EINTR` without `SA_RESTART`, with it the call restarts and
  completes with the byte or completion the signaller gives once the
  restarted call waits again; the interruptible mutex `EINTR` even with
  `SA_RESTART`; `SIGTERM` ending a child inside the wait; native, which has
  no caught handlers: `SIGTERM` ending a child parked in a read and one inside
  the wait, and an ignored `SIGHUP` that leaves the wait to its completion;
  `signal_read` and `signal_wait`, `absent` without the kernel interface;
  an in-place wait holds its CPU, as all kernel code does, so a signal for it
  can only come from another CPU: the wait checks run only when the gate
  passes `--smp`, with `--smp N > 1`, and read `n/a` with one CPU),
  closes everything and requires
  every file released exactly once (open and release deltas, anonymous
  creates equal releases, mappings created plus duplicated equal mappings
  closed). The musl probe also runs four threads doing 200 ioctl echoes and
  polls each on one descriptor while a fifth reads five times with blocking
  reads the module wakes; afterwards the module must have seen exactly
  4 x 200 + 5 + 1 ioctls and 5 wakes and reads. A probe prints
  `OK_MODULE_FILES_COUNTS ...` and one
  `OK_MODULE_FILES_GATE probe=native|musl open=pass ... result=pass` line
  (and `OK_MODULE_FILES_DETAIL ... step=...` for its first eight failures).
- `xmake module-files-fixture-image` is the distribution image whose boot
  archive is the rescue tree plus `/lib/modules/files-fixture.okmod` and the
  two probes (`tools/package_module_files_fixture.py`), and whose boot glue
  alone loads the module after the driver modules
  (`OS_MODULE_FILES_FIXTURE`: `OK_DRIVER_MODULE name=files-fixture
  state=loaded`). User space cannot load it: `kmodload`'s `load_module`
  system call is answered `ENOSYS` by the kernel's native personality
  (ObfuscationKernel `src/user/runtime/entry.cpp` routes only an allow-list
  of generic numbers to the syscall table).
- The gate requires the module loaded at boot, both probes' lines with
  `result=pass` (`pio`, `anon_stat` and `windows` included), the native probe's
  `epoll=n/a threads=n/a`, and
  `mmap=pass` or `mmap=absent` (the kernel refuses `mmap` of a module file
  with `ENODEV`, as every kernel before row 15 does, or a profile that
  cannot map a module frame); `--require-mmap` refuses `absent`;
  `signal_read` `pass` or `absent` and `signal_wait` the same with several
  CPUs (`n/a` or `absent` with one), `--require-signals`
  refusing `absent` and requiring the debug kernel's
  `OK_MODULE_CALL_SIGNALS ... result=pass` (its runtime-start check of the
  task platform's interruption). With
  `--smp N` the guest has N CPUs, the module code must reach all of them and
  every counter of the `OK_SMP_KERNEL_CHECKS` report after the probes must
  read 0. Its last line is `PASS` or `FAIL`.

Run it against a Kernel SDK export (one profile; ppc also needs
`--ppc-clang` for the musl probe and `--native-profile` for the gate):

```sh
SDK=/path/to/sdk/x86_64   # a copy of ObfuscationKernel build/sdk/x86_64/debug
TC=$HOME/.cache/systoolchain-0.1.0/tc/x86_64-elf
xmake module-files-musl-probe --arch=x86_64 --musl-build=MUSL_BUILD \
    --toolchain=KERNEL_TOOLCHAIN/x86_64-elf --kernel-sdk=$SDK --out=PROBE
xmake f -c -y -m debug -a x86_64 --systoolchain_dir=$TC --kernel_sdk=$SDK \
    --module_files_musl_probe=PROBE \
    --module_files_musl_probe_manifest_sha256=$(sha256sum PROBE/manifest.json | cut -d' ' -f1)
xmake -y -b kernel-sdk-check && xmake -y -b driver-modules && xmake -y -b distro_image
xmake -y -b module-files-fixture-image && xmake -y -b rootfs-simplefs
python3 scripts/test_module_files.py --arch x86_64 --qemu $TC/bin/qemu-system-x86_64 \
    --kernel build/x86_64/debug/fixtures/module-files/distro/kernel.bin \
    --rootfs build/x86_64/debug/rootfs.simplefs.img --out NEW_DIR [--smp 4] [--require-mmap] [--require-signals]
```

`MUSL_BUILD` is an admitted static musl build (`xmake port-build
--name=musl`) and `KERNEL_TOOLCHAIN` the cross toolchain that built it.

## Shutdown

Each production module registers its shutdown callback before enabling
hardware. PREPARE checks the original live owners on the caller's CPU while
I/O may still be active. A live module without a callback prevents shutdown
even with zero references. This includes the test-only files fixture.
CPU 0 checks the inventory again after draining native work. Successful
module preflight freezes that inventory.

After IRQ closure the distribution revokes the POSIX entropy source and
resets the RNG. The RNG module requires that acknowledgement. Module stops
can run in any order. Virtio input retires every claimed queue, even without
a lease. PS/2 returns any loan and removes both bindings. Virtio GPU cannot
restart after stop. Ramfb requires both firmware descriptors back
and acknowledgement of any rescue write owed by the module. HID stops
resubmission independently of xHCI, which must acknowledge halt and reset.
Device waits also time out on a frozen
clock. DMA storage stays allocated. Any failed
stop prevents seal. The block module keeps the original disk available
through the final storage operations and leaves its reset to storage.

PREPARE tries the network service gate on the calling CPU. A single
hold covers the TCP owner check and live capability callbacks under the
kernel lock. Contention can return `EBUSY` before teardown. Capability
callbacks must never wait on a request gate.
`os.driver.ethernet.v4` admits a healthy started link during PREPARE even
with outstanding TX. COMMIT on any CPU samples the used index up to
65536 times. Each sample restores credits for validated completions and
reports the remaining owners even on error. The kernel can submit queued
frames between samples. At the bound the kernel counts unconfirmed TX
as abandoned. CPU 0 validates late completions on a copy of the ledger
during final module and distribution preflight. A healthy NIC may still
hold descriptors. The distribution resets it once. After acknowledgement
the driver checks the retained used ring again before clearing the queues.
The distribution keeps any stop error and the module verifies the NIC
stopped. A corrupt completion, unhealthy device or missing reset
acknowledgement prevents a clean storage seal.

Run `scripts/test_halt_after_udp.py --workload send-close --expect clean`
with `--nic virtio` for a draining backend and `--nic stalled` for a
backend holding frames. Both require socket success, a four-byte send
and successful close. The virtio host sink checks the Ethernet, IPv4
and UDP headers, checksums and exact `HALT` payload to 192.0.2.1:12345.
On a stalled run the loss report follows the seal and precedes clean
halt. It must show positive abandoned frames and zero abandoned stages.
Both runs require a sealed root, clean halt, no journal recovery
and a successful `e2fsck -fn`. With an injected corrupt TX completion
or NIC reset timeout use `--expect nic-fault` to require the specific
unclean failure with abandoned stages and no seal.

For a baseline use `--workload none --expect clean` with any NIC. This
skips the socket probe and requires no frame evidence. The storage and
terminal checks still apply.

## Limits

- Display and input modules are never unloaded at run time: seat0 holds
  their devices (and the glue the USB host and class driver) for the rest of
  the boot. xhci drives root-hub devices only (no hubs, no bulk or
  isochronous endpoints) and is polled, as are Malta's i8042 and virtio-gpu;
  virtio-input binds its own handle and PC PS/2 shares both rescue lines.

- `virtio-blk` has no exit (the root lives on it); `virtio-net`'s exit refuses
  while its link is active; neither is unloaded at run time.
- An entropy driver that bound its interrupt line can no longer be unloaded:
  the kernel refuses an unload while a bound handler lies in module memory.
- There is no user-space unload request. `kmodload` issues the
  `load_module` system call, whose kernel handler routes ELF images to the
  native loader, but the native personality does not route that number to
  the handler: in a guest `kmodload` fails with `errno=38` (`ENOSYS`), which
  is why the module-files fixture image loads its module from the boot glue.
