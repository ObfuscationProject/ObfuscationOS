# Packages, installer and rollback

WT3.4 (`feat/packages-installer`). Design: [PACKAGES](../PACKAGES.md) and
[decision 0005](../decisions/0005-package-format.md). No kernel change in
either round; the OS consumes each profile's exported debug Kernel SDK.

## Round 2: kernel main 92d4885 (module ABI 88), guest format, clean halt

The branch merged OS main c1ae377 (drivers-as-modules, ABI 87) and
`feat/display-input-drivers` 3a12ed6 (ABI 88); the SDKs were re-exported
from kernel main 92d4885. The recovery image follows `distro_image` and
loads its drivers as native modules from the boot archive.

New in this round:
- **Guest mkfs.** `ports/e2fsprogs` builds `mke2fs` and `e2fsck` 1.47.2 as
  static musl programs for all ten profiles (`tools/ports.py` configure
  recipe: a `linux/unistd.h` shim, `lseek64` preset for musl 1.2.5, and a
  patch that completes short `pread`/`pwrite` transfers). The recovery image
  publishes a disk without a filesystem as the regular file `/disk/vda`
  (`modules/boot/recovery_disk.hpp`), and `pkg format /disk/vda` runs
  `mke2fs` with the product root's features and `e2fsck -fn`. The installer
  gate no longer needs `rootfs-blank`.
- **Clean halt everywhere in the installer.** `service-ctl halt` seals the
  durable volume where it is mounted (the root, or `/target` on the recovery
  image) and flushes the raw disk; every installer boot ends with a clean
  halt, and the host requires no `needs_recovery`, an empty journal and a
  clean `e2fsck -fn`.
- **Bare command names.** oksh looks in `/usr/pkg/bin` after `/bin`; the
  gates run `greet` and `greet-extra` by name.

Results (QEMU 10.2 TCG, debug, one vCPU):

| Profile | Package gate, 6 boots (6ab1116 / e09c79b) | Installer gate on a host-made blank volume, 2 boots (6ab1116) | Installer gate with guest format, 3 boots (e09c79b) |
| --- | --- | --- | --- |
| i386 | pass / pass | pass | pass |
| x86_64 | pass / pass | pass | pass |
| aarch64 | pass / pass | pass | pass |
| arm32 | pass / pass | pass | pass |
| rv64 | pass / pass | pass | pass |
| rv32 | pass / pass | pass | pass |
| loongarch64 | pass / pass | pass | pass |
| mips | pass / pass | pass | pass |
| mips64 | pass / pass | pass | pass |
| ppc | pass / pass | pass | pass |

20/20 at 6ab1116 (the merge with the /target seal) and 20/20 at e09c79b; the
guest-formatted volume has exactly the product root's features, 4 KiB
blocks, 256-byte inodes and the ObfuscationOS label on every profile.
Hosted: `test_package_manager` 20/20; the whole OS hosted suite passes module
by module (153 of 154 modules exit 0; `test_linux_stat_oracle` runs no tests
when invoked alone). The kernel's Linux ext4 round trip
(`scripts/test_ext4_linux_roundtrip.py` at kernel main 92d4885, unchanged)
passes: 29 PASS lines, `e2fsck -fn` clean at every step. Receipts:
ObfuscationEvidence `receipts/ObfuscationOS@6ab1116/feat/packages-installer/` and
`receipts/ObfuscationOS@e09c79b/feat/packages-installer/`.

Findings of round 2:
- Global objects with virtual nodes must be constant-initialized: the
  boot image runs no dynamic initializers, and a non-constexpr constructor
  left the raw disk's vtables empty (a kernel fault at the first lookup).
- Linux `write` on the raw disk node transfers at most one page per call;
  e2fsprogs' `unix_io` treated a short `pwrite` as an error (the patch
  completes the transfer).
- Without a realtime clock (a blank disk gives the recovery image no
  provisional time) `time()` is not meaningful; `pkg format` stamps the
  volume with a fixed epoch (`SOURCE_DATE_EPOCH`, 2025-01-01) so the host
  `e2fsck` sees no future timestamps.
