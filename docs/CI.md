# CI

## Job graph

[The workflow](../.github/workflows/ci.yml) runs on pushes, pull requests
and manual dispatches. The 42 original job instances keep their profile and
shard assignments. One new job prepares the store download cache.
A matrix dependency waits for the whole producer matrix.
The two store matrices share a step list, as do the two reference jobs.

| Prerequisites | Jobs that can start |
| --- | --- |
| None | `source-format`, `kernel-sdk` × 3, `desktop-assets`, `store-inputs` |
| `kernel-sdk` | `tool-tests` × 12, `distro` × 3, `ports` × 2 |
| `tool-tests`, even on failure | `tool-coverage` |
| `store-inputs` | `store-packages` × 8 for i386, aarch64, rv64, rv32, loongarch64, mips, mips64 and ppc |
| `store-inputs`, `kernel-sdk`, `ports` | `store-guests` × 2, displayed as `store-packages` for x86_64 and arm32 |
| `kernel-sdk`, `ports` | `musl-userland` × 2 |
| `desktop-assets` | `desktop-host` and Wayland `desktop-reference` |
| `desktop-assets`, `kernel-sdk` | `native-reference`, displayed as `desktop-reference (native)` |
| `kernel-sdk`, `ports`, `desktop-assets`, Wayland `desktop-reference` | `desktop-guest` × 2 |
| `kernel-sdk`, `ports`, `desktop-assets`, `native-reference` | `desktop-native` × 2 |

Only `kernel-sdk` checks out ObfuscationKernel. It uses runner tools and
xmake to export one debug SDK per fast-lane profile. All other jobs check
out ObfuscationOS. The OS `setup-sdk` action verifies the producer's manifest
SHA-256, inventory, architecture and mode. Cross builds also check compiler
compatibility. No kernel source headers enter the OS jobs.

## Caches and artifacts

| Cache | Contents and invalidation |
| --- | --- |
| `clang-format-*` | Wheels under `~/format-wheels` for clang-format 22.1.8, Ubuntu image and host CPU. A fresh venv installs offline and the formatter checks its version. |
| `systoolchain-*` | Binary SysToolchain package under `~/.xmake/packages/s/systoolchain` keyed by release 0.1.1, Ubuntu image, runner CPU, target and binary recipe revision. The kernel producer passes its exact key to OS cross builds. Bump the revision in both places when changing binary package options. |
| `port-archives-*` | Two distinct descriptor hashes for `~/port-archives`. One covers musl, BusyBox, Vim and ncurses. The x86_64 package job uses e2fsprogs, Python and zlib. |
| `archives-store-*` | All transitive source archives of the current store recipes in `~/store-archives`. The independent primer fetches once on a cold run. Each consumer rechecks and can fetch on eviction. |
| `archives-{assets,desktop,native,notices}-*` | Separate `~/desktop-archives` sets. Assets need Wayland, HarfBuzz and both Noto sources. Native needs FreeType, HarfBuzz, Unihan and Jieba. Desktop adds Wayland, protocols, Pixman, libxkbcommon and keyboard data. Notices use the eight sources covered by the upstream comparison. |
| `fonts-*` | Only the font manifest and shared data, including licences. Keyed by host image and CPU, compilers, Python, glyph sets and `font_inputs()` source hashes. Every hit goes through `admit_fonts` before packaging. |
| `store-gcc-*` | Pinned GCC source archive under `~/store-gcc` for mips64 and ppc, keyed by the soft-float contract. |
| `store-powerpc-*` | Multilib compiler and libgcc under `~/store-powerpc`. Keyed by host, SysToolchain version, GCC contract and [build script](../.github/powerpc.sh). Saved immediately after installation. Binutils links are refreshed on each runner. |

[Archive groups](../.github/actions/archives/inputs.py) hash just the selected
filenames, URLs and SHA-256 pins. Up to three independent downloads run together.
Every source goes through `ports.fetch` on cache hits too. Bad bytes fail.
APT checks installed packages first. Only download operations have automatic
retries. There is no retry of a build, assertion, timeout or failed guest.

The SDK, ports, desktop assets and references move between jobs as artifacts
of the same run. The OS checks the producer's digest before unpacking a tar
bundle. The reference tar carries only the two renderers, fonts, manifest,
log and applicable header hashes. The model binaries stay on the builder.
Port logs remain in the ports bundle and musl receipts. Guest artifacts keep
serial output, screenshots and results, including on failure. The application
SDK retains its full standalone archive and checksum.

[Paired checks](../.github/checks.sh) run at most two commands concurrently.
Each gets an independent output directory and a private writable disk. Both
statuses are collected, with separate names in the Actions summary and
separate log groups. A failure remains fatal across subsequent pairs.
Hosted tool summaries give each module name, time, case count and skips.
A frame change during capture can delay the comparison until the sample
is stable. A failed comparison ends the check.

## Repeat one failed test

