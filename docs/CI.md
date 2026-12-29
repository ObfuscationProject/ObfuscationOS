# CI

Only `kernel-sdk` checks out the independent
ObfuscationKernel repository, builds `kernel-sdk` (debug) for each fast-lane
profile and uploads the export. OS jobs check out only ObfuscationOS.
The producer publishes each manifest's SHA-256 separately as a job output.
`setup-sdk` checks that pin and validates the inventory for the requested
architecture and mode. Cross builds still check compiler compatibility.
They share the producer's SysToolchain package cache key, which includes the
host OS and CPU, target, version and kernel xmake configuration hash.
`source-format` checks the C and C++ files independently.

## Hosted tool tests

For each of x86_64, arm32 and ppc, four `tool-tests` jobs run alongside
`distro`. Each starts a fresh Python process per module with the same SDK
environment as `xmake -y -b artifact-test`. The x86_64 shard owning
`test_release_notices.py` also gets the checked upstream archives. This keeps
the byte comparison in that module's single invocation.

`python3 -B tests/run_tool_tests.py plan` prints the assignments and predicted
seconds. The runner discovers `tests/tools/test_*.py` from disk and assigns the
longest remaining module to the least loaded shard, breaking ties by name
and shard number. `tests/tool_times.json` supplies wall seconds, never a test
list. New modules get 0.1 seconds until measured. To refresh weights, use
the median of successful `seconds` readings per module from recent
`tool-results-*` artifacts. Keep the full module filename including `.py`.

With the three `OK_TEST_KERNEL_*` variables below set, reproduce a shard
with `python3 -B tests/run_tool_tests.py run 0 "$TMPDIR/results"`.
Verbose output goes to the Actions log and the artifact's `tests.log`.
Failures leave the other modules and shards running. A module records a
completion only after its nonempty suite finishes successfully and the child
exits cleanly. Each report includes elapsed time, test and skip counts and
failures. `tool-coverage` runs even after failure. It checks the matrix status,
requires every shard report and independently compares actual completions
against fresh discovery once per SDK. To audit unpacked reports locally, run
`python3 -B tests/run_tool_tests.py verify "$TMPDIR/results" x86_64 arm32 ppc`.

The Linux stat oracle also runs through unittest discovery. Its ten profiles
and two epochs use disposable raw images and synthetic logs. The standalone
command remains available for retaining its output.

## Time budget

The first timing sample used an x86_64 debug SDK, at most two concurrent
hosted modules and a shared disk. The four groups have 49, 50, 51 and 51
modules, each about **359 seconds** out of 1,436 seconds of local work.
The sample covers 201 modules. For 18 modules blocked by socket permissions
or LeakSanitizer, elapsed time includes failed runs. For `test_sessiond.py`
the weight is an estimated 60 seconds because 29 readiness timeouts dominated
the failed run. Replace these provisional values with successful CI timings
first. Actual shard times and case counts appear in `tool-coverage`.

In local module runs, caching repeated parsing by header contents brought
`test_kernel_sdk` from 125 to 27 seconds. Indexing trace ranges and avoiding
duplicate parsing brought `test_native_signal_wait` from 171 to 31 seconds
and `test_native_pipe_vector` from 75 to 38 seconds. The login tests still
perform their full password derivations.

These are **planning estimates in minutes per job instance**, with warm
caches and available runners. They exclude time waiting for dependencies
and runner queues. The tool estimate allows 50 / 4 = 12.5 minutes for the old
workload plus setup and reporting, before crediting the local speedups.
The remaining ranges are budgets for builds and guest gates, pending a
hosted run. Jobs on different branches of the workflow overlap.

| Job | Instances | Minutes each |
| --- | --- | --- |
| `source-format` | 1 | 1–3 |
| `kernel-sdk` | 3 profiles | 4–10 |
| `tool-tests` | 4 shards × 3 profiles | 13–16 |
| `tool-coverage` | 1 | under 2 |
| `distro` | 3 profiles | 8–20 |
| `ports` | x86_64, arm32 | 4–8 |
| `musl-userland` | x86_64 with packages, arm32 | 15–30, 6–12 |
| `store-packages` | 10 profiles, guest checks on x86_64 and arm32 | no estimate |
| `desktop-assets` | 1 | 3–8 |
| `desktop-host` | 1 | 8–20 |
| `desktop-reference` | native, Wayland | 4–10 |
| `desktop-native` | x86_64, arm32 | 12–30 |
| `desktop-guest` | x86_64, arm32 | 18–40 |

