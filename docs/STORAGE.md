# Persistent root filesystem

The boot archive carries the external Virtio, NVMe and AHCI block modules.
Boot checks writable disks in that order, then USB disks. PCI devices follow bus 0 slot
and function order, then ascending active namespace ID or port number.
The first ext4 signature at byte 1080 selects the volume. The kernel
`Ext4FileSystem` validates it. A mount or replay failure stops selection.
The release desktop also requires an executable `/init`. Discovery never
formats a disk. With no supported disk, development builds keep the archive
root. Without ext4, a supported whole FAT32 or exFAT volume can supply
`/media`. See [recovery](PACKAGES.md) for blank targets.

## Disk identity and partitions

`OK_BOOT_DISK name=NAME partition=N` identifies the selection. Zero means
the whole device. The existing `OK_STORAGE` line uses `source=virtio`,
`source=nvme`, `source=ahci` or `source=usb`. The boot inventory in `/run/disks` feeds
[devd](DEVICE_MANAGER.md). It exposes no raw access on ordinary images.

| Disk | Example | Stable key |
| --- | --- | --- |
| Virtio | `vda` | Original single Virtio device |
| NVMe | `nvme32n7` | PCI slot × 8 + function, then namespace ID |
| AHCI | `sata40p2` | PCI slot × 8 + function, then zero-based port |
| USB | `usb0` | Order in which the host set the disks up at boot |

A hole in the namespace list, an ATAPI port or removal of another disk
does not renumber a device. Moving hardware to another PCI address or
port changes its name. These names describe attachment points. Check the
physical target before formatting or moving a disk.

For each disk, probe the whole device first, then Linux data partitions in
table order. `modules/boot/partitions.hpp` checks primary MBR entries (type
0x83) and the primary GPT (revision 1, 92-byte header, up to 128 entries of
128 bytes, Linux filesystem GUID). It checks bounds and overlaps, verifies
both primary GPT CRCs and skips read-only GPT partitions. There is no
extended MBR traversal or automatic backup GPT repair. A partition view
bounds every transfer and translates the offset once. The filesystem sees
512-byte sectors. Partition table LBAs use the device's native logical size.

To make a **new** raw image with one or more existing volume images, run

```sh
python3 tools/partition_image.py --scheme gpt --out system.img rootfs.ext4.img
python3 tools/partition_image.py --scheme mbr --out pair.img blank.img rootfs.ext4.img
```

Use `--sector-size 4096` for a device reporting 4096-byte logical blocks.
The default is 512. Input volumes must be nonempty and sector aligned.
The tool prints offsets in native LBAs and refuses to replace an existing file.
Run filesystem checkers against the corresponding volume.

## Tagged block I/O

Use an SDK exporting `ok/driver/block_queue.hpp` and the matching
`BlockDevice::block_queue()` vtable. Rebuild the boot extension and all
modules together. The ABI number alone does not identify this change.
Whole disks and the selected partition expose the same queue limits. The
partition checks its extent before translating the starting sector.

A caller may submit reads and writes up to `limits().bytes` in multiples of
512. Each accepted tag owns a separate DMA buffer. Keep the caller's span
live until `poll_tag` returns success or an error. False means pending.
Completion order is independent of poll order. A used tag cannot be collected
twice. A busy refusal borrows nothing. Drain prior tags before submitting
FLUSH or an NVMe FUA write. These requests exclude successors until collected.
The same exclusion protects partial writes to 4096-byte native blocks.
Synchronous boot and recovery I/O also require an idle queue.

| Transport | Usable tags | Maximum bytes per tag | Durability |
| --- | --- | --- | --- |
| [Virtio](VIRTIO_BLOCK.md) | Up to 4 rings, 8 indirect or 2 direct requests per full ring | Up to 4096, bounded by segment size | FLUSH |
| NVMe | Up to 7 per allocated pair, shared by namespaces | 16384 or 8192 according to MDTS, less 4096 on 4 KiB media | FLUSH and per-write FUA |
| AHCI | Minimum of the port and device NCQ depths, otherwise 1 | 8192 on 512-byte media, 4096 on 4 KiB media | FLUSH CACHE or FLUSH CACHE EXT |

The smaller limit for 4 KiB media leaves space for both unaligned edges.
The block session may further constrain queue depth and transfer size.
A normal shutdown drains the filesystem before preflight. Preflight
rejects live tags. A final stop closes admission and fences or quarantines
DMA. Unfinished tags return errors and completed tags retain their results.
After a timeout, buffer reuse requires a confirmed DMA stop.