- Without `/dev/random`, libuuid makes time-based UUIDs and looks up a MAC
  address through a UDP socket; afterwards the kernel refused the halt on
  ppc and loongarch64 (EOPNOTSUPP, raised before the OS producer and
  storage preflights run; this is consistent with the kernel's
  `Kernel::shutdown_preflight_producers` check that refuses once native UDP
  producers were active, but the refusing check was not isolated). With
  UUIDs fixed on the command line the same boot halts clean; `pkg format`
  now passes `mke2fs` UUIDs from `getrandom`. No kernel change was made.

## Round 1: kernel main ddd5c61 (module ABI 86)

## Model tests (hosted, no guest)

`tests/tools/test_package_manager.py` (run by `xmake artifact-test`; needs a host C
compiler) — 19 tests:

- `tools/okpkg.py`: Ed25519 against RFC 8032 tests 1–3 and, when installed,
  the `cryptography` module; a non-canonical S is refused; package round
  trip; refusals of escaping symlinks, set-id modes, bad names, versions,
  exports and over-long components; version order.
- `lib/okpkg` in C under ASan and UBSan (`tests/packages/okpkg_cli.c`):
  SHA-512 against hashlib at the block boundaries, Ed25519 against the Python
  reference with flipped signature and message bytes and S + L, and the same
  accept/refuse decisions as the reference for 13 malformed packages, 4
  malformed indexes, versions, paths and names; the formatter.
