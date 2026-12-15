# Packages, repositories, installer and rollback

WT3.4 design ([decision 0005](decisions/0005-package-format.md)). The OS root
is journalled ext4 on the kernel's durable writer ([storage](STORAGE.md)):
operations are atomic, commit in order, and a rename over an existing name is
one operation. Everything below builds on that. Results per profile are in
[qualification/PACKAGES.md](qualification/PACKAGES.md).

## Components

| Piece | Where | Runs on |
| --- | --- | --- |
| Format reference, signing, repository index | `tools/okpkg.py` | host |
| Format parser, SHA-512, Ed25519 verify, version order | `lib/okpkg` (C11, no stdio) | guest and host tests |
| Package manager `pkg` | `apps/pkg/pkg.c` (static musl) | guest |
| Demonstration package `greet` | `apps/pkg/greet.c` | guest |
| pkg build and gate repositories | `tools/build_packages.py`, `xmake packages-build` | host |
| Recovery tree and repository | `tools/recovery_repo.py` | host |
| Recovery image | `xmake recovery_image` (`OS_RECOVERY_TARGET`) | guest kernel |

`pkg` is built like the network programs: through `tools/musl_cc.py` against
an admitted musl build, one build per profile, admitted by manifest hash.

## Package format

```text
OKPKG 1
manifest <length>
name greet
version 2.0
arch x86_64
layout store
summary package gate demonstration program 2.0
dir bin 0755
file bin/greet 0755 <size> <sha256>
symlink bin/greet-extra greet
dir share 0755
...
export bin/greet
export bin/greet-extra
end
<payload: the files' bytes in manifest order>
```

- The manifest is ASCII, one entry per line, sorted by path, every parent
  directory before its children. Paths are relative, without `.`, `..` or
  empty components; components are at most 31 bytes (the kernel VFS limit),
  paths at most 200.
- Symlinks are relative and must resolve inside the package tree.
- File modes are 0755, 0644, 0700, 0600, 0555 or 0444; directory modes 0755,
  0700 or 1777. No set-id bits.
- `export bin/CMD` (store packages only) publishes a command.
- The payload length must equal the sum of the file sizes; every file's
  SHA-256 is checked before anything is written.
- `layout store` packages live in the store (below). `layout system` packages
  (the base system) are laid down at their own paths by `pkg bootstrap` only.

## Repository and trust

```text
srv/repo2/
  INDEX        OKPKGINDEX 1 / arch x86_64 / serial 2 / pkg greet 2.0 store greet-2.0.okpkg <size> <sha256> / end
  INDEX.sig    ed25519 <key id> <signature>
  greet-1.0.okpkg
  greet-2.0.okpkg
```

- `INDEX.sig` is an Ed25519 signature of the exact `INDEX` bytes. The key id
  is the first 8 bytes of the public key's SHA-256; the public key must be
  installed as `/etc/pkg/keys/<key id>.pub` (`-K DIR` overrides; it is never
  read relative to `-R ROOT`).
- `pkg` refuses an index that does not verify, names another architecture,
  or carries a serial older than `/var/pkg/serial` (the newest serial this
  root accepted; it survives package removal). A package is accepted only if
  its size and SHA-256 equal the index row, and its manifest identity equals
  the row.
- Keys are generated per packages build (`okpkg.py keygen` or
  `build_packages.py --key DIR`); the signing key stays beside the build as
  `key/signing.key` and is never staged into an image.

## Store and transactions

```text
/var/pkg/store/greet/1.0/info            the installed manifest (exact bytes)
/var/pkg/store/greet/1.0/files/bin/greet
/var/pkg/store/greet/2.0/...
/var/pkg/store/greet/cur  -> 2.0          the live version (the commit point)
/var/pkg/store/greet/prev -> 1.0          the rollback target
/usr/pkg/bin/greet -> ../../../var/pkg/store/greet/cur/files/bin/greet
/var/pkg/serial                           newest accepted index serial
/var/pkg/txn                              pending transaction, if any
/var/pkg/system/base                      installed system package manifest
```

Install or upgrade of NAME to V (from cur C, prev P):

1. Recover any pending transaction; verify the index and the package.
2. Refuse an export that a foreign file or another package owns.
3. Unpack into `NAME/V.new`, write `info`, sync, rename to `NAME/V` (an
   existing `NAME/V` with byte-identical `info`, the previous version, is
   reused).
