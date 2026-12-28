# External Virtio block driver

`drivers/virtio/block.cpp` implements a real disk driver in ObfuscationOS. The
factory `os::drivers::probe_virtio_block()` returns a static-lifetime
`ok::driver::BlockDevice *` and does not change disk contents during discovery.
It consumes the exported Kernel SDK interface; the OS never compiles Kernel
sources to provide the driver.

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

The driver negotiates `VIRTIO_F_VERSION_1` on modern transports and the block
read-only/flush features. It exposes 512-byte sectors, submits up to 4 KiB per
request and implements `VIRTIO_BLK_T_IN`, `OUT` and `FLUSH`. A split descriptor
queue and bounce buffer have static lifetime, so timeout failure never releases
memory that a device may still access. It checks capacity, sector alignment,
completion indices, descriptor ids, returned lengths and the device status byte.
Legitimate device errors may complete with only the status byte; they return an
I/O error while leaving the queue usable. Successful reads require the full data.
A malformed completion or a request that outlives its deadline marks the
device failed; subsequent requests cannot reuse its queue. The deadline bounds
a device that has stopped, not a slow one: QEMU completes a request only when
its host I/O returns (a FLUSH is a host `fdatasync`), and the guest's
monotonic clock, host time under TCG, keeps running through a host stall. A
request therefore waits up to 120 s (`detail::request_deadline_ns`);
probe and reset handshakes, which only poll device registers, keep 5 s. The
former 5 s request deadline retired the disk whenever a host flush stalled
past it, and the mounted ext4 then failed every later write with EIO (OS
`docs/qualification/SMP_STRESS.md`). The Virtio RNG driver, whose request
waits on the host's random backend, uses the same request deadline and, like
this driver, retires its single static queue when a request outlives it. A
successful partial entropy reply consumes one head. Each subsequent request
rotates to a different head and buffer. An unexpected completion before
submission or a mismatched return retires the source. The device must
return a descriptor only once, even across a full rotation. A block
device is writable only when it also supports FLUSH. The driver does not
format a disk.

One typed block IRQ binding owns the request gate. Requests on any CPU
serialize the shared queue and bounce buffer with the shutdown health
snapshot. PREPARE returns busy immediately if a block or entropy request
owns its gate. Otherwise it checks the original writable disk and negotiated
FLUSH support. Drained preflight verifies live status, capacity, errors and
idle queue indices.

Block and RNG requests use a fresh completion per descriptor. The bottom
half owns the ISR while bound. A refused sleep falls back to polling with
the original deadline, leaving the binding intact. An immediately ready
bound request counts as interrupt driven. Retired IRQs, a missing binding
and `virtio_polling` count as polling in `OK_IRQ_COMPLETIONS`. This covers
late storage operations during seal. A bound waiter checks the used ring
after 16 unsignalled wakes to recover a missed interrupt. Polling stops
after 1,048,576 consecutive unchanged clock readings, including during
the final FLUSH and reset. A refused attachment is retried on
the next ordinary request. A failed removal keeps the IRQ bound and
prevents reset while the handler may still be running.

It relies on the coherent DMA model and identity/direct mappings of
these QEMU profiles. Physical board discovery, IOMMU mappings, noncoherent
cache maintenance, hardware SMP synchronization and multiple disks are not
claimed.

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
