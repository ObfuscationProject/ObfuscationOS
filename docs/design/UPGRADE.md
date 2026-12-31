# Importing an alpha 2 release disk into alpha 3

## Decision

Use an offline import on a Linux host. The original release folder remains
a complete fallback machine. The only input a user adds to a freshly
unpacked and checksum-verified alpha 3 folder is a **copy** of the stopped
alpha 2 `disk.img`, named `alpha2.img`. Run `sh ./start.sh`. Keep the old
folder and the copy. After import, back up `upgraded/disk.img` with
`upgraded/kernel.bin`. Never unpack over a used folder. The two machines
have separate histories from this point on.

[Release packaging](../../tools/build_release.py) pairs a machine-specific
kernel with a 256 MiB journalled ext4 disk. The [boot archive](../../modules/boot/storage.cpp)
brings drivers. The kernel mounts the disk over the archive and runs the
disk's `/init`. Replacing only the kernel would leave even PID 1 at the old
version. The [live installer](../INSTALLING.md) and a development desktop
disk have different contents. Neither is an upgrade input.

| Place to switch | What has to work through a power cut |
| --- | --- |
| Boot archive applies a file update before starting init | The new kernel must read and authenticate the payload, handle the old filesystem and retain undo data for every replaced inode. A cut while replacing a loader, service graph or init needs recovery before either tree can start. The archive and the external kernel would also need a common rollback selector. |
| Second read-only system tree selected at boot | An attractive layout for a new disk format. Requires space for two trees, a crash-safe boot selector that also chooses a compatible kernel, and separate mounts or overlays for mutable paths. Alpha 2 has none of these. Converting a used disk is itself a transaction. |
| Start script builds a private copy before starting QEMU | A single host directory rename publishes the boot pair. The guest needs no updater, free partition or new kernel ABI. Costs a copy of the used disk plus about 270 MiB of staging space and host e2fsprogs. |

