# External Virtio block driver

`drivers/virtio/block.cpp` implements a real disk driver in ObfuscationOS. The
factory `os::drivers::probe_virtio_block()` returns a static-lifetime
`ok::driver::BlockDevice *` and does not change disk contents during discovery.
It consumes the exported Kernel SDK interface; the OS never compiles Kernel
sources to provide the driver.

The ordinary image uses one Virtio disk, `vda`. The installation kernel
can also request `vdb`. Its queue is independent. Both disks stay with the
same module through shutdown. See [disk selection](STORAGE.md).

The transport is selected at compile time. ARM32/AArch64 and RV32/RV64 scan their
QEMU virt Virtio MMIO apertures and support legacy version 1 and modern version
2. x86/i386, LoongArch, MIPS/MIPS64 Malta and PPC ppce500 use the modern PCI
capabilities of transitional or modern Virtio block devices. PCI discovery
scans bus 0 through `ok/arch/pci_config.hpp`. The kernel handles the
configuration register byte order on every board. All drivers place BARs
in the window defined by `ok/arch/pci_window.hpp`, one MiB per slot. On
x86 that is `0xe0000000..0xe2000000`: no RAM lies there at any `-m` size, and
the kernel maps it uncached in every address space. Until kernel 85fac89 the
drivers used `0x30000000`, which is RAM on a machine with more than 771 MiB:
the BAR was hidden and the disk did not start. LoongArch uses
`0x50000000..0x52000000`, separately from the GUI input BAR window.

Before a driver places its BARs it checks that nothing else decodes its slot's
MiB (`drivers/pci/window.hpp`): BARs and bridge windows on bus 0, and the PCIe
configuration space of a q35 board. On x86 SeaBIOS puts a 256 MiB BAR, such as
`-device VGA,vgamem_mb=256`, over the whole window. The driver then takes the
slot's MiB in a second window, `0xf8000000..0xfa000000`. Only when that is
covered as well does it refuse to load
(`OK_DRIVER_MODULE name=virtio-blk state=failed reason=pci-window-covered`), and
a refused disk driver stops the boot. The scan never writes another
function's registers. Even in a device's own slot the scan reserves the
largest BAR extent allowed by alignment and the PC's fixed mappings.
Drivers pack BARs down from the top of each MiB so small allocations
usually lie inside the slot, where alignment proves they cannot extend
into the next one. A BAR at a highly aligned boundary can still make
a usable window appear occupied.

Before disabling decoding, each driver saves the command and all six BAR
dwords. If placement or Virtio capability validation fails, it restores
both halves of wide BARs with decoding disabled, restores the changed
command bits last and discards tentative mappings. Virtio keeps the
snapshot through publication and retains it for unload. A failed probe after device
access must confirm reset before restoring PCI configuration. An
unconfirmed reset leaves the claim and any queue memory quarantined.
xHCI keeps rollback available through controller preparation, before
enabling DMA. If halt or reset cannot be confirmed, rollback leaves bus
mastering disabled. Once attached, device reset and DMA retirement govern teardown.

`tests/tools/test_pci_window.py` runs the check on a model of a bus.
`scripts/test_memory_sizes.py` boots an image with a list of `-m` sizes and
requires the disk, entropy and network drivers, the mounted root and a shell
that writes and reads a file.

Malta uses PCI BAR addresses `0x10000000..0x12000000` through the GT64120 memory
window, accessed by the CPU through uncached KSEG1. The GT configuration index
is little-endian; its configuration data dword follows the native big-endian
CPU layout established by the QEMU kernel loader. MIPS64 KSEG1 pointers are
sign-extended. DMA descriptors use physical RAM addresses with the KSEG bits
removed. Device BAR registers, requests and split rings use the modern Virtio
little-endian format on both MIPS profiles.

The ppce500 Kernel boot artifact reserves supervisor TLB1 slot 2 for the
uncached, guarded PCI window at `0xc0000000..0xd0000000`. Its host bridge outbound
window maps that CPU range to the same PCI addresses, and its inbound window
maps PCI `0..0x10000000` to RAM at the same addresses. Block BARs use
`0xc0000000..0xc2000000`. The configuration index is native big-endian at CCSR
`0xe0008000`, while configuration data and device registers are little-endian.
The queue uses identity-mapped RAM within the 256 MiB DMA window. These host
bridge mappings are essential Kernel platform support; the block driver remains
an external OS SDK consumer.

Use `virtio-blk-device` on the ARM/RISC-V runners and `virtio-blk-pci` on the
remaining profiles. No architecture falls back to an in-memory fake disk.

The shared Virtio configuration reader samples both halves of capacity
together. On PCI and MMIO version 2 it checks the configuration generation.
On legacy MMIO it compares two complete samples without reading the reserved
generation offset. Eight unsuccessful attempts fail the probe.