Bound queues use the kernel block IRQ binding. The poller serves local
interrupts and drains bottom halves. Where there is no spin service,
one line wait admits a top half. A latched signal is checked before waiting.
An unbound queue, a refused kernel wait or the final deadline check can
inspect hardware directly. The kernel's `wait_for_line` has no atomic
signal predicate. If a remote handler finishes between the last signal
check and halt admission, its signal survives but the waiter may sleep
until the next tick. To exclude that extra sleep, let the kernel check a
driver event sequence against an expected value during halt admission.

## PCI drivers and SDK limits

The modules in `drivers/storage/` use the OS PCI helper, the SDK's coherent
DMA allocator and the existing architecture barriers. Registers and DMA
fields are little endian. Only the CPU alias returned by the allocator
touches the shared buffers. Bus addresses come from the allocation and
the entire range must fit the mask. AHCI without CAP.S64A requests a
32-bit range. NVMe and 64-bit AHCI accept high addresses. If the SDK
cannot allocate under the mask, probing fails. A DMA32 allocation zone
in the existing coherent allocator would allow low-memory placement on
large machines. The SDK currently uses an identity DMA domain.

Each PCI module publishes up to 16 disks from up to four controllers.
Synchronous requests use a shared recovery buffer and may batch four
commands. Tagged I/O uses independent buffers. The driver never automatically
repeats a write. A failed stop keeps the DMA allocation charged.

