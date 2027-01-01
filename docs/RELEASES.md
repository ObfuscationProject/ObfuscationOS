# Releases

`VERSION` in `tools/stage_rootfs.py` names the release and appears in
`/etc/os-release`. Publish the source beside the binaries, including the
corresponding BusyBox source.

| File | Contents |
|---|---|
| `ObfuscationOS-VERSION-ARCH.zip` | `kernel.bin`, `disk.img`, both launchers, `README.txt`, `BUILD.json`, `SOURCES.txt` and `LICENSES/` |
| `ObfuscationOS-VERSION-sources.tar` | Git archives of all recorded commits and the pinned upstream archives under `ports/` |
| `SHA256SUMS` | SHA-256 of the source tar and each selected ZIP |

Each ZIP starts the desktop directly in QEMU. The 256 MiB `disk.img`
is a writable journalled ext4 system disk. The kernel is separate.
Keep the pair together. The launchers require graphical QEMU 8.2 or
later, 9.1 or later on loongarch64 and 10.2 or later on ppc. See the
[first start guide](USER_GUIDE.md#start-the-release). The
[live installer](INSTALLING.md) is a separate build.

Alpha 3 packages with a [reviewed predecessor](design/UPGRADE.md) also
include `SYSTEM.json` and `upgrade.pyz`. The launcher pins the manifest.
Qualify each enabled profile with the previous published ZIP before release.

The generated launchers default to one CPU. On x86_64, aarch64 and rv64,
`sh ./start.sh -smp 2` or `start.cmd -smp 4` requests an experimental
multi-CPU boot. Put `-snapshot` first for a temporary disk. The count can
be 1, 2 or 4 and may appear only once. See the
[desktop qualification](qualification/DESKTOP_SMP.md) before changing a default.

## Make the images

Use clean committed trees. Export a release Kernel SDK in the kernel project
for each architecture. If the SDK manifest lacks `kernel_commit`, record the
revision **at export**, before switching revisions. For example, from the OS
tree with `SDK` pointing at the freshly exported x86_64 SDK, run

```sh
python3 tools/build_release.py sdk-record --arch x86_64 --sdk "$SDK" \
  --kernel-repo ../ObfuscationKernel
```

Keep the adjacent `$SDK.release.json` with the SDK. This binds the kernel
commit to the validated manifest hash. Per-profile build snapshots can instead
carry a trusted `.head` containing the full commit ID at the source root
(OS snapshot or kernel snapshot containing `build/sdk/ARCH/release`). Use
only a trusted producer that exports tracked files from that commit. For
example, create two new directories from the respective Git histories with

```sh
python3 tools/build_release.py snapshot --out "$WORK/os"
python3 tools/build_release.py snapshot --repo ../ObfuscationKernel --out "$WORK/kernel"
```

This exports HEAD with Git and writes `.head` last. It omits working edits,
untracked files and `.git`. Build inside each export without editing its
sources or adding files to source directories. Without Git, the revision
check relies on that procedure. In a checkout, the recorded tree must be
clean and source directories must also be free of untracked inputs,
including ignored headers. Keep build products outside those directories.

Follow [Running the desktop](RUNNING_THE_DESKTOP.md) with release mode
throughout. Rebuild musl, the MIPS64 supplement on mips64, BusyBox, Vim with ncurses, font subsets, window compositor,
desktop, network programs, pkg and the offline seed using the matching SDK,
compiler ABI and pins. Each builder records its current inputs. Admission
recomputes the complete inventory, including recipes, linker script, driver,
configuration and patches. Release userland links discard debug sections and
local symbols before hashing because libgcc can carry absolute paths in
both debug information and ELF file symbols. The musl driver
marks and verifies the Linux personality after linking. Staging verifies the
copies and strips symbols from private copies of desktop executables.
The window compositor and the desktop must be built with the same SDK and
for one backend, native by default. A native image names no Wayland, pixman or
keyboard sources and carries none of their notices, unless a seeded package
needs them.
For [external image stages](IMAGE_STAGES.md), supply the reviewed stage and
SDK pins during configuration. Preserve the exact producer sources and SDK
with the release before distributing an image built this way.
Use the [public-key package build](PACKAGES.md#product-seed) and supply
`--packages_build` and `--packages_manifest_sha256` to xmake. The product
requires an executable pkg, signed store seed, matching serial and the
admitted public keys. Image admission re-inspects the pkg ELF for the
requested architecture, static layout and Linux personality, and checks
its recorded ELF description. The release record rechecks their staged hashes.
Before a product build, add the reviewed SHA-256 fingerprints of the raw
public keys to [config/package-keys.json](../config/package-keys.json),
under `primary` and, if used, `rotation`. Both lists start empty. Use the
tagged host files from `oap.py keygen`. Keep the secret on the signing host.
Disposable fixture builds cannot supply product trust. All profiles in one
release set use the same source closure and track. Include the archives for
all package ports and their dependencies in `$A`. Include the pinned Vim and
ncurses archives even when the seed has no editors. Both enter the source tar
and both licences enter the ZIP. The disk also carries the Vim patch. BUILD.json records the
per-package inventory, source pins, recipes, notices and minimum ABI.
Build the private catalogue from each package builder's producer record.
Pass the same catalogue to `oap.py sign` and `xmake packages-build`.
Both check the package bytes against the producer's build roots. The roots
remain in local build records and join the final image path checks.
The product record pins the public catalogue by SHA-256. Repackaging
checks this digest even when several versions share all source inputs.
The source tar includes the pinned archives with their notices and the OS
export with its reviewed notices. Python's licence, third-party notices and
zlib licence must match the package copies.
For the [optional store](STORE.md), keep every input listed by
`tools/ports.py order NAME...` for the selected recipes in `$A`. The seed
determines which enter the common source tar. Release packaging checks
embedded notices against the pinned archives and local recipe inputs,
including static dependencies. The CA bundle is a PEM file with a
separate notice in `ports/cacert/NOTICE`. Keep the TLS licence selection
with each consumer, including the GPL-2.0 option used for Git.
The arm32 TinyCC package redistributes the compiler's soft-float runtime.
Retain the corresponding GCC source for the exact toolchain version,
GPLv3 and the GCC runtime exception with it.
SOURCES.txt lists the packages and LICENSES/packages holds their notices.
Use the real desktop session without fixtures or
startup acceptance. Keep `--journal_root=durable --net_probe=n --virtio_polling=n`.
The mounted-metadata qualification writer requires 1 KiB blocks and cannot
mount the product's 4 KiB filesystem. Supply `--kernel_sdk="$SDK"` during
configuration. To pin the filesystem tools, configure both `e2fsprogs_build`
and `e2fsprogs_manifest_sha256` as in [Storage](STORAGE.md). Put every
upstream archive in `$A`, including `gcc-14.3.0.tar.xz` from the
[MIPS64 supplement pin](plans/contracts/mips64-softfp.json), even when
packaging another architecture. The source set is common to all ten.

The source tar covers the recorded revisions and the listed upstream
inputs. The compiler supplies libgcc separately. All input manifests must
agree on the GCC version reported by the toolchain. Each ZIP's
`SOURCES.txt` gives the corresponding GNU source URL and
`GPL-3.0-or-later WITH GCC-exception-3.1` terms. For the MIPS64 supplement,
the arithmetic files and `longlong.h` carry LGPL 2.1 or later with additional
permission for linked executables. The MIPS machine header carries GPL 3 or
later with the GCC Runtime Library Exception. The ZIP includes the original
notices for every pinned C source and header and both sets of terms.

```sh
export SOURCE_DATE_EPOCH=1767225600
xmake -y -b rootfs-product
B=build/x86_64/release
```

This builds `distro_image` with a drivers-only OKAR and a 256 MiB journalled
ext4 disk with the desktop, console login and no acceptance programs. Missing
or unusable root disks stop boot with the failing status, reason and recovery
instructions. A missing executable `/init` is fatal too. The development
`boot-archive` target keeps its rescue shell.

Keep `$B/product.json` with `$B/distro/kernel.bin` and
`$B/rootfs.product.img`. It records the source revisions, profile, mode, architecture,
SDK identity, input manifest hashes, source pins, compiler runtime, epoch and final image hashes.
Its local section records paths for validation and stays out of the ZIP.
Keep the original images pristine.

### Ports offline seed

For a [pinned Ports set](IMAGE_STAGES.md#one-ports-set-per-profile)
prepare a fresh private directory before the public-key package build.
Use the matching application SDK, Kernel SDK, toolchain and musl build.

```sh
python3 tools/build_release.py seed --arch "$ARCH" --mode release --sdk "$SDK" \
  --ports-set "$SET" --ports-set-manifest-sha256 "$SET_PIN" \
  --stage-app-sdk "$APP" --stage-musl-build "$MUSL" --stage-toolchain "$TC" \
  --track "$TRACK" --minimum-abi "$MIN_ABI" --serial "$SERIAL" --out "$D/seed"
```

This rechecks both stages, the library inventory and every package, then
writes `repo/` with an unsigned INDEX and a sibling `catalogue.json`.
Review the catalogue and follow the [signing procedure](PACKAGES.md#product-seed)
with that repository and catalogue. Pass both to the public-key packages
build. The original set stays unsigned and unchanged. Signing keys remain
outside the build and the repository.

For `sources` and `sums` below add `--ports-repo "$PORTS"` naming a local
Git repository containing the recorded commit. The source tar includes
the exact ObfuscationPorts Git export alongside the OS, kernel, upstream
sources and GCC used by the SDK. Its digest must match the set. The tools
also check the exported recipes, descriptors, image inputs, licences and
embedded notices. Use the same named set and Ports revision across profiles.
For a mixed TinyCC matrix make the source tar from x86_64.

## Package and verify

Run from the matching OS checkout. Set the QEMU version to the one used in
qualification, in `MAJOR.MINOR` or `MAJOR.MINOR.PATCH` form. Both `package`
and `sums` require at least 10.2 on ppc, 9.1 on loongarch64 and 8.2 on
each other profile. Repeat the first command per architecture, then make the common
source tar from one of the records.

```sh
python3 tools/build_release.py package --arch x86_64 --record "$B/product.json" \
  --archives "$A" --qemu-version 10.2.0 --out release
python3 tools/build_release.py sources --record "$B/product.json" \
  --archives "$A" --kernel-repo ../ObfuscationKernel --out release
python3 tools/build_release.py sums --archives "$A" --kernel-repo ../ObfuscationKernel --out release
(cd release && sha256sum -c SHA256SUMS)
```

The package and source commands revalidate the SDK, revisions, pins and image hashes.
They check both images, every ZIP member and the generated archives for
recorded build and worktree directories, home and media paths and Windows
drive paths. ZIP members are checked unpacked; compressed bytes are not read as
text. The Git exports are uncompressed. Pinned upstream archives are
checked as supplied. `tools/release_paths.py` lists the allowed guest strings
and source examples. A kernel path failure requires a corrected kernel input.
For relocated files use `--sdk`,
`--kernel` and `--rootfs`. Optional `--os-commit` and `--kernel-commit`
assert expected revisions. Run `sources` and `sums` from the OS Git checkout
with the recorded Git histories available. The ZIP records the qualified QEMU version
in `BUILD.json`. It includes the GCC runtime exception, the selected FreeType
License (FTL), applicable protocol notices and file-level notices.
Each Wayland protocol reference follows its own port. Packaging checks
every `LICENSES/` path in `SOURCES.txt` against the ZIP contents.

Each `ports/COMPONENT/NOTICES` groups identical blocks by upstream path and
inclusive line range. On a pin, configuration or source list change, review
the BusyBox target objects (including libbb and bundled compression code),
musl sources across the ten profiles and the desktop libraries' compilation
units and included files. Check the staged keyboard sections against the
full upstream keymap and retain the notices for the source-only layouts.
Use the build logs and compiler dependency lists.
Preserve the original bytes. Update the reviewed inventory in
`tests/tools/test_release_notices.py` and run the archive comparison with

```sh
RELEASE_ARCHIVES="$A" python3 tests/tools/test_release_notices.py
```

Each archive is closed and checked before atomic publication. Use an empty
output directory for a new build. Checksums require the source and all ten
profiles by default. Before writing checksums, `sums` compares the inner
archives with fresh Git exports and all upstream archives with the pins.
It regenerates each ZIP's file list, modes, notices, launchers, README and
source list, checks the public record, repeats the path scan and verifies both image hashes.
A package that some profiles lack, such as TinyCC, is missing from their
records only: the source archive holds the union, so make it from the record
of a profile with every package, x86_64. `--os-commit` lets a later checkout
of the tools check a set built from that commit.
Repeat `--arch` on `sums` for a trial subset. Other files
in the output directory are excluded.

## Reproducibility

The outer archives use sorted members, fixed modes and a fixed timestamp.
Repackaging the same images, public record, version strings, templates,
notices, upstream files and Git archive bytes with the same archiver and
compression versions should give identical bytes. The product filesystem
derives its UUID and directory hash seed from the release, architecture,
commits and epoch. Its creation and staged inode times use
`SOURCE_DATE_EPOCH` (default 1767225600). This does not establish bit-for-bit
rebuilds from source. Toolchains, host tools, input manifests and filesystem
allocation can still affect the result.

## Before publication

- Run `scripts/test_desktop_workflow.py` on the extracted pristine images for
  i386, x86_64, aarch64, arm32, rv64, rv32, loongarch64, mips, mips64 and ppc.
  Check the initial offset clock on all ten. On ppc and loongarch64 the
  workflow also checks the clock after `admin sntp`.
  Match both hashes to `BUILD.json`. The workflow enables private diagnostic
  records only on its disposable copy. Keep logs and screenshots private.
- Also try the actual launchers on Linux, macOS and Windows with fresh copies.
  The workflow defaults to the shipped 1024×768 tablet machine with builtin
  entropy, reboot enabled and a temporary IDE kernel overlay on x86. It uses
  QMP, a test network, a clock offset and no local display. Check the local
  window, user networking and offline fallback, enrolment, persistence, shutdown,
  snapshot mode and default serial privacy. Check missing or old QEMU,
  headless builds, read-only images and a second launch against a busy disk.
- Verify missing, unrecognised and invalid disks and a missing or
  non-executable `/init` stop with a reason and no shell or ready markers.
  Check the development rescue fixture separately. Try a Windows QEMU path
  containing a literal `%OS%` and check that all probes use that executable.
- Confirm all recorded commits are available, CI is green, the README limits hold
  and the published downloads independently match the checksum list.