The driver follows the [Virtio 1.2 split-ring and block device specification](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html).
It negotiates VERSION_1 on modern transports and accepts RO, FLUSH,
SIZE_MAX, SEG_MAX, MQ, EVENT_IDX and INDIRECT_DESC when offered. Each
request uses one data segment of at most 4 KiB and a whole number of
512-byte sectors. A device without FLUSH stays read-only. FUA is unavailable.

The [tagged queue](STORAGE.md#tagged-block-io) uses up to four request rings
on both transports. Without MQ it uses ring zero. Each CPU prefers its own
ring modulo the ring count. Each ring uses eight entries, or four on smaller
devices. Indirect descriptors consume one head per request. Direct mode
reserves three descriptors per request, including space for the data segment.
Each tag owns its header, bounce buffer, status and chain. The module obtains
coherent queue memory and uses its bus address even when the CPU alias differs.
Standalone static probes use the QEMU profile's direct mapping.

EVENT_IDX compares the device's requested index with the old available
index on each single-head publication. The driver arms the next used
index before checking the ring again. Without EVENT_IDX, ring flags
control notification suppression. Both paths order descriptor writes
before publishing and completion reads after sampling the used index.

It checks capacity, sector alignment,
completion indices, descriptor ids, returned lengths and the device status byte.
Legitimate device errors may complete with only the status byte; they return an
I/O error while leaving the queue usable. Successful reads require the full data.
A malformed completion or a request that outlives its deadline marks the
device failed. Subsequent requests cannot reuse its queue. QEMU completes a
request only when host I/O returns. A FLUSH can wait for a host `fdatasync`
while the guest's monotonic clock continues to advance. A request therefore
waits up to 120 s (`detail::request_deadline_ns`). Probe and reset handshakes
keep their 5 s deadline. The
former 5 s request deadline retired the disk whenever a host flush stalled
past it, and the mounted ext4 then failed every later write with EIO (OS
`docs/qualification/SMP_STRESS.md`). The Virtio RNG driver, whose request
waits on the host's random backend, uses the same request deadline and, like
this driver, retires its queue storage when a request outlives it. A
successful partial entropy reply consumes one head. Each subsequent request
rotates to a different head and buffer. An unexpected completion before
submission or a mismatched return retires the source. The device must
return a descriptor only once, even across a full rotation. A block
device is writable only when it also supports FLUSH. The driver does not
format a disk.

One block IRQ binding owns the gate for publication, harvesting and
shutdown. The gate is released between calls. A poll can consume used
entries for any tag on any ring and leaves each result for its owner.
The synchronous path uses the same chains and excludes tagged traffic.
PREPARE checks writable FLUSH support. Drained preflight verifies live
status, capacity, errors and idle indices on every ring. Stop detaches the
IRQ before resetting. On timeout or malformed completion the driver
retires the device and keeps queue memory pinned even if reset fails.

The bottom half owns the ISR while bound. It posts a signal that persists
across the readiness check and interrupt wait. A refused attachment is
retried on the next submission. The synchronous path uses the kernel
completion counters. A refused sleep falls back to polling under the
original deadline. Explicit `virtio_polling` also keeps requests unbound.
A stalled clock is bounded by 1,048,576 unchanged samples.

## SDK consumer hardware tests

For example, with a matching freshly exported debug SDK:

```sh
python3 scripts/test_virtio_block.py \
  --arch x86_64 \
  --kernel-sdk ../ObfuscationKernel/build/sdk/x86_64/debug \
  --toolchain ../ObfuscationKernel/toolchains/x86_64-elf \
  --output /tmp/virtio-block-x86
```

The same runner supports all ten profiles; use the matching SDK and toolchain.
MIPS retains QEMU's Malta `24Kf` default, MIPS64 uses `MIPS64R2-generic`, and PPC
uses the `ppce500` e500v2 default. Add `--modern-mmio` on ARM or RISC-V to exercise
MMIO version 2 independently of QEMU's legacy default, or `--modern-pci` on PCI
profiles to exercise a device with its legacy interface disabled. PPC requires
an SDK exported after the boot artifact gained the PCI TLB and ATMU mappings.

The probe validates SDK contents and compiler identity, extracts exactly one
`boot.S.o` member from the SDK boot archive, and compiles only OS-owned sources.
It creates its own scratch disk, checks multi-request reads/writes and queue
wrapping, flushes, starts a new VM and reads the persisted bytes, then checks a
read-only disk, a one-shot QEMU `blkdebug` read error with queue recovery, and an
absent device. The host compares the entire disk after
every VM and rejects changes outside the intended 16-sector region. These are
direct block-driver tests; filesystem/VFS/POSIX persistence is validated by the
separate distribution integration tests.