Use the OS revision of the run and unpack its matching
`kernel-sdk-<arch>-debug` artifact into `kernel-sdk/`. Copy the manifest
digest from the producer's job summary. From the repository root, in Bash
with xmake and the relevant host dependencies installed, run the following
example. Substitute the architecture and the dotted test ID from
`tool-results-<arch>-<shard>/tests.log`.

```bash
set -eo pipefail
export OK_TEST_KERNEL_SDK="$PWD/kernel-sdk"
export OK_TEST_KERNEL_ARCH=x86_64 OK_TEST_KERNEL_MODE=debug
export PYTHONDONTWRITEBYTECODE=1
: "${SDK_SHA256:?Set SDK_SHA256 to the producer manifest digest}"
printf '%s  kernel-sdk/manifest.json\n' "$SDK_SHA256" | sha256sum --check --strict
python3 -B tools/kernel_sdk.py validate --sdk "$OK_TEST_KERNEL_SDK" \
  --arch "$OK_TEST_KERNEL_ARCH" --mode "$OK_TEST_KERNEL_MODE"
PYTHONPATH=tests/tools python3 -B -m unittest -v \
  test_tool_shards.ToolShards.test_real_matrix_covers_discovery
```

For the archive-backed x86_64 notice case, first run
`PYTHONPATH=tools python3 -B .github/actions/archives/inputs.py fetch notices`
and set `export RELEASE_ARCHIVES="$HOME/desktop-archives"`. Missing inputs
will be downloaded. To run one whole module, use
`python3 -B tests/run_tool_tests.py module test_release_notices.py "$TMPDIR/module.json"`
with a fresh output path under an existing `TMPDIR`.

For a guest failure, restore the same inputs and repeat the build steps
of that job up to the failed check. For each downloaded bundle use
`bash .github/actions/restore-build/restore.sh /path/to/bundle.tar "$BUNDLE_SHA256"`
from a clean checkout with the digest from that producer’s summary.
Use the matching debug configuration
and keep its package signing material local. Run only the named command
after `start_check "…"` with a new `--out` path. For example, with the x86_64
store guest build present, this runs just the Lua install and reboot check.

```bash
out=build/x86_64/debug
toolchain=$(xmake toolchain-dir | tail -1)
scratch=$(mktemp -d)
python3 -B scripts/test_store_package.py --arch x86_64 \
  --qemu "$toolchain/bin/qemu-system-x86_64" --kernel "$out/distro/kernel.bin" \
  --rootfs "$out/rootfs.ext4.img" --packages-build build/ports/packages-x86_64-debug \
  --package build/store/packages/lua-*.okpkg --out "$scratch/lua"
```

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
hosted modules and a shared disk. The original four groups had 49, 50, 51 and 51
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

The following are **estimated warm-cache minutes per instance**, excluding
queue time and prerequisites. The original CI budgets supply the baseline
except for store jobs, whose ranges are rough estimates from the serial
recipes, configure steps and two guest boots per package. No hosted timing
sample was available for this change. The projections assume two usable CPUs
and allow for serial work and disk contention. Job timeouts are unchanged.

| Job | Before | After | Main reason |
| --- | ---: | ---: | --- |
| `source-format` | 1–3 | 1–2 | Local wheel install |
| `kernel-sdk` | 4–10 | 4–10 | Same builds, fewer package updates |
| `tool-tests` | 13–16 | 12–15 | Omit system QEMU installation, smaller notice inputs |
| `tool-coverage` | <2 | <2 | Same independent audit |
| `distro` | 8–20 | 8–20 | Only x86_64 needs system QEMU for persistence |
| `ports` | 4–8 | 4–8 | Already shared, same PTY checks |
| `store-inputs` | — | 1–2 | One cache primer across ten jobs |
| `store-packages` (eight cross builds) | 35–75 | 22–48 | Two concurrent recipes, earlier start |
| `store-guests` (x86_64, arm32) | 45–95 | 28–60 | Two recipes and then two package checks at a time |
| `musl-userland` (x86_64) | 15–30 | 14–28 | Overlap installer and package tests |
| `musl-userland` (arm32) | 6–12 | 6–12 | Unchanged boots |
| `desktop-assets` | 3–8 | 1–3 | Reuse validated subsets |
| Both reference jobs | 4–10 | 3–8 | Parallel objects, smaller upload, earlier Wayland start |
| `desktop-host` | 8–20 | 6–16 | Reuse scanner and sanitized compositor, parallel objects |
| `desktop-native` (x86_64) | 12–30 | 9–23 | Parallel objects and overlapping shell and workflow boots |
| `desktop-native` (arm32) | 12–30 | 11–28 | Parallel objects, one workflow gate |
| `desktop-guest` | 18–40 | 14–32 | Parallel objects and overlapping application and workflow boots |

For example, if the store guests finish last, the estimated path through
SDK, ports and store guests changes from 53–113 to 36–78 minutes.
The primer runs alongside SDK production. Cold PowerPC GCC, a cache eviction,
mirror failure or a busy runner can dominate instead. Two compilers or
emulators increase peak RAM and I/O. Compare per-job times, cache hits,
peak disk use and gate timeouts on comparable hosted runs before tightening
any budgets. A stricter single comparison may expose a timing bug.