- NVMe uses [Base 2.0e](https://nvmexpress.org/wp-content/uploads/NVM-Express-Base-Specification-2.0e-2024.07.29-Ratified.pdf),
  [PCIe transport 1.1](https://nvmexpress.org/wp-content/uploads/NVM-Express-PCI-Express-Transport-Specification-Revision-1.1-2024.08.05-Ratified.pdf)
  and the [NVM command set 1.0d](https://nvmexpress.org/wp-content/uploads/NVM-Express-NVM-Command-Set-Specification-1.0d-2023.12.28-Ratified.pdf).
  CC.EN transitions wait for CSTS.RDY using CAP.TO. The admin queue
  identifies the controller and checks the first 16 active namespace IDs.
  The driver accepts 512 and 4096 byte LBAs without metadata or protection
  information and requires a 4 KiB controller page. The boot extension passes
  its online CPU mask at acquisition. Set Features requests a queue pair
  per online CPU, up to 16. A smaller allocation or doorbell window selects
  one shared pair. Each CPU prefers its own pair and may use a free slot on
  another pair. Each pair has an independent device lock. Control operations
  close admission before synchronizing with each pair in turn. Requests use
  PRPs and private PRP lists. The INTx bottom half drains the completion
  queues on vector 0 and checks phase, queue and command ID. Command status
  belongs to one tag. A malformed completion or timeout fences all pairs.
  ABI 107 has no MSI-X allocation service. Supporting MSI-X needs a call to
  allocate, route and release a PCI vector with its device binding.
  Synchronous writes keep their original FUA policy. Tagged writes set FUA
  only when requested. FLUSH is explicit.
  Recovery waits for disable before clearing queues and checks namespace
  identity and geometry again. Shutdown requests normal notification,
  waits for SHST complete, then disables the controller.
- AHCI follows [Serial ATA AHCI 1.3.1](https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/serial-ata-ahci-spec-rev1-3-1.pdf).
  The module handles BIOS handoff, HBA reset, command and FIS engine stop
  and start, ATA IDENTIFY, plain DMA and NCQ. Both controller and device
  must support NCQ. Completion waits for the issued slots to leave PxCI
  and PxSACT. The INTx handler acknowledges port events and preserves
  errors for recovery. Each NCQ tag owns its command table, FIS, PRD and
  buffer. Only disks with FLUSH CACHE or FLUSH CACHE EXT are writable.
  ATAPI is ignored. A port error invalidates commands still outstanding
  on that port. Recovery stops both engines, uses COMRESET and checks the
  disk serial, geometry and queue depth before reuse. A lost
  link retires the port for this boot. Further I/O fails, even on replug.

All ten builds keep Virtio. ABI 107 supplies PCI configuration and BAR
windows on i386, x86_64, loongarch64, mips, mips64 and ppc. On aarch64,
arm32, rv64 and rv32 the new modules report absence. These boards need
the existing PCI config, uncached BAR window and INTx routing operations
implemented by the kernel. Many physical PCs place NVMe behind a bridge.
For those, extend `PciFunction` with a bus number and expose reachable
bus ranges, bridge-safe BAR windows and interrupt routing for that address.
The OS currently probes only bus 0. Physical machines remain unqualified.

## Controller checks

`scripts/qemu_distro.py` and `scripts/qemu_desktop.py` take
`--storage virtio|nvme|ahci` (default Virtio). Their xmake tasks accept
`--storage=nvme` or `--storage=ahci`. The Python launchers also accept
repeated `--extra-disk nvme=FILE` or `--extra-disk ahci=FILE`.
Each extra image uses QEMU snapshot mode. Normal discovery order still
applies, so use blank extra disks to avoid selecting another ext4 root.
The automated distro check requires the requested storage source.
The x86 IDE boot loader remains separate from the root disk.

The hosted `test_storage` in `tests/tools/test_desktop_drivers.py` runs
both PCI register models. The Virtio model runs in `test_block_shutdown`.
They count device notifications and interrupts for reordered batches,
inject failures and late DMA, and check outstanding shutdown.
`test_native_shutdown_storage.py` probes images from
the partition tool and exercises the storage seal. For guest verification
run both controllers with the durable, persistent, FAT, package and
installer scripts using `--storage`. Verify the reported name, controller
and partition, `devctl list`, sync and reboot persistence, and a clean halt.
Compare one and several CPUs with simultaneous reads and writes. Exercise
Virtio on both buses with MQ, EVENT_IDX and INDIRECT_DESC enabled and
disabled, including legacy MMIO. Verify IRQ delivery, queue wrap and
durability after a flush or FUA write. Check timeout and shutdown with
requests in flight on disposable images. Include mixed disks, sparse namespaces including
a 4 KiB namespace, ATAPI alongside SATA, and removal of a SATA data disk.
Check the sealed filesystem offline with `e2fsck -fn`.

## Format and platform scope

`rootfs-ext4` creates the **journalled** image: 4 KiB blocks, 256-byte inodes,
initialised inode tables and journal, and the explicit features
`has_journal,extent,filetype,sparse_super,large_file,metadata_csum,dir_index`
with a 4 MiB internal journal (32 MiB image). The kernel mounts it with its
durable writer: every operation is one JBD2 transaction in ordered mode, a
mount replays committed transactions and reclaims orphans, and the writer
keeps `metadata_csum`, grows extent trees and turns large directories into
htrees (Kernel `docs/qualification/EXT4_DURABLE_WRITER.md`).

`rootfs-ext4-legacy` keeps the previous **non-journalled** image
(`extent,filetype,sparse_super,large_file`) for the retained qualification
lanes; `rootfs-release` and the Linux stat fixture still use it. That writer
does not implement journalling, checksums or directory indexes, supports
inline extent mutation (four physical runs), sparse holes, regular files, hard
links, rename and ordinary directories, and marks the volume unclean while
dirty (Kernel `docs/modules/ext4-storage.md`).

Image tools are explicit: configure `--e2fsprogs_build=DIR
--e2fsprogs_manifest_sha256=HEX` to use the pinned e2fsprogs 1.47.2 host
build, made once with

```sh
python3 tools/e2fsprogs.py build --archive /path/to/e2fsprogs-1.47.2.tar.xz --out /new/e2fsprogs-1.47.2
```

(the archive must match `ports/e2fsprogs/port.json` and the ledger pin; the
command prints the manifest SHA-256). Without that option `mke2fs`, `e2fsck`
and `debugfs` come from `PATH`. Guest root ownership and modes are applied
with debugfs so libext2fs rewrites the inode checksums, then `e2fsck -fn`
checks the image. No Linux kernel is involved.

The Linux-activated 1 KiB journalled image (`rootfs-ext4-journalled`, pinned
Linux image) uses the separate `--journal_root=mounted-metadata` lane.
PREPARE refuses this layout because the borrowed `/dev`, `/sys` and
`/proc` children prevent clean retirement of the owned root.

Real Virtio disk transports cover all ten profiles: i386, x86_64, ARM32,
AArch64, RV32, RV64, LoongArch, MIPS, MIPS64 and PPC. Malta uses its PCI host
bridge through uncached KSEG1; ppce500 uses the Kernel SDK PCI mapping and
bridge windows. Disk discovery and
queue transfer are OS drivers, not kernel architecture dispatch.

## Keep data across sessions

Build a matching Kernel SDK and OS image, then create an initial disk once:

```sh
xmake -y -b distro_image
xmake -y -b rootfs-ext4
xmake qemu-distro --fs=ext4 --persist --interactive
```

The persistent task reuses an existing image without regenerating it. Inside
`oksh`, save or inspect a file and flush before closing the VM:

```text
notes /home/my-note.txt Saved in ext4
mv /home/my-note.txt /home/saved.txt
ln /home/saved.txt /home/alias.txt
cat /home/alias.txt
sync
```

Notes defaults to `/home/notes.txt` and calls fsync after saving. The default
non-persistent QEMU task uses a scratch copy. An explicit `rootfs-ext4` build
recreates the generated image; it is not an upgrade operation for a data disk.
For an installed toolchain without bundled QEMU, invoke the Python runner with
`--qemu /usr/bin/qemu-system-...` and the same `--persist --interactive` flags.

On the journalled image operations are atomic and commit in batches: after
a crash or power cut the next boot replays the journal and reclaims unlinked
open files, and lands on an operation boundary that ended a batch; no offline
repair is needed. A batch commits on `sync` or any fsync (Notes calls fsync),
after 32 mutating operations, after 5 s of age (the kernel's housekeeping pass
checks once a second, also when the system is idle), and on memory or journal
pressure; so up to one uncommitted batch can be lost.
Reading alone does not start a batch: an access time a read moves is written
with the next commit that something else causes, so a crash can lose it.
File data is cached in kernel pages and written back at each commit (data of
new blocks before the commit, overwrites after it). `sync` also empties the
journal and clears needs_recovery, so `e2fsck -fn` on a synced image is
clean.

For `service-ctl halt`, `reboot` and `poweroff`, PREPARE checks the selected
action, original mount and device identity, saved geometry and gated
transport health. It returns busy if the request gate is held and performs
no flush or detach. The live durable writer report waits until preflight.
Drained preflight checks live geometry, ownership and queue idleness.
A dirty raw recovery disk must complete FLUSH here, before IRQ closure.
Seal rejects subsequent dirt. For a durable writer, seal detaches `/run`,
freezes the volume in place, clears needs_recovery and stops the disk.
Success reports `OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed
platform=0 writer=durable`.

The legacy non-journalled filesystem marks itself unclean before mutation and
clean after successful synchronization when no unlinked open inode remains.
After an interrupted write/session on it, repair offline with `e2fsck -f
image` before mounting again; it has no crash-atomic guarantee.

## Reproduce device/filesystem acceptance

```sh
python3 scripts/test_persistent_ext4.py --arch x86_64 \
  --qemu /usr/bin/qemu-system-x86_64 \
  --kernel build/x86_64/debug/distro/kernel.bin \
  --rootfs build/x86_64/debug/rootfs.ext4.img \
  --out build/x86_64/debug/persistence
```

This starts two separate QEMU instances using the same writable disk: native
`/init`/POSIX acceptance, save, file/directory rename, hard links, sync, reboot
and read+sync. It requires the real ext4
mount marker, runs `e2fsck -fn` after each VM, and checks the saved bytes with
`debugfs`, including shared inode identity, link counts and removal of old names. The original rootfs image is untouched; logs and a verified copy are
written beneath `--out`. This is QEMU execution, not physical-board validation.

## Journalled root: kill and replay

```sh
python3 scripts/test_durable_ext4.py --arch x86_64 \
  --qemu /usr/bin/qemu-system-x86_64 \
  --kernel build/x86_64/debug/distro/kernel.bin \
  --rootfs build/x86_64/debug/rootfs.ext4.img \
  --out build/x86_64/debug/durable
```

The baseline boot writes files, a hard link and a symlink and syncs; each of
three rounds then types a burst of creates and kills QEMU after a seeded
delay without syncing; batched creates survive as a prefix up to the last
committed batch. Another boot creates three files and idles 9 s before the
kill: housekeeping must have committed them by age. A final boot halts with
`service-ctl halt`, which must seal the volume clean (no needs_recovery,
empty journal) without a `sync`. With `--cpus N` the same gate boots N vCPUs; on x86_64, aarch64 and
rv64 every kernel report must show N CPUs online, no lock violation and
every lock-check counter 0, while the shell's file traffic reaches the
durable writer through free (BKL-less) syscalls. The next boot must report `OK_STORAGE ...
writer=durable ... replayed=N`, keep the baseline, show a prefix of the burst
(creates are atomic and ordered), and leave `e2fsck -fn` clean after `sync`;
debugfs must agree with the guest's listing. A QEMU kill keeps every write
QEMU had issued; losing unflushed device caches is modelled by the Kernel's
hosted power-cut matrix, not here. This is QEMU execution, not a physical
power cut.
