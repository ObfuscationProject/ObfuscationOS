# CI

The workflow has seven jobs. `kernel-sdk` checks out the independent
ObfuscationKernel repository, builds `kernel-sdk` (debug) for each fast-lane
profile, and uploads the export. `distro` checks out only ObfuscationOS and downloads that artifact;
it has no kernel source checkout, gitlink, or recursive-submodule requirement.
`musl-userland`, `desktop-host`, `desktop-native` and `desktop-guest` are described below;
`source-format` checks the C and C++ files.

The distro job validates manifest architecture/mode, compiler ABI, artifact
hashes, UAPI and libc, host compatibility models, rootfs formats, and links the
OS-owned kernel extension to the exported kernel/runtime archives. Cross-repository
changes to the SDK producer and consumer must be published together before CI
can consume the new kernel target.

Local equivalent after exporting the matching kernel SDK:

```sh
xmake f -y -m debug -a x86_64 --kernel_sdk=/path/to/kernel-sdk
xmake -y -b artifact-test
xmake -y -b kernel-sdk-check
xmake -y -b uapi-test
xmake -y -b libc-test
xmake -y -b compat-test
xmake -y -b distro_image
xmake -y -b linux-driver-compat
xmake -y -b rootfs-simplefs
xmake -y -b rootfs-ext4
xmake qemu-distro --fs=simplefs --require-native --timeout=30
```

