# Driver modules

The distribution's device drivers are native kernel modules (WT2.5): ELF
relocatable objects built against the exported Kernel SDK, carried in the boot
archive and loaded at boot through the kernel's module loader
(`ObfuscationKernel/docs/modules/native-module-loader.md`). No driver is linked
into `distro_image` or the fixture images.

## Traffic counters

The Virtio block and network modules optionally publish /dev/blk-traffic
and /dev/net-traffic through the SDK module file interface. Each read-only
node returns one native-endian unsigned 64-bit byte count per open. Block
counts each successful read or write when its tag is collected. Plain
requests use the same path. Flushes and failed requests add no bytes. Network counts submitted and received
Ethernet frames without Virtio headers. The two Virtio disks share a counter lock and
bounded reads retry a changing sequence on all ten profiles. The counters
have no process attribution. Failure to register telemetry leaves the
device usable.

## Build

| Module | Sources | Device | Interface |
| --- | --- | --- | --- |
| `virtio-blk` | `drivers/virtio/block.cpp`, `block_module.cpp` | `virtio-blk0` (block) | `os.driver.block.v4` |
| `nvme` | `drivers/storage/nvme.cpp` | `nvme` (block inventory) | `os.driver.disks.v4` |
| `ahci` | `drivers/storage/ahci.cpp` | `ahci` (block inventory) | `os.driver.disks.v4` |
| `virtio-rng` | `drivers/virtio/rng.cpp`, `rng_module.cpp` | `virtio-rng0` (entropy) | `os.driver.entropy.v2` |
| `virtio-net` | `drivers/virtio/net.cpp`, `net_module.cpp` | `virtio-net0` (network) | `os.driver.ethernet.v4` |
| `e1000` | `drivers/net/wired/e1000.cpp` | `e1000-0` (network) | `os.driver.ethernet.v4` |
| `e1000e` | `drivers/net/wired/e1000e.cpp` | `e1000e-0` (network) | `os.driver.ethernet.v4` |
| `igb` | `drivers/net/wired/igb.cpp` | `igb0` (network) | `os.driver.ethernet.v4` |
| `rtl8168` | `drivers/net/wired/rtl8168.cpp` | `rtl8168-0` (network) | `os.driver.ethernet.v4` |
| `virtio-gpu` | `drivers/display/virtio_gpu.cpp` | `virtio-gpu0` (display) | `ok.display.scanout.v1` |
| `ramfb` | `drivers/display/ramfb.cpp` | `ramfb0` (display) | `ok.display.scanout.v1` |
| `intel-hda` | `drivers/audio/intel_hda.cpp` | `intel-hda0` (audio), `hda-controls` (generic) | `ok.audio.playback.v1`, `os.audio.controls.v1` |
| `virtio-snd` | `drivers/audio/virtio_sound.cpp` | `virtio-snd0` (audio) | `ok.audio.playback.v1` |
| `virtio-input` | `drivers/input/virtio_input.cpp` | `virtio-input0` to `virtio-input3` (input) | `ok.input.device.v2` |
| `ps2` | `drivers/input/ps2.cpp` | `ps2-keyboard0`, `ps2-mouse0` (input) | `ok.input.device.v2` |
| `xhci` | `drivers/usb/xhci.cpp` | `xhci0`, `usb-block0` through `usb-block3`, `pc-sound0`, `usb-audio` | `os.usb.host.v10`, `os.driver.block.v4`, `ok.audio.playback.v1`, `os.audio.controls.v1` |
| `usb-hid` | `drivers/usb/usb_hid.cpp` | `usb-hid` (generic); then `usb-keyboard0`, `usb-mouse0`, `usb-tablet0` (input) | `os.usb.class-driver.v10`; `ok.input.device.v2` |
| `files-fixture` (test) | `drivers/test/files_fixture.cpp` | `/dev/okfixture/files0` (character device) | module files (`files_fixture.h`); staged only in the module-files fixture image |

The v10 USB host interface pins logical units under the host gate.
The boot storage adapter uses the retained host reference for all 16 slots.
The first four also have block aliases when the SDK device table has room.
Rebuild xHCI, USB HID and the boot extension together.

The v4 interfaces add the medium of a card reader and the model of a USB disk.
The disk inventory has carried an explicit removable flag since v3.
AHCI sets it when ATA IDENTIFY word 0 reports removable media with the
fixed-device bit clear. Boot also marks the retained 512-byte USB disks
as removable. Disks excludes the root and its parent from changes.
NVMe and Virtio disks stay fixed. Both the inventory modules and their
boot consumer use the same OS interface declaration.
This change leaves the Kernel SDK module ABI unchanged.

`module-<name>` object targets compile the sources with the SDK manifest's
`cxxflags`, `module_cxxflags` and `defines` (and `OS_VIRTIO_POLLING` when
configured). `driver-modules` calls `tools/kernel_sdk.py module`, which merges
each object set with `<triple>-ld -r` and the manifest's `module_ldflags`,
strips debug information, and refuses the module unless its `.ok_module`
descriptor carries the expected name and the SDK's ABI and every undefined
symbol is in the SDK's `module/exports.txt`. A driver that needs a kernel
function the kernel does not export fails here, at build time, not at boot.
The SMP desktop requires a matching ABI 111, UAPI 0.25.0 SDK. Admission
checks the hashed PCI, display, interrupt and extension headers. Input v2
uses `InputSample` with poll or interrupt origin and retains `report_loss()`.
The extension must provide storage capability, preflight and seal, producer
capability, transmit-idle sampling, final preflight and stop.