The last option reuses [mkext4's tools](../../tools/mkext4.py) and the
[bounded image reader](../../tools/rootfs_policy.py). It requires Python
3.10+, debugfs, e2fsck and a local filesystem with atomic same-parent
directory rename and working file and directory fsync. Use one launcher
and no mounted or running copy of the inputs. A Windows launcher refuses
an import or an upgraded folder. The ordinary release launchers still
support all ten profiles.

## Trust and ownership

Verify each ZIP against a trusted distribution checksum before unpacking.
The trusted code is the **new** launcher and its bundled Python program.
The launcher's embedded SHA-256 pins `SYSTEM.json`. A replacement manifest
next to a replacement image cannot authorize itself. An attacker able to
replace the launcher or host tools is outside this model.

A release maintainer runs the following once per published predecessor,
using its independently verified SHA-256. Review the generated file under
`config/upgrade`. Do not learn a baseline from a used disk.

```sh
python3 -B tools/build_release.py baseline --arch x86_64 --zip "$ALPHA2_ZIP" \
  --sha256 463f578431f8d8071e40a54b8cfe523569e42fe9ac17ab6b3143419fc5a26371 \
  --out config/upgrade
```

The baseline binds the profile, version, archive digest, a digest over the
complete sorted immutable inventory and individual factory defaults.
For alpha 3, `package` and `sums` derive the target inventory from the
recorded disk and include it, both image hashes and the baseline in the
manifest. Only x86_64 has an admitted predecessor here. A profile without
one still ships normally and refuses imports. No private signing material
enters this process. Existing product, SDK, package signature and repository
serial checks apply unchanged.

[The importer](../../tools/upgrade.py) identifies objects by full path,
inode type, permissions, UID, GID and SHA-256 of file bytes or literal
symlink target. Directory contents are represented by their children.
It checks directory ancestry before any debugfs commands. No guest link
is followed into a host tree.

* `/init`, `/bin`, `/rescue` and `/usr/share` are the immutable inventory.
  Reject a changed, missing or extra entry on the old disk. Remove a retired
  object only from the verified copy, children first. Add parents first.
  Reject unclassified layouts, unsupported aliases and system-package
  overlays. A full disk or failed command leaves the original intact.
* Merge shipped top-level `/etc` defaults against the pinned predecessor.
  Replace an unchanged default. Keep a local change, including a deletion
  or mode change, and install the new default at `NAME.new`. Stop on a
  side-file collision. A retired default disappears only if still pristine.
  Keep unlisted local files. An administrator must review retained service
  configuration for compatibility before depending on the new machine.
* Account storage, including `accounts.db`, `users.db`, generated `passwd`
  and `group`, is state. Preserve homes, file ownership, the entire
  `/etc/okgui` tree, user preferences, time zone, offline choice and
  `/var` including display and audio settings. [Setup](../../apps/setupd/first.h)
  and [sessiond](../../apps/sessiond/accounts.c) use these files to distinguish
  first start and existing logins. Never reseed or enroll over them.
* Keep `/etc/pkg` (including keys and licence mapping), `/var/pkg` (including
  signed seed, accepted indexes, replay floor, current and previous
  versions) and `/usr/pkg` exports together. The new `/bin/pkg` continues
  to run [recovery and signature checks](../PACKAGES.md). Seed refresh,
  key rotation and package upgrades are separate operations. A new seed
  with a lower serial or another key must never replace the old one.
* This transition reads the existing version 1 account records and idle
  version 2 package slot, if present. Stop on unknown headers, a staged
  account change or pending package transaction. Finish recovery under
  alpha 2. Guest parsers remain responsible for full record validation.
  A future incompatible format needs an explicit versioned converter on
  the private copy, validation by the target reader and its own cut tests.
  Reject a conflicting `VERSION_ID` as well as a different immutable tree.
  No downgrade, skipped predecessor or alpha 1 import is supported.
  Recovery means starting the retained old pair. Changes made on the
  new disk do not flow back to it.

## Publication and recovery

The two names inside `upgraded/` always travel together. The factory pair,
input disk and old release directory are never opened for writing.

| Last completed point | What a retry can see |
| --- | --- |
| `copied` | Hidden private directory, verified copy hash. Ignore it. |
| `edited` | A private disk that may still have unwritten changes. Ignore it. |
| `disk` | Disk synced. The kernel may still be incomplete. Ignore this private pair. |
| `files` | Both files synced. Recheck ext4, the entire system, configuration decisions, kernel and source hash before publication. |
| `directory` | The private directory is synced. The old pair is still the fallback. |
| `renamed` | A single rename to `upgraded`. After power loss the name may be absent or present. A present name can only refer to the complete pair. |
| `published` | Parent directory synced. Start QEMU in `upgraded`. |

Before the rename a retry always builds from the original input. After it,
verify only the kernel again on launch. The disk was verified before it was
published and belongs to its user from then on: an administrator may change
system files, and after a hard stop its journal waits for the guest. Never
recopy over a published disk. Stop and report a wrong kernel so the user can
preserve both generations. After a crash, abandoned
`.import-*` directories can be discarded with the machine stopped.
The guest's normal ordered journal recovery covers subsequent guest writes.
No upgrade mechanism can recover unsaved application data.

Both old copies are retained indefinitely. A host process exit, kernel
marker or directory name proves no successful login. Check the new login,
read a document and run an installed command before retiring any backup.
If startup fails, keep the failed copy for diagnosis and run the old
folder's launcher.

## Checks

`PYTHONPATH=tests/tools python3 -B -m unittest test_release_upgrade`
kills the host importer at each row on small real ext4 volumes and retries.
It also exercises the packaged launcher with a stand-in QEMU, changed
defaults, deletions, symlinks, a signed test repository, metadata, bad
pins and refusal paths. These are process interruptions, without physical
fault injection into drive caches.

```sh
python3 -B scripts/test_upgrade.py --alpha2 "$ALPHA2_ZIP" \
  --kernel "$KERNEL" --rootfs "$DISK" --reference "$REFERENCE" \
  --qemu "$QEMU" --out "$NEW_DIRECTORY"
```

Use an x86_64 alpha 3 target pair and a matching hosted desktop reference.
The release version comes from `tools/stage_rootfs.py`. Until that version
advances, exercise the transition with a **test-only** target. Build
`distro_image` and `rootfs-desktop` in release mode with the native desktop,
network services, BusyBox and Vim. Build `tools/build_packages.py` in the
same mode without key arguments so it makes a fresh test key. On a private
copy of the staged tree, omit the acceptance programs and the BusyBox and
userland test directories. Use the product netd configuration, the fixture
`stage/bin/pkg` and `stage/etc/pkg`, its signed `stage/srv/repo2` as
`/var/pkg/repo` and serial 2. Set the fixture's `/etc/os-release` to
`0.1.0-alpha.3` and run `tools/mkext4.py --format journalled --size 256M`.
This exercises a different kernel and system with a disposable seed. It
does not qualify a future signed product for publication.

The gate checks the published ZIP pin and both image hashes and enables
reports on a disposable copy. It enrolls an account, writes a document
and settings, installs signed Lua and powers off. It tests a normal import
through the packaged program. On another copy it interrupts the host on
either side of rename and kills QEMU at the old greeter and at the new
root mount. Both new logins must use the same password and UID, show the
saved wallpaper, read the document, list the repository, run and verify
Lua, report the new release and shut down cleanly. The old disk must remain byte-identical.