CI requires the OS-owned distribution completion marker, actual native timer
preemption, and the debug init/POSIX/external-pipeline acceptance marker in QEMU.
It also boots a real Virtio-backed ext4 root twice, saves and synchronizes a note,
reads it after restart, and checks the disk with `e2fsck` and `debugfs`. This
uses the explicitly supported non-journalled ext4 format; it does not establish
crash consistency or physical hardware support. The local architecture matrix
contains ten native profiles; the CI fast lane runs x86_64, arm32 and ppc, with
the ext4 persistence check on x86_64 only. On ppc, `qemu-distro --require-native`
selects the measured e500v2 single-CPU profile (`qemu_distro.py --native-profile`),
the only one native PPC ELF admission accepts; it needs the pinned QEMU 10.2.0,
as native userland stops after timer preemption on QEMU 8.2.
The fast lane also runs `xmake tty-sessions-test`, the native TTY/session/
job-control probe on its own `/dev/ptmx` pairs
([GETTY_LOGIN](qualification/GETTY_LOGIN.md)). It reconfigures the tree
without the startup acceptance that `--require-native` left on, so the image
it boots reaches the maintenance shell directly and does not repeat the
acceptance boot.
CI leaves `native_console_login` unset (auto): only the journalled product
image runs getty and login, and CI builds no journalled image, so every image
it boots keeps the maintenance console. The login lane, `xmake
getty-login-test`, is not part of CI because it needs the pinned Linux
journal-activation image, which hosted runners do not have; it runs locally
([GETTY_LOGIN](qualification/GETTY_LOGIN.md)).
The `musl-userland` job (x86_64 and arm32) covers the static musl userland
([MUSL_USERLAND](qualification/MUSL_USERLAND.md)). `tools/ports.py fetch`
downloads the musl 1.2.5 and BusyBox 1.37.0 archives from their descriptor URLs
and keeps them only when their SHA-256 equals the descriptor pin; the archives
are cached under a key derived from their descriptors and re-verified on every
use. `xmake port-build` builds musl and BusyBox with the profile's SysToolchain
package, `rootfs-ext4` stages BusyBox as `/bin` (`--userland_build` with the
build manifest's exact hash), `qemu-distro --fs=ext4 --require-native` boots the
image with native acceptance, and `xmake musl-shell-test` runs
`sh-acceptance.sh` and BusyBox `testsuite/runtest` against
`ports/busybox/testsuite-gate.txt`: a failure the plan does not list, or a listed
failure that passes, fails the job. The port build manifests and the guest
receipt are uploaded as `musl-userland-<arch>-debug`. On x86_64 the job then runs
`scripts/test_packages.py` (install, upgrade and rollback across power cuts) and
`scripts/test_installer.py` (the recovery image formats a zeroed disk and installs
the base system on it, which then boots; [PACKAGES](PACKAGES.md)), and
`scripts/test_python_package.py` (CPython as an installed package; [PYTHON](PYTHON.md)). ppc is not in this job:
the SysToolchain 0.1.1 `powerpc-eabi` archive is `--disable-multilib`, has no
soft-float `nof` libgcc, and `tools/ports.py` refuses it for ports
(SysToolchain issue #1); the ppc `distro` job says so in a notice and runs the
okcrt lane only.

Two jobs cover the Wayland compositor and the desktop applications
([COMPOSITOR](COMPOSITOR.md), [DESKTOP_APPS](DESKTOP_APPS.md)). The host job
also compares the release notice blocks with the pinned archives. Both fetch the
port archives with `tools/ports.py fetch` into one cache keyed by the port
descriptors; cached bytes are checked against their SHA-256 pins on every use.
`desktop-host` (scope=model, no guest) builds the scanner and the font subsets
and runs `tests/compositor/run_host_tests.py` and `tests/desktop/run_host_tests.py`
under ASan and UBSan. `desktop-guest` (x86_64 and arm32) builds musl, BusyBox,
the network programs, the compositor and the desktop with the profile's
SysToolchain package against the downloaded SDK, stages the compositor fixture,
the full ext4 root and the distribution's desktop image, and runs
`scripts/test_compositor.py`, `scripts/test_desktop_apps.py` and
`scripts/test_desktop_workflow.py` in QEMU. It also runs the sanitized
[window compositor model and the guest gate](WINDOW_COMPOSITOR.md).
`desktop-native` (the same two profiles) builds the window compositor and the
desktop for the kernel's windows, runs the native programs' model tests under
ASan and UBSan, and works through the image that ships with
`scripts/test_desktop_workflow.py`; `desktop-guest` does that for the Wayland image.
The workflow gate enables reports on a private copy of the debug desktop disk
and works through the first session. [Release qualification](RELEASES.md)
repeats it on the packaged images. On x86_64 the `distro` job also boots
the frozen renderer fixture (`system-gui-fixture-image`,
[GUI](GUI.md)), whose model tests run at startup.
`xmake toolchain-dir` gives the steps that need an explicit toolchain the
configured one. Manifests, serial logs, screendumps and results are uploaded as
`desktop-<arch>-debug`, including `build/desktop/gate-window-compositor`
even on gate failure. The other eight profiles run locally; ppc cannot join
for the reason `musl-userland` cannot.

`distro-test` still builds ext4 images on MIPS/MIPS64/PPC but explicitly skips
their native ext4 boot check until those platforms have a block transport.
Broader packaging checks remain available through `xmake distro-test`. The model
tests retain their separate scope; their boot markers alone do not prove native
execution. Native execution does not imply hardware SMP or runtime module loading.
`qemu_distro.py --smp N` (`xmake qemu-distro --smp=N`) boots N vCPUs and also
requires the kernel's `OK_SMP` line to fit them; CI boots one vCPU and runs no
SMP gate ([SMP_STRESS](qualification/SMP_STRESS.md)).

`artifact-test` runs every suite under `tests/tools` against the SDK artifact,
with `OK_TEST_KERNEL_SDK`, `OK_TEST_KERNEL_ARCH` and `OK_TEST_KERNEL_MODE` set.
Suites that also compare against the kernel itself (its SDK producer
`tools/export_sdk.py` or its source headers) import `tests/tools/kernel_checkout.py`
and skip without a sibling `ObfuscationKernel` checkout, which CI does not have.
They run in the umbrella workspace (`python3 scripts/workspace.py cross-tests`,
also part of `distro-all` and `matrix`), where `OK_REQUIRE_KERNEL_CHECKOUT=1`
makes a missing checkout an error; `OK_KERNEL_CHECKOUT` points them at a paired
`wt/kernel-*` worktree.
