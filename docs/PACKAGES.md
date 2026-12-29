# Packages, repositories, installer and rollback

WT3.4 design ([decision 0005](decisions/0005-package-format.md)). The OS root
is journalled ext4 on the kernel's durable writer ([storage](STORAGE.md)):
operations are atomic, commit in order, and a rename over an existing name is
one operation. Everything below builds on that. Results per profile are in
[qualification/PACKAGES.md](qualification/PACKAGES.md).

For a program built outside the distribution, the [application SDK](APP_SDK.md)
exports the host tool and its parser, a program checker and an xmake rule
that produces store packages and private producer records. The
[oksdk tutorial](SDK_TUTORIAL.md) creates a bilingual launcher, signs
the index and checks the publishable directory. The host SDK and guest
parser share the format name, version and filename suffix in
`lib/okpkg/include/okpkg/okpkg.h`. Use `okpkg.package_filename` in builders.

## Components

| Piece | Where | Runs on |
| --- | --- | --- |
| Format reference, signing, repository index | `tools/okpkg.py` | host |
| Format parser, SHA-512, Ed25519 verify, version order | `lib/okpkg` (C11, no stdio) | guest and host tests |
| Package Manager window `wlpkg` | `apps/gui/packages` (static musl) | desktop |
| Package manager `pkg` | `apps/pkg/pkg.c` (static musl) | guest |
| Optional Wayland bridge | [apps/wayland-bridge](../apps/wayland-bridge/README.md), `xmake wayland-bridge-build` | guest with a native desktop |
| Demonstration package `greet` | `apps/pkg/greet.c` | guest |
| pkg build and gate repositories | `tools/build_packages.py`, `xmake packages-build` | host |
| Recovery tree and repository | `tools/recovery_repo.py` | host |
| Recovery image | `xmake -b recovery_image` (`OS_RECOVERY_TARGET`) | guest kernel |
| Raw disk node for formatting | `modules/boot/recovery_disk.hpp` | recovery and live installation images |
| [Desktop installation](INSTALLING.md) | `xmake -b setup_image` (`OS_SETUP_TARGET`) | live desktop and native helper |
| Guest mke2fs and e2fsck | `ports/e2fsprogs` (`tools/ports.py` configure recipe) | recovery image |

`pkg` is built like the network programs: through `tools/musl_cc.py` against
an admitted musl build, one build per profile, admitted by manifest hash.

### Optional Wayland bridge

