# 0005: OAP packages, a signed index and symlink generations

Date: 2026-12-15. Status: accepted. The format was called OKPKG (`.okpkg`)
until 2026-12-30. It got its present name before the first published
package, so no tool reads the old one.

## Decision

- ObfuscationOS has its own package format, `OAP 1`: a text manifest
  (identity, layout, every directory, file and relative symlink with its
  mode, size and SHA-256, and the exported commands) followed by the file
  payloads in manifest order. No compression and no archive library.
- A repository is a directory with `INDEX`, `INDEX.sig` and the packages.
  `INDEX` names the architecture, a serial and every package's size and
  SHA-256; `INDEX.sig` is an Ed25519 signature (RFC 8032) of `INDEX` by a key
  the system trusts (`/etc/pkg/keys/<key id>.pub`). A package is trusted only
  through a verified index; a serial older than one the root has accepted is
  refused, so a stale index cannot be replayed to downgrade.
- Store packages unpack into `/var/pkg/store/NAME/VERSION` and are made live
  by renaming one relative symlink, `NAME/cur`. The previous version stays
  unpacked as `NAME/prev`, so rollback is the same rename and needs no
  repository. Exported commands are symlinks in `/usr/pkg/bin` that resolve
  through `cur`. A transaction record (`/var/pkg/txn`) written before any
  change lets `pkg recover` roll an interrupted switch back (before the
  rename of `cur`) or forward (after it).
- System packages (the base system) are laid down at their own paths only
  by `pkg bootstrap` on a fresh root: the installer path.
- The guest tool `pkg` and `lib/oap` are static musl C (decision 0001), like
  the network programs; the host tool `tools/oap.py` is the reference
  implementation and signs with pure-Python Ed25519.

## Why

- The OS root is journalled ext4 on the kernel's durable writer: every
  operation is atomic and operations commit in order, and rename over an
  existing name is one operation. One symlink rename is therefore an atomic
  version switch that survives a power cut, and the store keeps both
  versions without copying the live tree. Overwriting files in place would
  need per-file backups and could not be atomic across files.
- Existing formats were considered. `.deb`/`.rpm`/`.apk` need ar/cpio/tar,
  compression and a database library in the guest and imply maintainer
  scripts; the guest has none of these and runs static musl programs. Nix and
  OSTree have the right model (immutable trees, generation switch) but carry
  a large runtime. OAP keeps the generation model with a parser small
  enough to check exhaustively in hosted tests.
- Signing the index instead of every package (the apt model) keeps one
  signature verification per operation; the per-file hashes in the manifest
  catch a damaged payload, and `pkg verify` rechecks an installed tree.
- Ed25519 verification is a few hundred lines of C (public-domain TweetNaCl
  design, written fresh in `lib/oap/src/crypto.c`); RSA or ECDSA would need
  a bignum library.
- The tools avoid stdio: musl's printf family pulls in long double
  conversions, which MIPS64 N64 cannot link without the binary128 runtime
  supplement.

## Limits and consequences

- OAP 1 limits names and exports to 24 bytes, versions to 23, path
  components and archive filenames to 31 and paths to 200. Packages allow
  up to 256 entries, a 64 KiB manifest and a 32 MiB payload (16 MiB before alpha 2, whose `pkg`
  Python needs on LoongArch). The only
  group/world-writable mode is the sticky 1777 directory.
- oksh looks for bare commands in `/bin` and then `/usr/pkg/bin`.
- Store packages cannot place files outside their tree (no `/etc` drop-ins);
  configuration ownership and package dependencies are later work.
- Product images take public keys and signed snapshots for a compatible
  release track. Host public files carry an explicit tag. The OS repository
  pins primary and rotation fingerprints separately. Disposable keys are
  confined to qualification fixtures. The producer catalogue stays private
  and the guest formats remain unchanged.
- The installer needs an empty journalled volume. Use `rootfs-blank` on
  the host or `pkg format` on the recovery image with guest e2fsprogs.