Every profile needs the three `ok::arch::pci_config_*` operations (read,
write and update), `native_module_register_shutdown`, the device and input
IRQ bind/unbind pairs, `count_device_wait(DeviceCompletion&)`,
`lend_rescue_input(bool, Ps2Framing&)` and `settle_rescue_console`.
The two x86 profiles also need PS/2 bind/unbind and `isa_irq_line`.
Packaging checks each exact import against the SDK export list. Rebuild
the distribution extension and all modules together.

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

Module ABI 101, with public UAPI 0.21.0 (ObfuscationKernel
`feat/window-input`), hands the seat's input to the window service while a
compositor is connected, and adds the focus, frame, clipboard and lock requests
to `ok/uapi/window.h`. The layout of the display seat changes. Modules need only
the rebuild.

Module ABI 102, with public UAPI 0.22.0 (ObfuscationKernel
`feat/window-compositor`), adds the compositor's scene, frame and title
requests, pointer shapes and the LOCKED event to `ok/uapi/window.h`. A module
file can refuse writable mappings (`ModuleMapping::read_only`), and the display
seat asks its input taker whether to blank the screens; both layouts change.
Modules need only the rebuild.

Module ABI 111 requires rebuilding drivers for the high i386 kernel map.
RAM pointers on both PC profiles use a direct alias. Use the DMA service
or `ok::arch::physical_address` for device addresses. The PCI windows keep
their physical addresses on i386.

Module ABI 110, with public UAPI 0.25.0, window interface version 3 and
playback UAPI v1, changes the input device, display seat, scheduler and
process layouts. Rebuild all modules against the matching SDK. The TCP
profile has 192 streams, 160 connections, 32 listeners, a backlog of 64,
16 KiB each for send and receive and a 1460-byte segment limit. Native
parents can poll for child exits with `OK_SYS_CHILD_EVENTS` (1036, version 1).

The drivers take kernel locks since smp-scaling (the `block_request` gates and
the `device` locks), whose header-inline code keeps state in inline variables
(`ok::smp::lock_debug_cpus`, `check_cpus`, `spin_service` and others). Each
module object defines its own weak or unique copy; the kernel loader binds
those copies to the kernel's definitions when the kernel exports them, so a
driver's lock holds join the kernel's order checks and its serving gates serve
interrupts. Packaging therefore also refuses a module that defines an `ok::`
vague-linkage object (`nm` type `V` or `u`) missing from `module/exports.txt`:
such a copy would stay private to the module.

The release desktop embeds only `/lib/modules/*.okmod` and their parent
directories in `boot.product.okar`. The development rescue tree and its
fixture archives carry the same drivers alongside the rescue programs.
SimpleFS images omit the modules.

`--wired_nics=none` (default) omits the four wired modules and their PCI
scan. Select one by module name or use `--wired_nics=all`. Only the first
matching Ethernet function gets a module and a DMA pool. See the
[PCI identity table and qualification procedure](qualification/WIRED_NICS.md).

## Linux drivers

