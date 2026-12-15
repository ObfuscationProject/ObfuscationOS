# Packages, installer and rollback

WT3.4 (`feat/packages-installer`) against kernel main ddd5c61 (module ABI 86,
UAPI 0.17.0), consumed as the exported debug Kernel SDK of each profile. No
kernel change. Design: [PACKAGES](../PACKAGES.md) and
[decision 0005](../decisions/0005-package-format.md).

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
  six transaction steps of install, upgrade and rollback (17 cases), then
  `recover` must roll back before the commit point and forward after it, the
  store invariants must hold (no record, no staging tree, unpacked versions
  equal to cur and prev, exports equal to cur's, `pkg verify` clean) and the
  operation must complete when repeated; `bootstrap` of a system package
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

## Limits

- The installer needs an empty journalled volume made on the host
  (`rootfs-blank`): there is no guest mke2fs until the e2fsprogs guest port
  (WT2.4). The recovery image cannot run `service-ctl halt` (the clean seal
  is root-only); its gate ends with a power cut after pkg's commits.
- Exported commands are run by path (`/usr/pkg/bin/greet`): oksh runs only
  `/bin/NAME`.
- No dependencies, configuration files outside the store, network
  repositories or key rotation. Physical hardware, SMP guests and release
  mode are not claimed.
