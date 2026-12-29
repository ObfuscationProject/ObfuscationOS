# Persistent root filesystem

The OS discovers an external Virtio block device, checks for ext4, and asks the
kernel `Ext4FileSystem` to mount it. The OS selects root mount policy; filesystem
parsing and VFS mechanisms stay in the Kernel SDK. Unsupported ext4 metadata is
an error, never a reason to format the device. The release desktop requires
a usable ext4 disk with an executable `/init`. Boot stops with instructions
to attach a writable disk if this fails. Only development builds fall back to
an archive rescue root on missing disks or non-ext4 images.

## Format and platform scope

`rootfs-ext4` creates the **journalled** image: 4 KiB blocks, 256-byte inodes,
initialised inode tables and journal, and the explicit features
`has_journal,extent,filetype,sparse_super,large_file,metadata_csum,dir_index`
with a 4 MiB internal journal (32 MiB image). The kernel mounts it with its
durable writer in ordered mode. Several operations can share one JBD2
transaction. A mount replays committed transactions and reclaims orphans, and the writer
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