The [bridge build](../apps/wayland-bridge/README.md#package) produces
`wayland-bridge-1.0.okpkg` and a `package.producer` record in its manifest.
Add that record under the file's name to the product catalogue's `packages` and include the
archive in the signed seed. Install with `admin pkg install wayland-bridge`
and log in again. The bridge exports one executable and keeps its keymap
and licences in the store.

For a disposable full image, `xmake packages-build` accepts
`--bridge-build=DIR --bridge-manifest-sha256=HEX` together. The builder
checks the profile, sources, inventory and static executable and signs a
separate `/srv/bridge` repository with the fixture key. These arguments
cannot be combined with product keys. Neither route preinstalls the bridge.

The [store builder](STORE.md) packages SQLite, Lua, GNU nano, Neovim,
Mbed TLS with `https-fetch`, Git, curl, tmux, less, GNU Make, tree, htop
and TinyCC. Use `--name all` to build the set offered on one profile.
The disposable packages build also produces `programs/store-peer` for
the loopback and PTY checks. Only the guest runner injects this test
executable into its private disk copy.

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
  empty components. Components are at most 31 bytes in OKPKG 1,
  paths at most 200. The manager checks the 255-byte guest limit including
  the selected root before journalling. Single-byte staging and verification
  by version allow the full entry length under `/target`.
- Symlinks are relative and must resolve inside the package tree.
- File modes are 0755, 0644, 0700, 0600, 0555 or 0444; directory modes 0755,
  or 0700. System packages can also use 1777 for directories such as /tmp.
  No set-id bits. Keep application state outside store generations. Older
  packages could have sticky directories. Save data from them before upgrade
  or removal.
- `export bin/CMD` (store packages only) publishes a command. The exact
  path must be a manifest entry beneath a real bin directory. Follow each
  component through the manifest to a declared executable regular file.
  Directories must be searchable and the file executable by ordinary users.
  Allow at most 38 package symlink expansions (40 including the public link
  and `cur`) with at most 255 bytes pending after each expansion.
- The payload length must equal the sum of the file sizes; every file's
  SHA-256 is checked before anything is written.
- `layout store` packages live in the store (below). `layout system` packages
  (the base system) are laid down at their own paths by `pkg bootstrap` only.

Installed OKPKG 1 manifests remain structurally readable for info, recovery,
upgrade away from an old version and removal. Already committed version 1
transactions can finish under the old policy. Verify reports legacy exports
such as a 0700 command. Upgrade to a compliant version or remove it. New
archives and rollback targets must meet current activation policy.

The host writer enforces the same 256 entries, 32 MiB total payload, 64 KiB
manifest, 23-byte version, 24-byte export and 31-byte archive filename
limits. Indexes hold at most 128 rows and 32 KiB. Indexing and verification
require a host C compiler and run the existing C parsers on every archive
and index before signing or admitting a snapshot.

## Store launcher entries

A windowed application can add one or more regular files under
`share/applications` in its staged store tree. For example, put the executable
in `bin/draw` and save this UTF-8 text as `share/applications/paint.desktop`.

```text
ID=paint
EXEC=/usr/pkg/bin/draw --window
NAME_EN=Canvas
NAME_ZH=画布
ORDER=95
APP_ID=org.example.paint
ICON=share/icons/paint.png
```

Put the PNG in `share/icons/paint.png`, or use a built-in such as
`ICON=editor`. Pack the directory and include the result in the signed
repository as usual.

```sh
suffix=$(python3 -IB tools/okpkg.py extension)
python3 -IB tools/okpkg.py pack --name paint --version 1 --arch x86_64 \
  --layout store --root "$TREE" --export bin/draw --out "$REPO/paint-1$suffix"
```

This low-level example writes just the package. For publication from an
application SDK use [manual staging](APP_SDK.md#check-and-sign-a-repository)
with `sdk pkg pack --record` to retain the release target.

- The declaration is at most 4096 bytes. Use one `KEY=VALUE` per line,
  LF separators, optional blank lines and comments starting with `#`.
  Repeated, unknown or empty fields are errors. Use printable ASCII
  outside the two labels and comments.
- `ID` matches the file stem, 1–23 lowercase ASCII letters, digits or
  hyphens. `ORDER` is one to three digits. Entries sort by number then ID.
- `EXEC` starts with the exact public path of this package's exported
  command. Up to 14 arguments may follow, separated by single spaces,
  with 255 bytes total. The desktop passes the words directly, without
  quoting, expansion or a shell.
- Both labels are required, up to 95 UTF-8 bytes each without control
  characters or leading or trailing spaces. Use `NAME_EN` and `NAME_ZH`
  instead of the image registry's `NAME_KEY`. Optional `APP_ID` gives the
  window identifier for the panel, up to 63 bytes.
- Optional `ICON` defaults to `app`. Use a name from `lib/gui/icons.c` or
  a regular file under `share/icons/` in the same tree. PNGs are limited
  to 32 KiB and 64 by 64 pixels. Make the declaration and picture readable
  by everyone and their directories searchable, for example 0644 and 0755.

These files use the ordinary OKPKG 1 manifest, hashes and payload. The packer
requires each store `.desktop` file in this directory to pass the declaration,
export and picture checks. Older archives may contain freedesktop files or
malformed declarations. The guest treats each such file as ordinary data.
It contributes no launcher and reserves no ID. All file hashes and command
exports still have to pass the usual checks.

Before switching generations, including rollback, the manager checks only
newly claimed IDs against the image and other active packages. An unchanged
version needs no launcher check. An inactive generation or a neighbour with
an invalid `cur` or manifest reserves no IDs. If the image gains an ID a
package already holds, the package can retain it and the image entry wins.
The [desktop shell](DESKTOP_SHELL.md) decodes pictures as the desktop user.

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
- Give each incompatible release track a distinct trusted key. During a
  planned rotation include a second public key for that same track. Serials
  increase per track and architecture, including across key rotation.
- On the signing host, `python3 tools/okpkg.py keygen --out DIR` creates
  `signing.key` and `signing.pub`. The host public file is one ASCII line,
  `okpkg-ed25519-public`, one space, 64 lowercase hex digits and LF.
  Both the verifier's `--pub` and the builder's public key options require
  that tag. Never add it to an unidentified file. The guest still reads
  just the hex digits and LF.
- Review the full SHA-256 fingerprint printed by keygen. It hashes the 32
  decoded public bytes. Put the 64 lowercase digits in the `primary` array
  of [config/package-keys.json](../config/package-keys.json). During rotation,
  approve the second fingerprint under `rotation`. The two key IDs must be
  distinct. Commit the reviewed policy with the release sources. An empty
  role cannot admit a key. Keep signing material off the build host.
- Without public key options, `xmake packages-build` produces disposable
  qualification credentials and recovery fixtures without consulting this
  policy. Never approve a fixture fingerprint.

### Product seed

Use the builder's `package.producer` object from each local `manifest.json`
as the value under the exact package filename. The greet fixture builder
records it under `packages.greet-VERSION.producer`. Assemble the catalogue
outside the repository. For the optional store set, `tools/build_store.py
--name all --track "$TRACK" --minimum-abi "$MIN_ABI"` produces the complete
`catalogue.json` next to `packages/`. To include Python or the bridge, add
their files and producer records before indexing. For a single Python package run

```sh
python3 - "$PYTHON_BUILD/manifest.json" "$CATALOGUE" "$TRACK" "$MIN_ABI" <<'PYTHON'
import json, sys
from pathlib import Path
manifest, destination, track, abi = sys.argv[1:]
package = json.loads(Path(manifest).read_bytes())["package"]
with Path(destination).open("x") as output:
    json.dump({"track": track, "minimum_abi": abi,
               "packages": {Path(package["file"]).name: package["producer"]}}, output)
PYTHON
```

Each producer records the package SHA-256, recipe and recipe hash, licence,
port archive hashes including static dependencies, notice hashes and local
`build_roots`. Admission compares these with the reviewed recipe in
`tools/package_seed.py` and this revision's port descriptors. Python needs
musl, Python and zlib. The Wayland bridge needs musl and the compositor
builder's six ports. The [store recipes](STORE.md#add-a-package) include
the named port and the complete `tools/ports.py order NAME` list, including
musl. For example Git includes curl, Mbed TLS, zlib and cacert. The public
inventory covers local build helpers, ordered patches, configuration files,
ABI declarations, notices and compiler support code. Admission also checks
that the recipe offers this architecture. Use the exact descriptor versions.
Old catalogues with a single notice or an empty port list fail.

Place only the packages for one architecture in a new directory. Make the
index, transfer the repository and private catalogue to the signing host,
then sign and verify there.

```sh
python3 tools/okpkg.py index --repo "$REPO" --arch "$ARCH" --serial "$SERIAL"
python3 tools/okpkg.py sign --repo "$REPO" --key "$KEY/signing.key" --catalogue "$CATALOGUE"
python3 tools/okpkg.py verify --repo "$REPO" --pub "$KEY/signing.pub"
```

Signing checks each package against its producer hash and scans the bytes
for build paths. For the optional store set it also checks the exact
recipe, licence, dependency pins and embedded notice hashes. A standalone
hash-and-roots record cannot substitute for these records. The signature
covers INDEX. Transfer the catalogue from
the trusted producer separately and retain it privately for admission.
For a standalone repository, `okpkg.py pack --record FILE` writes the hash
and roots needed for signing. Repeat `--build-root DIR` for source and build
directories outside the current directory, staged tree and output directory.
These minimal records alone cannot supply a product seed.

Give `xmake packages-build` the signed `--seed DIR`, private `--catalogue FILE`,
`--public-key FILE` and optionally `--next-public-key FILE`. The seed must
contain exactly INDEX, INDEX.sig and the indexed store packages. The builder
checks both keys and the seed before staging either key. Image admission
rechecks the policy, signature, package bytes and producer paths. The guest
starts with the seed serial as its replay floor and no fixture repositories.

### Offline and HTTP use

The default is `ROOT/var/pkg/repo` until a downloaded snapshot is selected.
Use `-r DIR` for an explicit local repository. The first remote update
requires an operator-supplied HTTP directory. No server is built in.

Anyone may run `search`, `list`, `info`, `verify` and `--records catalog`.
Use [admin](ADMIN.md) for changes from an ordinary account. Substitute a
real package name for `tool` and set `URL` to the HTTP directory.

```sh
pkg search
admin pkg install tool
admin pkg -r "$URL" update
pkg search tool
admin pkg upgrade
admin pkg update
```

`update` fetches the signed index. `upgrade` changes installed packages.
These commands do not replace the base OS.

`pkg verify [NAME]` returns 0 for a complete match. If permissions prevent
a full check, it lists the unreadable entries and returns 3. Run
`admin pkg verify NAME` for each affected package. A detected change or
other failure takes precedence and returns 1. Usage errors return 2.
With `--records`, a permissions-only result is `result=unreadable` and
`checked` excludes the skipped entries.

Results are sentences. With `--records` each is one `OK_PKG...` line of
`KEY=VALUE` instead, the form for scripts and tests.

Update fetches only bounded INDEX and INDEX.sig. It checks the installed
track key, architecture, store layout and serial. Search uses local metadata.
Install and upgrade fetch missing archives on demand from the saved origin.
A transfer times out after 60 seconds without network progress. Its total
budget is ten minutes plus one second per KiB of indexed size, or of the
size limit for metadata. Both clocks start after name resolution.
An explicit `-r "$URL" install NAME` checks the archive before accepting
the new snapshot. Even for the current version, the selected archive must
match the installed manifest byte for byte. The manager verifies the tree,
refuses foreign exports and restores missing links with a checked flush.
Downloads use the OS resolver and HTTP parser, enforce
the indexed size and SHA-256 and pass through the same package parser and
transaction as offline installs. Matching seed files and cached archives
work offline, even after removal. Before switching snapshots, update
gives cached payloads matching the new rows by name, size and SHA-256
a second name (a hard link) in the new directory, so a refresh needs no
room for them. A direct HTTP install
or upgrade reclaims the old cache after durable selection and before
checking extraction space. An error leaves the
old snapshot selected. A local serial advance also carries matching
archives before the serial rename. Its cache may contain only payloads.
Such a cache is no repository, and the default stays `ROOT/var/pkg/repo`.
Other local media need `-r` until a matching HTTP update publishes the
metadata and origin. No server is inferred from the older catalogue.

A snapshot at the seed serial must match the seed index. The manager
saves the origin for later refreshes. At an unchanged serial, the
manager replaces each metadata file by rename, with the verified signature
before the new origin, then flushes. Either signature covers the same index.
A damaged cache entry can be replaced only by a verified download. Rollback
needs no index. Bootstrap accepts only local directories.

Before advancing the serial, the manager saves the verified index SHA-256
in `/var/pkg/accepted/SERIAL`. This also covers local media, so the identical
HTTP snapshot can take over even when the seed is older. Different index
bytes at the same serial are refused across repositories. The seed index
supplies the original identity on a fresh image. If a legacy installation
retained only a serial and no matching index, use a higher signed serial.

For HTTP, the accepted serial selects a complete `/var/pkg/cache/SERIAL` directory.
Its signed index and origin are synced before the serial advances. A cut
leaves the prior snapshot or the new one. Recovery clears unselected cache
directories, including partial transfers. Never reuse a serial for different
index contents. A newer serial also retires older offline repositories.
HTTP offers no privacy or availability guarantee. Use only public packages.

## Desktop records

`pkg --records catalog` reads installed manifests and the latest store
version per name in the selected signed index. It never downloads.
A bad installed record reports `reason=manifest` and leaves the other rows
available. An invalid `cur` excludes that name from both lists. The catalogue
does not need the rollback link. A bad archive reports `reason=archive`
and skips that repository row.
A missing or rejected index leaves installed rows usable. The product
image includes `/etc/pkg/licenses`, one manifest SHA-256 and producer
licence per line, regenerated from the admitted seed at release checks.
Only an exact manifest match gets that label. Other packages may
provide notice paths under `share/licenses/`. OKPKG 1 indexes contain
neither descriptions nor exports. Uncached rows show their indexed
size and the remaining fields become available after download.
After verification, downloaded archives are published with mode 0644.
An index refresh, even at the same serial, and an administrator fetching
a cached archive repair older mode 0600 copies after checking their size
and SHA-256. Catalogue readers never change permissions.

- `OK_PKG_ITEM` gives kind (installed, system, install, upgrade, current or
  newer), name, version, opaque token, size, download, entries, summary and
  license. Text fields summary and license are hex or `-` when absent.
  Installed sizes count payload bytes. Available sizes count archive bytes.
  The space estimate adds the archive size for the new tree and any download
  for the cache. Block rounding and filesystem overhead are extra.
- Following `OK_PKG_ADD` records give one command or notice path each.
  `OK_PKG_SOURCE` gives the download and staging bounds for an online
  index refresh when an origin is configured. A usable listing requires
  both `OK_PKG_END state=complete` and a successful exit.
- `pkg --records apply install TOKEN`, `apply remove TOKEN` and
  `apply upgrade TOKEN...` recheck each selection with the writer lock.
  The token binds the installed version and, for new content, its signed
  archive hash and permission to download. A changed selection requires a
  new review. A batch uses one transaction per package and skips anything
  absent from the review. `apply update index` refreshes the saved origin.
  These commands require the same administrator rights as their CLI forms.
- `OK_PKG_PROGRESS` identifies the phase and package. `OK_PKG op=...`
  records completion. `OK_PKG_ERROR reason=...` reports refusals. Sending
  `q` on standard input requests a stop before the next transaction or
  index publication. A transfer can finish and leave its verified bytes in
  the cache. A launcher ID conflict reports `reason=launcher`.
  A pending change makes the catalogue report `reason=recover`. Repair
  requests `pkg --records recover` through the same administrator service.
  Automatic `op=recover` records do not count toward a batch.

## Store and transactions

```text
/var/pkg/store/greet/1.0/info            the installed manifest (exact bytes)
/var/pkg/store/greet/1.0/files/bin/greet
/var/pkg/store/greet/2.0/...
/var/pkg/store/greet/cur  -> 2.0          the live version (the commit point)
/var/pkg/store/greet/prev -> 1.0          the rollback target
/usr/pkg/bin/greet -> ../../../var/pkg/store/greet/cur/files/bin/greet
/var/pkg/serial                           newest accepted index serial
/var/pkg/txn                              reusable transaction slot
/var/pkg/system/base                      installed system package manifest
```

oksh runs a bare command name from `/bin`, else from `/usr/pkg/bin`, so an
installed package's commands run by name (`greet`). New exports cannot use
names shadowed by oksh builtins or entries in `/bin`. An existing export
can survive a new image command with the same name. The manager still
refuses a foreign file or link at the public export path. An export can appear
or disappear only if that path is absent in the other generation. Rename
private helpers before changing the public command set. The same rule
applies to rollback, since shells can run during the switch.

From the selected root through usr/pkg/bin and the generation's files
directory, every enclosing directory must be real, searchable by all and
free of group and other write bits. Installation and verification check these chains. Verify also follows each public link to an
executable regular file.

On the product login image, native PID 1 waits for `pkg recover` before
starting normal services. A missing or inaccessible `/bin/pkg` is reported.
If the image carries package configuration (`/etc/pkg`) or state (`/var/pkg`),
absence, a failed directory check or failed recovery selects the authenticated
getty fallback. Only images without both directories can skip a missing manager.
Repair the state from the console, then reboot. The maintenance fixture
keeps explicit recovery for the fault tests.

Writers, including bootstrap and recovery, hold an exclusive nonblocking
flock on `/var/pkg/.lock` (0600) through final sync. Bootstrap first checks
the fresh target and claims its `var` directory. Privileged readers take a
shared lock. Ordinary readers use a shared lock on `/var/pkg/.readers`
(0644) and check its identity before printing results. Writers lock that
file exclusively or replace it with an already locked inode if someone
holds it. A reader overtaken by a change discards its output. Readers also
refuse pending transactions. Retry a busy or interrupted read.

Barriers check fsync on the target volume. Only unsupported directory fsync
uses a checked marker file reserved before any transaction or download
(or the existing serial on a seed volume). Any failure stops the operation, including a
failed final flush after clearing the transaction. An uncertain extraction
leaves its transaction for explicit recovery. Broken
generation links or a nonregular transaction record block cleanup. Treat
the result as uncertain and recover before retrying.

Recovery completes or undoes links. It does not judge the program behind
them. The tree was verified and synced before `cur` moved, so later damage
is a fault of the disk, and refusing to finish would block every other package
and the desktop at each boot. Missing exports are restored where possible,
an unreadable manifest leaves them alone, and `pkg verify` reports the rest.
The previous version is still there for `rollback`, and `remove` needs no
readable manifest. Formatting a raw device uses the recovery halt
for its device flush.

List, verify, upgrade and cleanup collect complete sorted name snapshots
before changing directories. Enumeration or allocation errors stop the
operation. Cleanup unlinks leaves directly and descends only on EISDIR.
Recovery and removal open each directory of a chain without following links
and do not judge its mode, so a program under a damaged chain can still be
removed. This works even if Linux stat cannot report the allocated blocks of an
indexed directory or fragmented file. Installation and verification still
need those attributes from the SDK. Installed names have no fixed catalogue limit.

Each upgrade in a batch is its own transaction. Both `pkg upgrade` and a
reviewed desktop batch continue with later packages after a package fails
and return a failure status overall. Cancellation, an uncertain flush or
a pending or unreadable transaction stops the batch.

A directory in the store is part of the system only while `cur` or `prev`
names it, and a cache directory only while the serial names it. Everything
else is garbage, whatever it contains: an unnamed version, `_`, a `.tmp` name,
an old snapshot. Two rules follow.

- A switch reclaims the garbage of its package before it records anything and
  refuses if it cannot. So every name it needs is free, and no incomplete tree
  is taken for a version. Without `cur` nothing is installed, and a `prev`
  left behind is garbage too.
- After the record, and in recovery, reclaiming is a courtesy. A directory
  that cannot be emptied is reported and left for the next switch. Recovery
  can only be held up by the serial, the slot, the generation links or the
  directories leading to them and to the commands.

If `cur` itself is damaged, delete that link from the console and install the
package again. While a record is pending, point the link at one of the versions
named in `/var/pkg/txn` instead and run `pkg recover`.

A switch that fails before `cur` moves, for lack of space for example, is
undone by the same command. Only a failed flush leaves its record for
`pkg recover`, since nobody knows then what the disk holds.

Install or upgrade of NAME to V (from cur C, prev P):

1. Recover any pending transaction; verify the index and the package.
2. Check the export directory chain and enumerate an existing bin directory
   before every switch and removal, even with zero exports. Missing directories
   are allowed. Refuse an export that a foreign file or another package owns.
   Reclaim what neither link names.
3. Check free blocks and inodes for the new tree, exports and overhead.
   Read and validate the live manifest before any switch, including
   rollback. If it is unreadable, removal still works without it.
   Record the switch in `/var/pkg/txn` before extraction, including whether
   the destination exists. Sync the record before creating staging.
4. Unpack into `NAME/_`, write `info`, sync, rename to `NAME/V`, sync.
   Reuse an existing generation only with byte-identical `info`.
   Check each entry by type, exact mode (including sticky), symlink target
   or file length and SHA-256 before activation, including rollback. Verify
   uses the same checks. Reject unlisted entries and a symlink in place
   of the files directory. Damage blocks activation and leaves the current
   version in place. Recovery drops private temporary files and any
   incomplete new tree even on a first install.
5. Create missing exports directly with symlink. Keep exact matches and
   refuse collisions. No command name is scratch space, including names
   ending in `.tmp` and names beginning with a dot.
6. If there is a previous generation, prepare `prev.tmp` pointing at C
   and retain `prev`. Otherwise create the first `prev` directly if needed.
7. Persist the accepted index serial before publishing (rollback skips this).
   A cut after acceptance can advance the floor even if the switch rolls
   back. Only an absent serial means zero. Otherwise require a regular file
   with a positive decimal uint32, no leading zeros and one trailing newline.
   Point `cur` at V (temporary symlink + rename) — **the commit point** — and
   sync.
8. Rename the prepared link over `prev` if needed.
   Remove exports V does not have, drop unpacked versions other than `cur`
   and `prev`, clear the transaction and sync.

The writer and reader check the same record invariants. A switch needs
different source and destination versions. A previous version requires a
distinct current version before starting a switch. During a recorded
switch both links may temporarily agree. Removal can clear duplicate links.

Rollback is the same switch with V = P and the new prev = C; nothing is
unpacked. Remove records `op remove` and then unlinks and syncs `cur` before
removing exports and reclaiming the store directory.

`pkg recover` (also the first step of every mutating command) reads
`/var/pkg/txn`: if `cur` already names `to`, it completes steps 6–8 (roll
forward); otherwise it restores `cur` and `prev`, removes exports `from`
does not have, reclaims what neither link names, and clears the
record (roll back). Only ENOENT denotes an absent link. Recovery validates
recorded versions and requires both links to match recorded alternatives
before cleanup. A pre-commit cut discards the prepared link, or removes
the first `prev`. Neither direction needs a new inode or data block after
an ordered cut, even when recovery itself is interrupted.
New records use a permanent 256-byte OKPKGTXN 2 slot. The first switch
allocates and publishes it by rename. Subsequent transactions reuse that
inode and block. The slot is readable by all, since list, search, info and
verify check it. The byte after the header is either idle (-) or active (+).
Flush the idle state before overwriting the body, flush the padded body
before setting +, and flush + before any dependent mutation. Flush all
cleanup before writing - and flush again before success. Thus removal
needs no new block, directory entry or inode, even to record its intent.
A pre-slot installation needs room for the initial reservation. Older
managers cannot read the new slot. Use the matching recovery image.

A version 1 removal with an omitted previous
version accepts an existing validated prev link. Both versions require cur
to match the source or be absent. Complete old transactions before changing
the system image when possible. Earlier managers could publish before
saving a serial. Recovery cannot infer a missing replay floor from a switch.
A recorded removal then always completes. Because the durable
writer commits operations in order and atomically, a crash leaves a prefix
of these steps, which is exactly what recovery handles; `--fault STEP`
(journal, staging, extracted, exports, prev, serial, flip, cleanup) stops `pkg` at a step, for
the hosted tests and the guest gate.

## Recovery image and installer

For a desktop, see [Installing ObfuscationOS](INSTALLING.md). The graphical
installer writes a checked desktop image. It uses the same rootfs staging,
package admission, seed and journalled image tools as the distribution.
The recovery procedure below installs individual packages from the console.

Recovery staging requires the configured mode and architecture for both
pkg and guest e2fsprogs. Package admission rechecks the actual manager's
ELF class, byte order, machine, static segment bounds, alignment and
permissions (the kernel refuses writable code),
file-backed executable entry and Linux OSABI (ABI version 1 for mips and
mips64, 0 elsewhere)
against the image profile and recorded ELF description. Rebuild configure
ports after changes to the descriptor, patches, shims, driver or linker
script. Staging checks the exact binary and notice inventory and hashes
the copies again.

- `tools/recovery_repo.py` stages the recovery tree: the okcrt rescue tree,
  `pkg`, the trusted key, a `/target` mount point and `/srv/recovery`, a
  repository (serial 1) with the system package `base 0.1.0` (the rescue
  tree plus `pkg` and the key) and the gate's store packages, signed with
  the packages build key. The live programs lose their debug information,
  because the kernel image that carries them is bounded at 16 MiB; the
  packages keep the programs as built.
- Recovery retains the native `notes` command. Use `notes FILE` to read
  and `notes FILE WORDS...` to replace a short file. Vim belongs to the
  regular musl image and is absent from recovery and the installer base.
- `recovery_image` is the distribution kernel with that tree as its boot
  archive, built with `OS_RECOVERY_TARGET`: the storage policy mounts the
  [selected ext4 volume](STORAGE.md) at `/target` beneath the archive root instead of at `/`
  and reports `OK_ROOT_TIMESTAMPS policy=maintained` like the package-enabled
  distribution. It requires realtime or the provisional last-write clock
  before reporting `OK_RECOVERY target=/target filesystem=ext4 writer=durable`.
- The installer is `pkg -R /target -r /srv/recovery bootstrap` (lays down
  every system package on a fresh root). Before writing, it requires an
  empty target except for an optional empty ext4 `lost+found` directory
  with mode 0700. Shared directories must agree on mode. Follow
  bootstrap with ordinary `pkg -R /target install`. The
  ordinary distribution kernel then boots the disk as its durable root.
- When no ext4 or FAT volume is selected, recovery exposes writable,
  unpartitioned disks with no recognized filesystem as regular files
  under `/disk/NAME` (`modules/boot/recovery_disk.hpp`: reads and writes go to the
  block device in 512-byte sectors, edge sectors read and patched; fixed
  size; a per-device filesystem serving gate covers the complete read,
  write or flush, including the shared buffer and dirty state. It precedes
  the driver request gate and serves interrupts while waiting. Fixed timestamps so Linux `stat` answers) and reported as
  `OK_RECOVERY target=raw device=/disk/NAME sectors=N`. Ordinary images never
  expose a disk. Recovery refuses disks whose byte length cannot fit in
  the signed guest I/O endpoint. On i386, arm32, rv32, mips and ppc the largest
  supported raw disk is 2 GiB minus one 512-byte sector.
- Verify the target from the recovery messages before formatting.
  Examples include `/disk/vda`, `/disk/nvme32n1` and `/disk/sata40p0`.
  The automated installer accepts `--storage virtio|nvme|ahci` and refuses
  an ambiguous raw target. `pkg format /disk/NAME` rejects `-R` and locks the actual device exclusively.
  The formatter and checker inherit that lock so it survives a manager exit.
  The command runs the guest `mke2fs` (ports/e2fsprogs, staged in
  the recovery tree with `--guest_e2fsprogs_build`) with the product root's
  features (`tools/mkext4.py --format journalled`: 4 KiB blocks, 256-byte
  inodes, has_journal with 4 MiB, extent, filetype, sparse_super,
  large_file, metadata_csum, dir_index, label ObfuscationOS) and then
  `e2fsck -fn`. Without a realtime clock (a blank disk gives the recovery
  image no provisional time) the volume is stamped with a fixed epoch
  (`SOURCE_DATE_EPOCH`, 2025-01-01) instead of an unset clock.
- The full install is three boots of QEMU or hardware: the recovery image
  on the zeroed disk formats it and halts; the recovery image boots again,
  now mounts the new volume at `/target`, bootstraps and installs, and
  halts; the ordinary kernel boots the installed root. There is no run-time
  mount, so formatting and installing are separate boots.
  `xmake rootfs-blank` (an empty volume made on the host) still serves
  builds without the guest port. A crash during bootstrap is not
  recoverable in place; rerun it on a reformatted volume.
- `service-ctl halt` seals the durable volume wherever it is mounted: the
  root on ordinary images, `/target` on the recovery image (both report
  `OK_STORAGE_SHUTDOWN ... writer=durable`; the recovery image adds
  `OK_RECOVERY_SHUTDOWN target=/target state=clean_sealed`), and on all raw
  disks it flushes dirty data after drain and before IRQ closure
  (`OK_RECOVERY_SHUTDOWN target=raw
  state=flushed`). A missing or failed FLUSH leaves the disk dirty and
  blocks shutdown. Seal refuses any writes since that flush.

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
# the guest e2fsprogs port, then the recovery image formats a zeroed disk itself
python3 tools/ports.py build --name e2fsprogs --arch x86_64 --mode debug --archive e2fsprogs-1.47.2.tar.xz \
    --toolchain /path/to/x86_64-elf --musl-build build/ports/musl-x86_64-debug --out /new/e2fsprogs-x86_64
xmake f ... --guest_e2fsprogs_build=/new/e2fsprogs-x86_64 \
    --guest_e2fsprogs_manifest_sha256=$(sha256sum /new/e2fsprogs-x86_64/manifest.json | cut -c1-64)
xmake -b recovery_image
python3 scripts/test_installer.py --arch x86_64 --qemu ... --recovery-kernel build/x86_64/debug/recovery/kernel.bin \
    --kernel build/x86_64/debug/distro/kernel.bin --format-size 32 --out /new/installer
# (without the guest port: xmake -b rootfs-blank and --blank build/x86_64/debug/rootfs.blank.img)
```

ppc needs `--ppc-clang` like the other musl programs; the e2fsprogs port on
mips64 needs the binary128 runtime (`--softfp-build`, tools/mips64_softfp.py). The product requires
`pkg`, the track public keys and the admitted seed without gate repositories; the console login product and the
rescue tree get neither.

## Not yet

- Package dependencies, configuration files outside the store, multiple
  active repositories, HTTPS in `pkg` and automatic revocation.
- The console recovery installer still formats the whole disk. The
  [graphical installer](INSTALLING.md) can also use or create a partition.
- The console installer needs a reboot after formatting. For removable
  data volumes, use [Disks](DESKTOP_APPS.md#wldisks-appsguidisks).