A kernel built with `--liblinux=y` can run an unmodified Linux network
driver in a domain of its own on x86_64 and aarch64. The driver is a file with
its own licence, built in the
[liblinux repository](https://github.com/ObfuscationProject/liblinux) as
`virtio_net.okdrv` or `e1000e.okdrv`. `--linux_network_driver=FILE` puts it
in the boot archive as `/lib/modules/linux-net.okdrv`. No default image has one.

The kernel starts it before the modules above. When it has the link, the
Ethernet services use it and the native `virtio-net` module stays loaded
without touching the card. Otherwise the native module serves the link.
`e1000e` programs its PCI card itself, so a mistake in it can overwrite any
memory. It has run on QEMU's 82574L and not yet on a real card. See the
kernel's `docs/modules/liblinux.md`.

`--linux_graphics_driver=FILE` does the same for a graphics driver, which
becomes `/lib/modules/linux-gpu.okdrv`. So far that is `virtio_gpu.okdrv`.
It runs beside a network driver in a domain of its own. Linux programs find
`/dev/dri/renderD128` and, as root, `/dev/dri/card0`. Its picture is one more
display of seat0. `scripts/test_linux_graphics.py` runs a program on these
files: buffers shared between processes, fences with timeouts and signals,
many threads, and pictures shown as a display server does. With `--mesa=FILE`
instead of the probe the card has 3D, and `mesa-check` of the Mesa package
must draw with the host's graphics through virgl.

The desktop runs on that display. The driver starts before the modules, so
its display is `/dev/display0`, the one that the compositor takes. The
native `virtio-gpu` module stays in the image. It finds the card taken and
reports `absent`, and it serves the card when the package is refused at boot.
When the driver ends, the desktop goes on: the compositor and all programs
keep their windows, and the next driver gets the whole picture. A program
with open files of `/dev/dri` gets `ENODEV` for calls, `POLLERR | POLLHUP`
from `poll` and `EIO` for a call that was running. It has to open the nodes
again, which fails with `ENXIO` until the next driver is there. Its old
mappings stay valid memory of its own that no driver shows any more.

`scripts/test_linux_desktop.py` checks this with pictures compared to the
hosted reference: login, typing, a display server that takes the screen,
two ends of the driver and a new compositor. With `--network-driver` and
`--load` both domains work at once. The driver is ended through a request
that only debug kernels have.

What does not work:

- Another mode. The display has the one mode that the card preferred at
  boot. A later change of the host's window size only crops the picture.
- More than 1920x1080, the largest buffer of seat0. A larger screen shows a
  desktop of that size in its upper left corner.
- Display sleep. The screen goes black when the lease of the seat ends, but
  the driver is not asked to switch it off.
- A native driver after the fourth end in a row. The screen then keeps the
  last picture, and the programs run on unseen until the next boot. The
  shutdown then reports `clean=0`, but files are written.
- A drawn cursor of the card. The compositor draws the pointer itself.

## Interfaces

`drivers/module_interfaces.hpp` declares the interfaces the modules publish and
the boot glue consumes (`EntropyDriver`, `BlockDriver`, `DiskDriver`, `EthernetDriver`).
The display and input modules implement the kernel's own driver interfaces
(`ok/display/device.hpp`, WT2.6) because the kernel, not the boot glue, calls
them; the glue only attaches their devices to seat0.
Both sides compile against the same SDK and these declarations; the kernel only
transports the object pointer and checks the interface name. They are virtual:
this is a runtime device boundary.

The block v4 interface lets the installation kernel request a second
unclaimed Virtio transport (`vdb`). Its queue is independent. The same
module owns both devices through shutdown. The disks v4 inventory carries
the model from NVMe Identify Controller or ATA IDENTIFY DEVICE. These
interfaces are local to the distribution. Rebuild the modules and boot
glue together with the same exported SDK.

## Boot

Boot finds each module through the same loader and checks its live state.
The block, entropy, network, input, USB and playback entry points use
`drivers/module_lifecycle.hpp` to register the phased callback before
probing. Failed startup invokes the owner's rollback and cannot pass
inventory, even if it published a device first. Static DMA needs a
provisional charge. A coherent queue carries its own charge until release.
Only the kernel walks the registered callbacks.

1. The kernel mounts the boot archive as the root.
2. `ok_boot_filesystem` first calls `os::boot::preload_driver_modules()`. Each
   selected module is loaded from `/lib/modules/<name>.okmod` and reported as
   `OK_DRIVER_MODULE name=<name> state=loaded|absent|failed`. Only live
   modules satisfy a repeated load. Sound reports `absent` only for a
   discovery miss (`no_device`), logged as `discovery=absent`. A missing
   sound module, incompatible device or defunct owner reports `failed`.
   When a wired card matches, a missing module or a failed rollback is fatal.
   A clean unsupported probe falls back to Virtio, as does an empty scan.
   Other drivers treat `not_found` and `unsupported` as absence. Other
   failures of storage, entropy and network probes stop boot. Display, input,
   USB and sound failures are diagnostic. Preload then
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
3. Storage retains the Virtio device and each PCI inventory, activates
   queues with the boot CPU mask and selects the [root volume](STORAGE.md).
   The storage owner checks all retained controllers at shutdown. The entropy glue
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
   A selected wired module also unloads and probes again before acquisition.
   `OK_WIRED unload=pass reload=pass` covers register reset, DMA allocation,
   release of the first instance and a second publication. Network traffic
   starts on the retained second instance.

`scripts/qemu_distro.py --require-native` (`xmake qemu-distro --require-native`)
requires the selected storage module (default `virtio-blk`) and one Ethernet module loaded, `virtio-rng` loaded or absent,
and on a debug kernel the virtio-rng cycle line; any `state=failed` or `=fail`
field fails the run.

## PC sound

After seat binding, boot probes Intel HD Audio and Virtio sound. With xHCI,
`pc-sound0` chooses the newest supported USB stream on prepare, then HDA
or Virtio as the internal output. A change does not redirect submitted PCM.
The optional `usb-audio` control accepts `auto`, `usb` or `internal` between
streams. Without xHCI the service binds the internal output directly.
The SDK attaches a single output during boot. If there was no playback
candidate then, hotplug cannot create the first user node later.

The HDA module uses polled CORB/RIRB verbs, bounded connection lists,
cycle-safe route search and two independent DMA stream descriptors.
It checks converter PCM capabilities, configures S16LE stereo at 48 kHz
and periodically senses pins while streaming. Present headphones take
priority over speakers and line out. The control interface provides
amplifier level and mute and explicit microphone start, read and stop.
A stream position older than a buffer lap cannot prove consumption.

USB Audio 1 and 2 use Type I PCM alternate settings and isochronous
rings. The service accepts stereo S16LE at 48 kHz. Mono devices use
the left playback channel and duplicate input to stereo. UAC2 requires a
direct terminal clock. Capture for both drivers is a distribution interface
(`drivers/audio/controls.hpp`). ABI 111 has no user capture node.
See [PC device qualification](qualification/PC_DEVICES.md) for bounds,
remaining integration and guest steps.

## Virtio sound

The SDK must supply `native_audio_profile=ok.audio.playback.v1` and
the matching hashed playback, PCI and IRQ headers. The module joins the
rescue and product boot archives and stays out of SimpleFS. Sound hardware
is optional. The normal QEMU launcher adds it only on request.

When Virtio is attached directly the boot report includes
`OK_AUDIO device=virtio-snd0 attached=pass`. The kernel registers
`/dev/audio0` after the boot hooks. The user probe checks that it opens.
A missing device, failed probe or unavailable node leaves boot running.
The node starts closed to playback and owned by root with mode 0600.
The driver adds one module and one publication to the 16 and 32 slots
respectively. The kernel holds the attachment through shutdown.

The playback module implements the split queue and message transport in
[OASIS Virtio 1.2, sections 2.7, 4 and 5.14](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html).
Device 25 uses modern MMIO on Arm and RISC-V and PCI 1af4:1059 elsewhere.
PCI discovery saves all six BAR words and the command register. A failed
capability check rolls back immediately. After activation, probe failure
or unload restores the window only after acknowledged reset and handler
removal. An unconfirmed reset keeps the mapping. Sound and input charge
their coherent storage before discovery. A failed PCI restore retains
that charge even when queue setup never began. A link whose BAR restore
failed refuses reactivation and unload. The link and xHCI keep their
ownership records when PCI restore fails. After an acknowledged reset,
a retry uses configuration space without touching the old MMIO window.
One charged coherent allocation holds four 64-entry queues and all device
buffers. Both transports take bus addresses directly, including when the
CPU writes through an uncached alias. RX is configured and stays empty.

A single PCM_INFO query covers up to 64 streams. Control replies may count
just the four status bytes (QEMU 8.2.2) or up to the full writable buffer.
The driver clears every record before submission and validates direction,
channel range, formats and rates for every stream before selecting one.
TX and event completions still require exact lengths. The first compatible
output gets stereo S16LE at 48 kHz without requesting XRUN notifications.
Configuration and prepare happen on the owner's PREPARE. Each of six TX
chains carries a stream number, 3,840 unmodified PCM bytes and a status.
The driver tracks tokens outside DMA memory and checks returned heads,
lengths and status after observing the used index and ordering reads.
Control and TX rotate descriptor heads and response words. The event
queue keeps 32 spare heads, validates event type and index, and retires
on invalid returns. A split-ring entry has no generation. After full
reuse, a duplicate that also fabricates a valid fresh payload can be
indistinguishable from a real completion.
Five periods suffice for START. Latency describes buffering downstream.

Only the kernel playback service consumes used entries. The line handler
acknowledges and posts an audio event, and the service checks one batch,
reposts event buffers and reports completions by token. It samples events
again after TX and through RELEASE. The driver validates and recycles
XRUN events but they have no epoch. They cannot end a drain, change
the counters or terminate a later stream on the same ID. Consumption
and exhaustion refer to device-published completions. A delayed last entry
can allow refill or DRAIN. The interface cannot infer speaker position or
physical continuity. A late refill sees EPIPE before publication. If all old
heads complete across publication the driver reports a missed refill. A
new head returned ahead of an old one does not establish exhaustion.
The v1 underrun count stays zero. Clients use missed refills, XRUN and
EPIPE for recovery. A new lease has no timing sample until PREPARE.
POLLERR with POLLHUP or ENXIO from GET_STATUS indicates device loss.
GET_STATUS never polls hardware. Only exit-report builds format the
per-STOP interrupt and watchdog sample.
Without a bound line or with `virtio_polling` enabled, the kernel polls
on each pass.
Control and reset waits have a five-second deadline. They also stop on
a backwards clock or after 2²⁰ consecutive unchanged clock samples. A bound device
requests a progress check within 30 ms while TX is outstanding. Each head
still has a five-second failure deadline. While TX remains outstanding,
a regressing sample or 2²⁰ consecutive service samples without clock
progress retire the device. This counts service opportunities. A stopped
timer cannot wake an IRQ-only sleeper by itself. The kernel bounds DRAIN
independently of the module timer.
Like other module timers, it runs at the next servicing opportunity.

For a running stream the TX snapshot after STOP gives a lower bound.
On a discarding stop any remaining heads set `position_uncertain`.
RELEASE must return them all, but their fate is unknown. Neither the
completed nor the discarded count includes them. An unstarted prefill
can be discarded exactly. The probe requires exact status. After
`OK_AUDIO_POSITION_UNCERTAIN` the next successful PREPARE starts exact
with fresh frame totals. A failed command retires the device and the
kernel requests reset. Probe and publication failures also reset.
Teardown verifies the PCI function's INTx mask before synchronizing handler
removal. If masking fails or is unavailable the handler stays bound until
reset is acknowledged. Other handlers on the line remain active.
A busy IRQ snapshot keeps the handler, mapping and charge. After IRQ
retirement the playback service can retry once at committed shutdown.
An acknowledged reset stays complete during that retry. A lost stream
cannot resume.
Module initialization registers shutdown before discovery. Capability
and preflight leave the device untouched. Committed stop resets even an
unattached device, and is harmless after service reset. Without reset
acknowledgement the module retains the allocation and charge. A failed
probe with such a charge leaves a defunct owner in the kernel inventory
and prevents clean shutdown.

## Display and input (WT2.6)

After the three Virtio drivers, `preload_driver_modules` loads `virtio-gpu`,
`ramfb`, `virtio-input`, `ps2`, `xhci` and `usb-hid`. A load failure reports
`state=failed` and boot continues. It attaches `virtio-gpu0`, `ramfb0`,
`virtio-input0` to `virtio-input3`, `ps2-keyboard0` and `ps2-mouse0` in that
order, then binds HID to xHCI (`OK_USB host=xhci0 devices=N hid=bound`).
N counts configured USB devices at boot. Within seat0's eight input slots,
HID gives places first to attached kinds, then to still-connected kinds
waiting for retry or a busy host, then to spare nodes for hotplug. It
rechecks attachments during setup and recalculates priorities after each
attempt. A disconnect frees its provisional place. An unsupported report
layout earns no priority. The glue attaches published USB nodes in keyboard,
mouse, tablet order. Each attachment prints `OK_SEAT_DEVICE name=<device> node=<node>`.
The attach order numbers `/dev/displayN` and `/dev/input/eventN`. User space
reaches the devices only through the kernel UAPI (`ok/uapi/display.h`, `ok/uapi/input.h`;
kernel `docs/modules/display-input.md`): seat lease, dumb buffers, modes,
present, vblank, poll and blocking reads, input events, the rescue chord.
`apps/seatprobe` is the minimal client. While a scanout retires, the seat
retries its blank flush and then its deactivation until each succeeds.
`PRESENT` and `SET_MODE` on that display return `EAGAIN` during retirement.
The probe retries both with the bounded delays used by
[`seatclient`](SEAT_SESSION.md). A refused present produces no vblank event.

- `virtio-gpu`: 2D, control queue polled; modes 640x480, 800x600, 1024x768,
  1280x720, 1280x800, 1366x768, 1600x900 and 1920x1080. Start with the
  largest area that fits the host, or 1024x768 if even 800x600 does not
  fit (including GTK's initial 640x480). Try smaller sizes down to 640x480
  if resources are short. Each resource has two width × height × 4
  allocations. The seat writes one and the driver copies damage to the
  other for streaming DMA. A timed-out transfer keeps that copy immutable.
  Retries include all outstanding damage. A late transfer or flush only
  counts for an identical rectangle and pixel contents.
  The driver commits a visible mode only after SET_SCANOUT succeeds.
  It restores a rejected late switch before retiring the spare resource.
  A failed unref cannot undo the commit. A malformed fenced create or
  unref leaves existence uncertain until unref succeeds or the host
  confirms that the ID is absent.
  The polled queue rotates descriptor pairs and checks for unexpected
  returns before publication. A wrong index, head or missing or stale
  fence stops reuse until reset. A matching fence returns ownership,
  even when the reply type or length cannot establish success.
  Startup waits up to two seconds per command. Runtime commands poll for
  up to 100 ms, with a shared 250 ms budget for a mode change. Timeout
  or clock failure leaves the command on the queue. A later submission
  gets its normal polling budget after reclaim. Both compositors retry
  refused presents on EAGAIN. A malformed fenced frame result, unspecified
  device error or host allocation failure requests a retry with the missed
  damage. Invalid request parameters or resource IDs remain hard errors.
  There is no hardware vblank.
  Shutdown stop and module exit both require reset acknowledgement. Exit
  then releases the resources and their DMA mappings.
  A refused initial size query uses the default. A malformed reply
  or an outstanding initial query aborts startup.
  The queue is module-charged coherent DMA memory. On exit or any startup
  failure after discovery, including failed publication, the driver issues
  reset and waits up to five seconds for status zero before unmapping or
  freeing either framebuffer or the queue. With a broken clock only
  immediate acknowledgement is accepted. If the reset fails, the charge
  makes the loader retain the image, the queue and any framebuffers.
  After a wrong completion the framebuffer is gone until an activation
  resets the device and creates the queue and a picture of the same mode
  again. A create that takes longer is finished by a later activation.
  While the reset is not confirmed the GPU offers no modes, so another
  display is selected. If a rebuild fails before its first complete frame,
  ordinary selection skips the GPU for 30 seconds so ramfb can take over. A
  retained handle can still retry activation.
  On `GET_INFO` the seat also polls the virtio display event. It clears
  bit 0 through checked configuration registers before asking again for
  the size of scanout 0, retrying failed queries. The driver publishes its size suggestion separately. The optional read-only
  `/dev/virtio-gpu-size` returns one native-endian uint32 per open, the
  latest suggested mode index starting with the initial query, zero for no usable hint. A reader gets an
  atomic snapshot and never touches the control queue. Only the lease
  holder can change the mode, through the regular `SET_MODE`.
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
  reposted as soon as their events arrive: a bottom half acknowledges its own
  device, moves every completed event into a 512-event staging ring under the
  queue lock and gives the buffer back (without a line, poll() does). After
  unlocking it reports only newly staged records through its input binding.
  Polling, activation and the harvest after enabling notifications post no
  IRQ records. seat0's service pass reads the staging ring through poll()
  (`virtio_input_queue.hpp`, hosted test
  `tests/drivers/virtio_input_queue_tests.cpp`). Activation purges both queues and any pending loss
  or marker from the previous lease interval. Before returning zero,
  poll() checks for completions whose interrupt has yet to run. It
  serializes that harvest with the interrupt handler and drains under
  the same lock. Each harvest validates one batch before publishing
  reposts. The driver reports loss and retires the queue if progress
  exceeds the posted credits or descriptor ownership is ambiguous.
  If all posted buffers have completed, the backend may have dropped
  later releases. The driver conservatively discards the batch and backlog
  and signals loss even if nothing was dropped. Unobserved device losses
  can still go undetected. Staging overflow discards the unread backlog
  and the lost record, then continues reposting. The next poll reports
  loss to seat0 and returns zero so the seat clears its queue and rescue
  modifiers. On the following poll, SYN_DROPPED carries
  the driver's cumulative discarded record count ahead of later events.
  The seat's own drop count covers records it discards itself. A device with absolute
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
  count for the device, including discarded backlog. Virtio reports the gap
  to the seat with an empty poll before delivering the marker. Both discard staged
  records preceding the loss and follow the marker with releases of both
  Ctrl and Alt keys so the kernel rescue chord forgets its modifiers.
  The burst probe reports the last observed `driver_dropped` alongside
  seat0's `dropped`. Only letter presses and releases count toward the burst.
  The `recovery` field counts Ctrl and Alt releases separately for that
  device. The workload injects none. A seat overflow can discard a marker.
  Neither counter measures events lost inside hardware.
- `xhci`: polled xHCI host for qemu-xhci on the PCI profiles: controller
  reset, command and event rings, root-port reset, a slot per device,
  descriptors, SET_CONFIGURATION and downstream hub discovery. It publishes
  `os.usb.host.v10` (`drivers/usb/usb.hpp`). `drivers/pci/pci.hpp` is its PCI
  helper, also used by the wired drivers. Virtio PCI, wired Ethernet and xHCI access configuration space
  through `drivers/pci/config.hpp`. The kernel serializes each access across
  modules, including IRQ retries. Command changes use one masked update
  that preserves latched status. Bus mastering starts only after the module
  charges coherent memory for the rings and contexts. A provisional
  charge covers the earlier PCI writes. The driver verifies DMA enable
  before exposing any rings. If halt or reset times out, the driver
  requests and verifies master disable and never restores DMA permission.
  A rejected disable retains ownership. Clean probe failures restore
  the firmware command.
  Failed startup or publication disables decoding and bus mastering
  with a readback. Releasing the rings also requires halt and reset.
  An unconfirmed reset retains the allocation and pins the image.
  Boot remembers the first failed probe and only a missing device
  qualifies as absence.
  PREPARE checks the controller through MMIO. PCI ownership checks wait
  for drained preflight so live requests can use the configuration ports.
  Once stopped, the host refuses every request and HID polls return nothing.
  Each posted report buffer owns exactly one interrupt TRB. An unmatched
  or duplicate return retires the endpoint. Disable Slot fences reuse.
  HID bounds synchronous setup on both moving and frozen clocks and
  withdraws earlier nodes when publication fails. Boot skips HID attachment
  on a failed bind.
- `usb-hid` reads report descriptors for keyboards, mice and tablets. Boot
  keyboard and mouse layouts remain a fallback. It binds to the
  host by the boot glue (modules cannot import from each other through the
  SDK export list); publishes `usb-keyboard0` and `usb-mouse0`. A HID device
  that is neither but whose report descriptor describes a pointer with
  absolute X and Y (`usb-tablet`) uses `usb-tablet0`. `drivers/usb/hid_report.hpp`
  parses the descriptor (field offsets, sizes, logical ranges, buttons,
  wheel) and refuses what it cannot represent; its hosted model test is
  `tests/drivers/hid_report_tests.cpp` (`tests/tools/test_hid_report.py`).

### USB input hotplug

Polling any USB input node services the shared xHCI host, including when
all its ports were empty at boot.

One rule covers every loss of accounting: the device is reset and set up
again, which empties its own queue, and it keeps its place meanwhile.

- Lease acquisition. The new holder gets no input from before its lease. No
  count of transfers tells what a keyboard still holds (QEMU's queues 16
  scancodes and reports one in each interrupt interval), so an attached
  keyboard or mouse is always reset. A new attachment must have started
  enumeration after the latest acquisition and after the node lost its
  previous device; this also covers setup in progress and duplicates waiting
  to take over. The usual failure delay does not apply. Input typed during the
  reset is lost.
- A tablet would lose its position in a reset, and a click with it. It is read
  out instead: its reports are dropped until eight polls and 50 ms passed
  without one, or 32 were dropped. The state they leave is what the next report
  is compared with.
- Event Ring Full. The xHCI ring has 256 entries; when nobody polls for long the
  controller drops events, also completions that carry a buffer. Every device
  with a running interrupt endpoint is reset.

An interrupt transfer that completes with an error can halt its endpoint. That
device is retired and set up again after the failure delay of one second.

If initialization or publication of the host fails, the module's memory goes
back to the kernel. The driver first halts the controller and ends its bus
mastering, so that it can no longer write there.

A device under such a reset keeps its host entry and, for the attached
device of a kind, its node: a device that waits for a free entry and a
duplicate that waits for the node get them only if the first device
disconnects, or if its Disable Slot, reset or setup fails.

Seat0 polls during service while a lease is held and on reads. With no
lease, changes wait for acquisition. Root setup advances one request
at a time. The event budget is 16 and a root scan visits eight ports per
pass. Hub queries, downstream reset and disk discovery do bounded
synchronous work on the same gate. Port scans continue on later polls.
Connection change invalidates the old identity even after a fast reconnect.
Enumeration stops after three failures until a connection change.

The host admits eight physical slots, twelve interface records, five
downstream route nibbles and 64 downstream port records. It validates
configurations up to 2048 bytes and HID layouts up to 1024 bytes.
HID interfaces of a composite share EP0 and a generation. Storage uses
the bulk endpoints of the selected SCSI interface and prefers UAS.
Each published block object belongs to its original generation. A pull
makes later I/O fail and a retained reference prevents reuse of that
publication. The storage service owns device nodes and partition names.

Its indices are sparse. Each enumeration
gets a new generation when probing starts. On removal or failed setup the
host stops reposting transfers, drops buffered reports and issues Disable Slot. The
completion on the single event ring fences outstanding transfers before the
host clears the context pointer and reuses the slot, address and DMA memory.
A failed disable keeps the storage reserved for retry. A pending rescan
leaves the idle host available to set up a waiting duplicate. A timed-out
command blocks new commands until its completion arrives. A controller
that never completes it, or whose completion a full event ring dropped,
needs recovery outside this driver. HID defers
submission on a busy host and leaves healthy devices eligible for setup.
A timed-out control transfer retires its device before EP0 can be used
again. A failed tablet report descriptor read triggers retirement and retry
even without another port change. A successfully read but unsupported
layout stays unbound.

Each active interrupt endpoint has four posted buffers and eight spares.
As reports arrive the driver posts spares and keeps the completed buffers
in order. When the spares run out, reposting waits for HID to drain reports.
All four outstanding transfers still have space, including releases. This
preserves completed reports but cannot prevent loss inside a peripheral.

HID serves the first keyboard, mouse and absolute pointer, one of each.
Another device of the same kind can take over. Each published logical node
keeps its name, capabilities and seat reference until shutdown. A replacement
uses its own kind's node, including when it uses another port. Kinds without
a reserved seat slot cannot be added later. A device that a reset took from its
node gets it back first, if the port still holds a device of that kind.

On detach the driver drops undelivered records and sends the marker
`SYN/OS_INPUT_SYN_DROPPED` (`drivers/input/loss.h`), releases of the keys and
buttons already sent to seat0, and SYN_REPORT. The marker tells the reader that
what it has of this device is void: the releases after it end no press, so an
unplugged pointer cancels a drag or a click and never completes it. The
first poll on loss calls
`report_loss()` and returns zero. For native windows the seat clears the old
queue and cancels grabs without activating a frame button. The marker, the
releases and the SYN_REPORT follow on the next poll, ahead of replacement input.

An open descriptor stays valid and can read a replacement of the same
kind. An empty node behaves like an idle input device. Tablet axes retain
their boot ranges (0..32767 if initially absent). New reports are scaled
to those ranges because the compositor caches them at open. Detach clears
both saved coordinates. The driver ignores reports, including button presses,
until the tablet supplies both axes in range in one report. After that, a
missing or out-of-range axis keeps its last value from this tablet. Every
change sends both axes, so a button acts where the tablet is, even when the
reader lost a record or another device moved the pointer.
The compositor tracks presses per input node and ignores unmatched
releases after a lease change. What it does on a loss is in
[COMPOSITOR.md](COMPOSITOR.md).

`seatprobe` skips absolute devices and polls all keyboards and relative
pointers together under `--input-wait-ms`, including the first event. Only
`--blocking-virtio-keyboard` requests a preliminary blocking read on the
harness-driven `virtio-input0` keyboard. The tablet guest test exercises
absolute input.

`xmake -b usb-hotplug-test` or `tests/tools/test_usb_hotplug.py` with
`OK_TEST_KERNEL_SDK` runs the hosted MMIO, ring and seat model. It checks
transfer cancellation, connection changes during setup, rapid replacement,
sparse slot reuse, delayed resets, commands and control transfers, descriptor
retry with limited seat capacity, disconnects during binding, takeover
during disable retries, service budgets, full queues, a full event ring,
a halted endpoint, DMA after a failed start, input a keyboard or tablet kept
from before the lease, acquisition during setup, places kept during an input
reset and the kind that returns to them, stationary tablet clicks, null axes
on tablet replacement and 1,024 cycles beside a live mouse. It also checks
native loss ordering.
It drives the real `seatprobe` input loop and the compositor's reader
(`apps/compositor/input_dispatch.h`) with simulated file operations.
`tests/compositor/input_marker_tests.c` covers a loss between the reader's calls.

`scripts/test_usb_hotplug_guest.py` does it in a guest of the USB profiles,
with the ext4 desktop image of `scripts/test_tablet_input.py`: QMP removes
and adds `usb-kbd` and `usb-tablet` and sends their events, and wledit under
the compositor must report them. Its cases, one boot each, are devices
present at boot, replacement, devices added to an empty bus, removal while a
key, Shift or a button is held (the client must see the press cancelled and no
release), twenty rounds with a look at free memory, keys and tablet input made
without a seat holder, a second keyboard, and a full host. Its disk is a
scratch copy attached with `cache=unsafe`.

#### Kernel contract needed for physical node removal

The current SDK has `display::attach_module_input(name)` and
`Seat::add_input` only. The reference in kernel `src/core/display_attach.cpp`
makes `native_module_withdraw_device` return busy. Kernel
`src/user/runtime/display.cpp` keys waits by node kind and index. Reusing
that index alone could redirect an old open file to an unrelated device.

For physical nodes the paired kernel SDK would need the following operations
under the kernel lock, with names below proposed for the new API.

- Export `Result<InputHandle> attach_module_input_live(std::string_view name)`
  and `Status detach_module_input(InputHandle)` to modules. The handle is
  `{u32 index, u64 generation}`. Attach takes a counted reference, activates
  under a current lease, and makes the node discoverable. Roll back on error.
  Detach rejects a stale handle, prevents new opens and polls of the device,
  deactivates it, clears its queue and rescue modifiers, and releases the
  counted reference once driver calls have quiesced. The publisher can then
  withdraw the object and reuse its name.
- Capture the handle at open and retain it across dup and fork. Wake blocked
  reads and poll/select waiters on detach even after the slot becomes empty.
  Old files return ENODEV on read and ioctl and POLLHUP | POLLERR on poll,
  including after reuse. Closing an old file must never affect a new holder.
- Provide a registered host service callback independent of input nodes and
  leases, e.g. `register_input_service(context, callback, cookie)` with a
  matching synchronous unregister and a module pin. Run it before seat drain
  so removal cannot invalidate an active poll. Expose a pollable seat
  topology generation and per-node generation for clients to rescan, release
  held state, reopen and refresh capabilities.

### Guest coverage

Device coverage per profile in QEMU (`scripts/test_display_input.py` adds a
`virtio-gpu`, a seat keyboard bound to the GPU console and, on the PCI
profiles, a second unused GPU console, `qemu-xhci`, `usb-kbd` bound to that
console and `usb-mouse`, to the usual `qemu_distro.py` machine; scope=hardware
means emulated devices):

| Profile | Machine | Displays the client presents on | Input devices it reads |
| --- | --- | --- | --- |
| i386, x86_64 | pc | `virtio-gpu0` (virtio-gpu-pci, 8 modes), `ramfb0` | `virtio-input0`, `ps2-keyboard0`, `ps2-mouse0` (i8042, lent by the kernel), `usb-keyboard0`, `usb-mouse0` |
| aarch64, arm32 | virt | `virtio-gpu0` (virtio-gpu-device, 8 modes), `ramfb0` | `virtio-input0` (the kernel keeps the first keyboard and mouse) |
| rv64, rv32 | virt | `virtio-gpu0` (virtio-gpu-device, 8 modes), `ramfb0` | `virtio-input0` (the kernel keeps the first keyboard and mouse) |
| loongarch64 | virt | `virtio-gpu0` (virtio-gpu-pci, 8 modes), `ramfb0` | `virtio-input0`, `usb-keyboard0`, `usb-mouse0` |
| mips, mips64 | malta | `virtio-gpu0` (virtio-gpu-pci, 8 modes); no fw_cfg, so no ramfb | `virtio-input0`, `ps2-keyboard0`, `ps2-mouse0` (Malta i8042), `usb-keyboard0`, `usb-mouse0` |
| ppc | ppce500 (`--native-profile`) | `virtio-gpu0` (virtio-gpu-pci, 8 modes); no fw_cfg, so no ramfb | `virtio-input0`, `usb-keyboard0`, `usb-mouse0`; no i8042 |

Not covered, and why: ramfb needs fw_cfg, which Malta and ppce500 lack;
ppce500 has no i8042. USB is not covered on aarch64, arm32, rv64 and rv32:
QEMU can attach a qemu-xhci to their PCIe host, but the kernel maps no PCIe
ECAM or memory window on those boards (aarch64 maps only the low 256 MiB of
platform MMIO) and the distribution's drivers there use virtio-mmio; that
needs a kernel mapping change first.

`scripts/test_display_input.py` runs `seatprobe --blocking-virtio-keyboard` on
the serial shell. For each profile it checks presentation on every expected
display with `present=pass vblank=pass event=pass blocking_read=pass poll=pass`,
the switch of virtio-gpu0 to 800x600 (`mode_set=pass`), the isolation line (a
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
  `result=pass` (`pio`, `anon_stat`, `windows`, `window_input` and `events` included), the native probe's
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
run in descending loader slot order. A failed entropy reset still allows
a known network owner to stop. Virtio input retires every claimed queue, even without
a lease. PS/2 returns any loan and removes both bindings. Virtio GPU cannot
restart after stop. Ramfb requires both firmware descriptors back
and acknowledgement of any rescue write owed by the module. HID stops
resubmission independently of xHCI, which must acknowledge halt and reset.
Device waits also time out on a frozen
clock. DMA storage stays allocated. Any failed
stop prevents seal. The block modules keep all disks available
through the final storage operations. Storage stops the controllers after seal.

PREPARE tries the network service gate on the calling CPU. A single
hold covers the TCP owner check and live capability callbacks under the
kernel lock. Contention can return `EBUSY` before teardown. Capability
callbacks must never wait on a request gate. Block and entropy try their
request gates for a short ownership and feature check. Device health,
capacity readback and queue state wait for final preflight. The module
callbacks check delegation to the original owners.
`os.driver.ethernet.v4` admits a started link during PREPARE even with
outstanding TX. COMMIT on any CPU samples the used index up to
65536 times. Each sample restores credits for validated completions and
reports the remaining owners even on error. The kernel can submit queued
frames between samples. At the bound the kernel counts unconfirmed TX
as abandoned. CPU 0 validates late completions on a copy of the ledger
during final distribution preflight. A healthy NIC may still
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

## Shared Virtio transport

Polling rejects a clock regression and bounds a stationary clock at
1,048,576 consecutive unchanged samples, including on reset and GPU
commands. Completion wins a deadline tie. Interrupt waits also check for
a missed completion every 16 unsignalled wakes.

Every modern queue checks activation by readback on PCI and MMIO, and
drivers check the negotiated status before DRIVER_OK and require its
acceptance before publication. NEEDS_RESET and FAILED abort startup.
Legacy MMIO block omits FEATURES_OK.

Block, entropy, network, display, input and sound share a transport supporting split queues 0 through 3 on PCI
and MMIO. Setup checks the device limit and queue availability. Only
successful activation enables notification. PCI also checks the full
notification write against its BAR capability. Reset invalidates all four
destinations before the driver waits for status zero. The register model
in `tests/drivers/virtio_transport_tests.cpp` exercises these checks.

PCI capabilities are checked before the function is enabled. PCI requires
an ISR. Block and network also require space for capacity and the MAC
address respectively. The first supported representation of each capability
is used and reserved BAR values are ignored. Selected regions cannot
overlap. Common registers require four-byte alignment and every
notification address must be even. Block capacity needs at least eight
bytes aligned for two 32-bit reads. Network MAC bytes need no alignment.

Display devices can omit the PCI device configuration. Each capability
must fit its BAR and each access must fit the advertised length. MMIO
exposes the 256 bytes common to the Arm and RISC-V apertures. Reads of
arrays of 8-, 16- or 32-bit fields require natural alignment and return
host-order values. A change to the PCI byte or MMIO word generation retries
the whole sample, up to eight attempts. A failed read leaves its output
untouched. Legacy MMIO has no generation register. The shared reader
requires two identical samples within eight pairs on that transport. The
block driver uses this path for legacy capacity. GPU and input still claim
only modern devices. Input requires the selector, size and advertised payload to fit
before enabling its queue. Each axis size and its conditional payload
share one generation check. The GPU uses the optional configuration only
for host resize events. Reading and clearing those events requires two
aligned 32-bit registers. Without them manual mode changes still work.

## Failed block and entropy probes

The disk and RNG expose their static rings before publication. Neither
posts a request until a consumer starts I/O. On probe or publication
failure the module resets a claimed device and waits for status zero.
A temporary module allocation pins static rings through publication and
remains charged on failed reset. Coherent queues carry their own charge. This rollback precedes consumer ownership, so it also works for
read-only disks and legacy MMIO where clean shutdown is unavailable.

## Limits

- Display and input modules are never unloaded at run time: seat0 holds
  their devices (and the glue the USB host and class driver) for the rest of
  the boot. xHCI is polled, as are Malta's i8042 and virtio-gpu.
  Virtio input binds its own handle and PC PS/2 shares both rescue lines.

- `virtio-blk`, `nvme` and `ahci` have no exit because they can own the root.
  The `virtio-net` exit refuses
  while its link is active or still owns rings after a fault or failed
  reset. These modules stay loaded for the boot.
- An entropy driver that bound its interrupt line can no longer be unloaded:
  the kernel refuses an unload while a bound handler lies in module memory.
- There is no user-space unload request. `kmodload` issues the
  `load_module` system call, whose kernel handler routes ELF images to the
  native loader, but the native personality does not route that number to
  the handler: in a guest `kmodload` fails with `errno=38` (`ENOSYS`), which
  is why the module-files fixture image loads its module from the boot glue.