- `apps/pkg` built for the host against a temporary root: install, a repeated
  install, upgrade, rollback both ways, an upgrade over two versions (only
  `cur` and `prev` stay unpacked), list, info, remove (the accepted serial
  survives); refusals for a modified index, a modified package, an untrusted
  key, another architecture, a missing package, a replayed older index, a
  downgrade through install, rollback without a previous version, and export
  conflicts with a foreign file and another package; a fault at each of the
  transaction steps of install, upgrade and rollback, then
  `recover` must roll back before the commit point and forward after it, the
  store invariants must hold (no record, no staging tree, unpacked versions
  equal to cur and prev, exports equal to cur's, `pkg verify` clean) and the
  invariants are checked before retry and the operation must complete when repeated; `bootstrap` of a system package
  (refused on a non-fresh root and on an existing file); the installer path
  from a staged recovery tree (base system with exact modes, then a store
  package).
- `tools/recovery_repo.py` and `build_packages.admit` on a stand-in build:
  manifest pin, profile and inventory checks, the recovery tree (rescue
  root, pkg, key, `/target`, the signed repository with `base` as a system
  package whose `tmp` is 1777), mkarchive accepts it, and a signing key that
  does not match the trusted key is refused.

## Guest execution (QEMU 10.2 TCG, debug, one vCPU)

`scripts/test_packages.py` on `rootfs-ext4` built with `--packages_build`
(6 boots; every boot ends with `sync` and a QEMU kill, then `e2fsck -fn`
and debugfs check `cur`/`prev`):

1. a modified index (signature) and a modified package (hash) are refused;
   greet 1.0 installs from `/srv/repo1` and runs;
2. after the power cut greet 1.0 is still installed; `pkg upgrade` from
   `/srv/repo2` installs 2.0 (with the new export greet-extra); the older
   serial-1 index is refused as a replay; `pkg verify` passes;
3. 2.0 survived; `pkg rollback greet` returns to 1.0 and removes greet-extra;
4. 1.0 survived; a rollback interrupted before its commit point is cut;
5. `pkg recover` rolls it back (1.0); a rollback interrupted after its commit
   point is cut;
6. `pkg recover` rolls it forward (2.0); `pkg verify` passes.

`scripts/test_installer.py` (2 boots): `recovery_image` boots on the empty
journalled `rootfs-blank` volume and reports `OK_RECOVERY target=/target
filesystem=ext4 writer=durable`; `pkg -R /target -r /srv/recovery bootstrap`
lays down `base 0.1.0` (52 entries), `pkg -R /target install greet` installs
2.0, `pkg -R /target verify` passes and a second bootstrap is refused; after
the cut `e2fsck -fn` is clean and debugfs shows `/init`, `/bin/pkg`, the
records and the modes `/tmp` 01777, `/root` 0700, `/etc/accounts.db` 0600.
The ordinary distribution kernel then boots that disk as its durable root:
the console starts from the installed `/init`, `pkg list` shows base and
greet, greet runs and `pkg verify` passes.

## Results

OS d8fb9cc, kernel main ddd5c61 SDKs (debug), packages builds from the
cached musl 1.2.5 sysroots (ppc through the pinned clang 18 frontend),
pinned e2fsprogs 1.47.2 for the images:

| Profile | Package gate (6 boots) | Installer gate (2 boots) |
| --- | --- | --- |
| i386 | pass | pass |
| x86_64 | pass | pass |
| aarch64 | pass | pass |
| arm32 | pass | pass |
| rv64 | pass | pass |
| rv32 | pass | pass |
| loongarch64 | pass | pass (rerun: the first QEMU died with SIGSEGV during boot, a host fault) |
| mips | pass | pass |
| mips64 | pass | pass |
| ppc | pass | pass (rerun: the first image build lost a python3 process to SIGSEGV, a host fault) |

The whole OS hosted suite (`tests/tools`, x86_64 SDK) passes module by
module: 152 of 153 modules exit 0 and `test_linux_stat_oracle` runs no tests
when invoked alone; one python3 process for the whole discovery died with
SIGSEGV twice on this host, in unrelated suites that pass alone.

10/10 profiles pass both gates; `e2fsck -fn` was clean after every one of
the 80 boots. Hosted: 19/19. Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@d8fb9cc/feat/packages-installer/`.

## Findings

- `sync(2)` commits only the durable root: on the recovery image the
  volume at `/target` was committed only by age, so a cut within 5 s lost the
  last batch (greet's `cur`). `pkg` now ends every phase with an fsync of its
  state directory (`/var/pkg`), which commits the volume it lives on.
- The Linux personality returns EOPNOTSUPP for chmod on these paths, so
  `pkg` runs with umask 0 and gives directories their exact mode at mkdir.
- musl's printf family pulls the long double conversions, which do not
  link on MIPS64 without the binary128 runtime; the tools format without
  stdio (`lib/okpkg/src/text.c`).

## Limits (round 1; guest formatting, the recovery halt and bare command names are lifted in round 2)

- The installer needs an empty journalled volume made on the host
  (`rootfs-blank`): there is no guest mke2fs until the e2fsprogs guest port
  (WT2.4). The recovery image cannot run `service-ctl halt` (the clean seal
  is root-only); its gate ends with a power cut after pkg's commits.
- Exported commands are run by path (`/usr/pkg/bin/greet`): oksh runs only
  `/bin/NAME`.
- No dependencies, configuration files outside the store, network
  repositories or key rotation. Physical hardware, SMP guests and release
  mode are not claimed.

### Ordered cut and contention model

`test_cut_and_contention_model` pauses the hosted manager at lock acquisition,
creation, each short write, rename, symlink, unlink, mkdir, rmdir and flush.
It checks both competing lock modes at every boundary. The first manager
can be either writer. Nonblocking losers have no effect, shared readers can
overlap, and nonoverlapping commands run in sequence. Each distinct ordered
filesystem prefix becomes a recovery input. The test also interrupts recovery
until no new states appear, injects errors at every operation flush and checks
the serial, links, tree, exports and a second recovery before retry.
The switch, removal and HTTP models exhaust inodes and blocks at each
allocation, cut the failure paths and recover every distinct prefix with
each budget still zero. Creating a name can require a directory block.
Overwriting an existing name and removing entries can still proceed. This models
the durable writer's ordered operations. Device persistence and journal replay
still require guest cuts and offline filesystem checks.

The current guest gate needs a fresh run after the change to `prev`.
Before the rollback commit in boot 4, `cur` is 1.0 and `prev` is 2.0.
After publication in boot 5, both links are 2.0. The prepared `prev.tmp`
points to 1.0 at both cuts. Boot 6 should finish with `cur` at 2.0 and
`prev` at 1.0. The hosted rollback test checks these intermediate states.

`test_two_managers_in_both_orders` runs a second installer after every
distinct prefix of the first, including normal completion. Both repository
orders must preserve the accepted serial and the correct rollback target.
Each read command also holds its lock while real readers and writers try
to enter. Only other readers may proceed.

The download model also cuts the combined HTTP upgrade and the separate
update followed by on-demand download. It covers creation of private
download files, short writes, cache selection, the local transaction and
interruptions of recovery. A recovered snapshot may omit an unfetched
archive. Every visible archive must match its signed row in full.