The two desktop jobs still build the target window compositor independently.
A separate producer would delay both backends until it had acquired another
runner, SDK, sysroot and fonts. The store and Python image jobs each generate
local signing keys. No private keys or mutable disk images enter shared caches.
The maintenance and startup acceptance builds also stage different init
configurations. Keep both even when their output filenames match.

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
contains ten native profiles. The CI fast lane runs x86_64, arm32 and ppc, with
the ext4 persistence check on x86_64 only. On ppc, `qemu-distro --require-native`
selects the measured e500v2 single-CPU profile (`qemu_distro.py --native-profile`),
the only one native PPC ELF admission accepts. It needs the pinned QEMU 10.2.0,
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
and keeps them only when their SHA-256 equals the descriptor pin. The archives
are cached under a key derived from their descriptors and re-verified on every
use. The `ports` job uses `xmake port-build` for musl, BusyBox and
Vim with the profile's SysToolchain package. It also builds the network
programs. On x86_64 the job runs the shell and editor on hosted PTYs
using `tests/userland/interactive.py`. The desktop jobs and `musl-userland` restore the same sysroot,
staged programs and manifests. `rootfs-ext4` stages BusyBox and Vim under `/bin`
(`--userland_build` and `--vim_build`, each with its manifest hash), `qemu-distro --fs=ext4 --require-native` boots the
image with native acceptance, and `xmake musl-shell-test` runs
`sh-acceptance.sh` and BusyBox `testsuite/runtest` against
`ports/busybox/testsuite-gate.txt`. A failure the plan does not list, or a listed
failure that passes, fails the job. The port build manifests and the guest
receipt are uploaded as `musl-userland-<arch>-debug`. On x86_64 the job then runs
`scripts/test_packages.py` (install, upgrade and rollback across power cuts) and
`scripts/test_installer.py` (the recovery image formats a zeroed disk and installs
the base system on it, which then boots, see [PACKAGES](PACKAGES.md)), and
`scripts/test_python_package.py` (see [PYTHON](PYTHON.md)). The ppc job omits musl because
the SysToolchain 0.1.1 `powerpc-eabi` archive is `--disable-multilib`, has no
soft-float `nof` libgcc, and `tools/ports.py` refuses it for ports
(SysToolchain issue #1). The ppc `distro` job says so in a notice and runs the
okcrt lane only.

## Optional store

`store-packages` cross-builds all offered [store recipes](STORE.md) in
`tools/build_store.py` across the ten profiles. TinyCC is offered only on i386,
x86_64, aarch64 and arm32. Each recipe has its own work directory, driver,
HOME and log. The parent assembles the catalogue in recipe order and runs
the combined repository checks. PACE has a separate builder.
The x86_64 and arm32 jobs reuse the verified SDK and ports artifacts. Each package gets a fresh copy of the ext4 image for
`scripts/test_store_package.py`. The other profiles need only the cross
compiler and musl. The mips64 job builds the binary128 supplement. The
ppc job uses the same pinned GCC sources to build and cache a multilib
PowerPC compiler with SysToolchain binutils and uses the audited Clang 18
frontend. The job uploads the build report, logs and guest results.

## Desktop

The [compositor](COMPOSITOR.md) and [desktop](DESKTOP_APPS.md) jobs share
port archives through a descriptor-keyed cache. `tools/ports.py fetch`
checks the SHA-256 pins on every use. `desktop-assets` builds the scanner and
validates the font subsets. Each reference job builds one unsanitized host
renderer for both guest profiles. The native reference uses the validated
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
even on gate failure. Native receipts use `desktop-native-<arch>-debug`.
The other eight desktop profiles run locally.

## Local coverage

Unless given `--no-qemu`, `xmake distro-test` boots both SimpleFS and
ext4 on the selected profile, including mips, mips64 and ppc.
Debug boots request native acceptance for both. The model
tests retain their separate scope; their boot markers alone do not prove native
execution. Native execution does not imply hardware SMP or runtime module loading.
`qemu_distro.py --smp N` (`xmake qemu-distro --smp=N`) boots N vCPUs and also
requires the kernel's `OK_SMP` line to fit them. CI boots one vCPU and runs no
SMP gate ([SMP_STRESS](qualification/SMP_STRESS.md)).

`artifact-test` runs every suite under `tests/tools` against the SDK artifact,
with `OK_TEST_KERNEL_SDK`, `OK_TEST_KERNEL_ARCH` and `OK_TEST_KERNEL_MODE` set.
Suites that also compare against the kernel itself (its SDK producer
`tools/export_sdk.py` or its source headers) import `tests/tools/kernel_checkout.py`
and skip without a sibling `ObfuscationKernel` checkout, which CI does not have.
They run in the umbrella workspace (`python3 scripts/workspace.py cross-tests`,
also part of `distro-all` and `matrix`), where `OK_REQUIRE_KERNEL_CHECKOUT=1`
makes a missing checkout an error. `OK_KERNEL_CHECKOUT` points them at a paired
`wt/kernel-*` worktree.
