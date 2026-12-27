# Releases

A release is what people download to try the system without building it: one
package per architecture, their source, and checksums. `VERSION` in
`tools/stage_rootfs.py` names it, in the image (`/etc/os-release`) as in the
files.

| File | Contents |
|---|---|
| `ObfuscationOS-VERSION-ARCH.zip` | `kernel.bin`, `disk.img`, `start.sh`, `start.cmd`, `README.txt`, `SOURCES.txt`, `LICENSES/` |
| `ObfuscationOS-VERSION-sources.tar` | both repositories at the commits of the build, and every archive `ports/` pins |
| `SHA256SUMS` | checksums of the files above |

The disk is the image `rootfs-product`: the graphical session of
`rootfs-desktop` without the acceptance programs and test suites, on a 256 MiB
ext4 file system. The start scripts run the machine of
`scripts/qemu_desktop.py`, the one `scripts/test_desktop_workflow.py` tests, with
QEMU's default display and random number source in place of the host's.

## Make one

Build kernel SDK, ports, compositor, desktop and network programs as in
[RUNNING_THE_DESKTOP](RUNNING_THE_DESKTOP.md), with `release` for `debug`
everywhere, from committed trees. Then, for each architecture:

```sh
xmake -y -b distro_image
xmake -y -b rootfs-product
python3 tools/build_release.py package --arch x86_64 \
  --kernel build/x86_64/release/distro/kernel.bin --rootfs build/x86_64/release/rootfs.product.img \
  --archives $A --kernel-commit $(git -C ../ObfuscationKernel rev-parse HEAD) \
  --os-commit $(git rev-parse HEAD) --qemu-version 10.2.0 --out release
```

and once for all of them:

```sh
python3 tools/build_release.py sources --archives $A --kernel-repo ../ObfuscationKernel \
  --kernel-commit $(git -C ../ObfuscationKernel rev-parse HEAD) --os-commit $(git rev-parse HEAD) --out release
python3 tools/build_release.py sums --out release
```

Equal inputs give equal files. The tool refuses an archive that is not the one
its port pins, and a port without a licence text.

## Before it is published

- `scripts/test_desktop_workflow.py` passes on the kernel and disk *of the
  package*, on every architecture that is published.
- `start.sh` of the package starts.
- The kernel's and this repository's CI are green at the two commits.
- The known limits in `config/release-readme.txt` are true.

The source file is published wherever the packages are: BusyBox is under
GPL-2.0, which asks for the source at the same place.