## Distribution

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
xmake qemu-distro --fs=simplefs --require-native --timeout=90
```

CI requires the OS-owned distribution completion marker, actual native timer
preemption, and the debug init/POSIX/external-pipeline acceptance marker in QEMU.
It also boots a real Virtio-backed ext4 root twice, saves and synchronizes a note,
reads it after restart, and checks the disk with `e2fsck` and `debugfs`. This
uses the journalled `rootfs-ext4` image. It does not establish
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
The maintenance boots use `oksh`. The journalled desktop jobs run
`getty` and graphical login. The Linux-activated `rootfs-ext4-journalled`
console profile is a separate target. The login lane, `xmake
getty-login-test`, is not part of CI because it needs the pinned Linux
journal-activation image, which hosted runners do not have; it runs locally
([GETTY_LOGIN](qualification/GETTY_LOGIN.md)).
The `musl-userland` job (x86_64 and arm32) covers the static musl userland
([MUSL_USERLAND](qualification/MUSL_USERLAND.md)). `tools/ports.py fetch`
downloads the musl 1.2.5, BusyBox 1.37.0, Vim 9.2.1617 and ncurses 6.5
archives from their descriptor URLs
and keeps them only when their SHA-256 equals the descriptor pin; the archives
are cached under a key derived from their descriptors and re-verified on every
use. The `ports` job uses `xmake port-build` for musl, BusyBox and
Vim with the profile's SysToolchain package. It also builds the network
programs. On x86_64 the job runs the shell and editor on hosted PTYs
using `tests/userland/interactive.py`. The desktop jobs and `musl-userland` restore the same sysroot,
staged programs and manifests. `rootfs-ext4` stages BusyBox and Vim under `/bin`
(`--userland_build` and `--vim_build`, each with its manifest hash), `qemu-distro --fs=ext4 --require-native` boots the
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

## Optional store

`store-packages` runs all [store recipes](STORE.md) offered for each target by
`tools/build_store.py` across all ten profiles. TinyCC is profile-specific.
PACE has a separate builder.
It caches SysToolchain and the archive inputs and rechecks the pins on
each run. The x86_64 and arm32 jobs reuse the verified SDK and ports
artifacts. Each package gets a fresh copy of the ext4 image for
`scripts/test_store_package.py`. The other profiles need only the cross
compiler and musl. The mips64 job builds the binary128 supplement. The
ppc job uses the same pinned GCC sources to build and cache a multilib
PowerPC compiler with SysToolchain binutils and uses the audited Clang 18
frontend. The job uploads the build report, logs and guest results.

## Desktop

The [compositor](COMPOSITOR.md) and [desktop](DESKTOP_APPS.md) jobs share
port archives through a descriptor-keyed cache. `tools/ports.py fetch`
checks the SHA-256 pins on every use. `desktop-assets` builds the scanner and
font subsets. `desktop-reference` builds one unsanitized host renderer per
backend for both guest profiles. The native reference uses the validated
x86_64 SDK. If the target's window or input header differs, the consumer
rebuilds that reference against its own SDK. All shared build bundles use
tar to preserve modes and hidden files. `restore-build` requires the producing
job's SHA-256 before extracting any bundle from this run.

`desktop-host` runs `tests/compositor/run_host_tests.py` and
`tests/desktop/run_host_tests.py` under ASan and UBSan and runs the greeter
and shell models. `desktop-guest` (x86_64 and arm32) builds the compositor and desktop with the profile's
SysToolchain package against the downloaded SDK, stages the compositor fixture,
the full ext4 root and the distribution's desktop image, and runs
`scripts/test_compositor.py`, `scripts/test_desktop_apps.py` and
`scripts/test_desktop_workflow.py` in QEMU. It also runs the sanitized
[window compositor model and the guest gate](WINDOW_COMPOSITOR.md).
`desktop-native` (the same two profiles) builds the window compositor and the
desktop for the kernel's windows. Both profiles run
`scripts/test_desktop_workflow.py` on the debug native desktop image.
Only x86_64 runs the native application models under ASan and UBSan
and the standalone `scripts/test_desktop_shell.py` gate.
The native job also publishes the [application SDK](APP_SDK.md) as
`app-sdk-<arch>-debug` with its archive checksum. It unpacks the archive
outside the checkout and verifies the pinned manifest. It builds the bundled
examples and gallery, then checks their executables, packages and producer records.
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

## Local coverage

Unless given `--no-qemu`, `xmake distro-test` boots both SimpleFS and
ext4 on the selected profile, including mips, mips64 and ppc.
Debug boots request native acceptance for both. The model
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
