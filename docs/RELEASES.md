# Releases

`VERSION` in `tools/stage_rootfs.py` names the release and appears in
`/etc/os-release`. Publish the source beside the binaries, including the
corresponding BusyBox source.

| File | Contents |
|---|---|
| `ObfuscationOS-VERSION-ARCH.zip` | `kernel.bin`, `disk.img`, both launchers, `README.txt`, `BUILD.json`, `SOURCES.txt` and `LICENSES/` |
| `ObfuscationOS-VERSION-sources.tar` | Git archives of both recorded commits and the pinned upstream archives under `ports/` |
| `SHA256SUMS` | SHA-256 of the source tar and each selected ZIP |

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
(OS snapshot or kernel snapshot containing `build/sdk/ARCH/release`). Produce
these snapshots from the named commits, without local edits. The record relies
on the exporter and builder for this association. It provides consistency
checks, not a signed attestation.

Follow [Running the desktop](RUNNING_THE_DESKTOP.md) with release mode
throughout. Rebuild musl, BusyBox, compositor, desktop and network programs
using the matching SDK, compiler ABI and pins. Use the real desktop session,
without fixtures or startup acceptance. Supply `--kernel_sdk="$SDK"` during
configuration. To pin the filesystem tools, configure both `e2fsprogs_build`
and `e2fsprogs_manifest_sha256` as in [Storage](STORAGE.md). Put every
upstream archive in `$A`, including `gcc-14.3.0.tar.xz` from the
[MIPS64 supplement pin](plans/contracts/mips64-softfp.json), even when
packaging another architecture. The source set is common to all ten.

```sh
export SOURCE_DATE_EPOCH=1767225600
xmake -y -b rootfs-product
B=build/x86_64/release
```

This builds `distro_image` with a drivers-only OKAR and a 256 MiB journalled
ext4 disk with the desktop, console login and no acceptance programs. Missing
or unusable root disks stop boot with a recovery message. The development
`boot-archive` target keeps its rescue shell.

Keep `$B/product.json` with `$B/distro/kernel.bin` and
`$B/rootfs.product.img`. It records both commits, profile, mode, architecture,
SDK identity, input manifest hashes, source pins, epoch and final image hashes.
Its local section records paths for validation and stays out of the ZIP.
Keep the original images pristine.

## Package and verify

Run from the matching OS checkout. Set the QEMU version to the one used in
qualification. Repeat the first command per architecture, then make the common
source tar from one of the records.

```sh
python3 tools/build_release.py package --arch x86_64 --record "$B/product.json" \
  --archives "$A" --qemu-version 10.2.0 --out release
python3 tools/build_release.py sources --record "$B/product.json" \
  --archives "$A" --kernel-repo ../ObfuscationKernel --out release
python3 tools/build_release.py sums --out release
(cd release && sha256sum -c SHA256SUMS)
```

Both commands revalidate the SDK, revisions, pins and image hashes and reject
recorded build paths in either image. For relocated files use `--sdk`,
`--kernel` and `--rootfs`. Optional `--os-commit` and `--kernel-commit`
assert expected revisions. The source command needs both Git histories.
The ZIP includes the GCC runtime exception, the selected FreeType License
(FTL), and the notices for the Wayland and wlroots XML used to generate code.

Each archive is closed and checked before atomic publication. Use an empty
output directory for a new build. Checksums require the source and all ten
profiles by default. Repeat `--arch` on `sums` for a trial subset. Other files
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
  Match both hashes to `BUILD.json`. The workflow enables private diagnostic
  records only on its disposable copy. Keep logs and screenshots private.
- Also try the actual launchers on Linux, macOS and Windows with fresh copies.
  The workflow uses QMP, a test network, clock offsets and sometimes a mouse,
  and defaults to 640×480. Check the shipped 1024×768 window, builtin entropy,
  user networking and offline fallback, enrolment, persistence, shutdown,
  snapshot mode and default serial privacy. Check missing or old QEMU,
  headless builds, read-only images and a second launch against a busy disk.
- Verify missing, unrecognised and invalid root disks stop without a shell.
  Check the development rescue fixture separately.
- Confirm both commits are available, CI is green, the README limits hold
  and the published downloads independently match the checksum list.