4. Write `/var/pkg/txn` (op, name, from C, to V, prev before/after, whether
   `V` is new) through a temporary file, fsync and rename; sync.
5. Add V's export links (they resolve through `cur`).
6. Point `prev` at C (temporary symlink + rename).
7. Point `cur` at V (temporary symlink + rename) — **the commit point** — and
   sync.
8. Remove exports V does not have, drop unpacked versions other than `cur`
   and `prev`, remove `/var/pkg/txn`, sync.

Rollback is the same switch with V = P and the new prev = C; nothing is
unpacked. Remove records `op remove` and then deletes exports, links and the
store directory.

`pkg recover` (also the first step of every mutating command) reads
`/var/pkg/txn`: if `cur` already names `to`, it completes steps 6–8 (roll
forward); otherwise it restores `cur` and `prev`, removes exports `from`
does not have, removes `to` if the transaction created it, and clears the
record (roll back). A removal is always completed. Because the durable
writer commits operations in order and atomically, a crash leaves a prefix
of these steps, which is exactly what recovery handles; `--fault STEP`
(extracted, journal, exports, prev, flip, cleanup) stops `pkg` at a step, for
the hosted tests and the guest gate.

## Recovery image and installer

- `tools/recovery_repo.py` stages the recovery tree: the okcrt rescue tree,
  `pkg`, the trusted key, a `/target` mount point and `/srv/recovery`, a
  repository (serial 1) with the system package `base 0.1.0` (the rescue
  tree plus `pkg` and the key) and the gate's store packages, signed with
  the packages build key.
- `recovery_image` is the distribution kernel with that tree as its boot
  archive, built with `OS_RECOVERY_TARGET`: the storage policy mounts a
  Virtio disk's ext4 at `/target` beneath the archive root instead of at `/`
  and reports `OK_RECOVERY target=/target filesystem=ext4 writer=durable`.
- The installer is `pkg -R /target -r /srv/recovery bootstrap` (lays down
  every system package on a fresh root, refuses a root that has `/var/pkg`
  or any existing file) followed by ordinary `pkg -R /target install`. The
  ordinary distribution kernel then boots the disk as its durable root.
- The disk must already hold an empty journalled ext4 volume
  (`xmake rootfs-blank`, made on the host with the pinned e2fsprogs): the
  guest has no mke2fs until the e2fsprogs guest port (WT2.4) exists. A crash
  during bootstrap is not recoverable in place; rerun it on a blank volume.

## Build and run

```sh
# per profile: pkg, greet 1.0/2.0 and the gate repositories (new key)
xmake packages-build --arch=x86_64 --mode=debug --musl-build=build/ports/musl-x86_64-debug \
    --toolchain=/path/to/x86_64-elf --out=/new/packages-x86_64
xmake f -a x86_64 -m debug --kernel_sdk=... --packages_build=/new/packages-x86_64 \
    --packages_manifest_sha256=$(sha256sum /new/packages-x86_64/manifest.json | cut -c1-64)
xmake -b distro_image && xmake -b rootfs-ext4          # pkg, key and /srv repositories staged
python3 scripts/test_packages.py --arch x86_64 --qemu ... --kernel build/x86_64/debug/distro/kernel.bin \
    --rootfs build/x86_64/debug/rootfs.ext4.img --out /new/results
xmake -b recovery_image && xmake -b rootfs-blank
python3 scripts/test_installer.py --arch x86_64 --qemu ... --recovery-kernel build/x86_64/debug/recovery/kernel.bin \
    --kernel build/x86_64/debug/distro/kernel.bin --blank build/x86_64/debug/rootfs.blank.img --out /new/installer
```

ppc needs `--ppc-clang` like the other musl programs. The release tree gets
`pkg` and the key but no gate repositories; the console login product and the
rescue tree get neither.

## Not yet

- Package dependencies, configuration files outside the store, multiple
  repositories, network fetch (`fetch` exists; repositories are local
  directories), and key rotation or revocation.
- oksh runs only `/bin/NAME`; exported commands are run by path.
- Guest formatting (mke2fs) and partitioning; the installer needs a blank
  journalled volume.
