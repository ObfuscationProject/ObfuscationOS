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
currently scans bus 0. Every PCI driver of the distribution places its BARs in
the window the kernel names in `ok/arch/pci_window.hpp`, one MiB per slot. On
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
a refused disk driver stops the boot. The kernel serializes configuration accesses
across modules. The scan bounds foreign BARs by alignment without touching
their decoding. Each driver packs its own BARs downwards from the end of
the selected window. `tests/tools/test_pci_window.py` runs
the check on a model of a bus.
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
device is writable only when it also supports FLUSH. The driver does not
format a disk.

The driver runs one queue on the boot CPU. The kernel starts its interrupt
service before it mounts the root, so the first request, which reads the
superblock, binds the device's line, and every request sleeps in the kernel's
idle wait. The bottom half reads the ISR and, when the device had raised its
interrupt (a PCI INTx line is shared), signals the request, which rechecks
the used ring only after its own line fired, not on ticks or other lines.
Without the service or a line, or with the `virtio_polling` build option,
requests are polled; the kernel counts every wait by how it waited
(`OK_IRQ_COMPLETIONS`). It relies on the coherent DMA model and identity/direct mappings of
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
