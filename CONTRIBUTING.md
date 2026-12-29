# Contributing to ObfuscationOS

Start with [AGENTS.md](AGENTS.md), [the running system](docs/ARCHITECTURE.md)
and the [documentation index](docs/README.md). Use the code and tests for
current behaviour. Plans describe intended work.

## Work in a topic tree

[The worktree convention](docs/PLAN.md) gives each topic its own
`../wt/os-TOPIC` tree. A change to a kernel contract needs a paired
`../wt/kernel-TOPIC` tree. Change the producer and export there, then
update admission, rejection tests and consumers here. Keep release and
debug artifacts separate. Never embed kernel sources, build the kernel
in this tree or borrow headers from the producer checkout.

Keep userland, desktop and driver compatibility tests with the OS. Put
bounded qualification notes under `docs/qualification/` and receipts and
prototypes in ObfuscationEvidence, keyed by repository revision and branch.
`docs/plans/STATUS.md` is generated from the ledger. Explain what ran, on
which profile, and what the test cannot establish.

## Build from an export

Use a Linux host with Python 3, xmake, host C and C++ compilers and
e2fsprogs for disk images. Start at the OS root. Set `OK_TEST_KERNEL_SDK`
to an exported directory containing `manifest.json` for the requested
architecture and mode. The example assumes an x86_64 debug export. This
first check runs on the host without a cross compiler.

```sh
export OK_TEST_KERNEL_ARCH=x86_64 OK_TEST_KERNEL_MODE=debug
python3 -B tools/kernel_sdk.py validate --sdk "$OK_TEST_KERNEL_SDK" \
    --arch "$OK_TEST_KERNEL_ARCH" --mode "$OK_TEST_KERNEL_MODE" --require-fat-filesystem
```

If you need a new export, the producer target is `kernel-sdk` in the
**independent** kernel project. The default lookup here is
`../ObfuscationKernel/build/sdk/ARCH/MODE`. For a paired worktree or
downloaded artifact, pass the directory explicitly. Xmake resolves the
SysToolchain package unless you supply `--systoolchain_dir=DIR`, where
`DIR/bin` contains the matching [cross tools](toolchains/README.md).
The image build checks the actual GCC target and full version against
the SDK. Correct an ABI or hash error by selecting matching inputs and
rebuilding affected consumers.

```sh
xmake f -y -a x86_64 -m debug --kernel_sdk="$OK_TEST_KERNEL_SDK"
xmake -y -b kernel-sdk-check
xmake -y -b distro_image
xmake -y -b rootfs-ext4
```

This builds a maintenance image, with outputs under `build/x86_64/debug`.
For a desktop follow the [port and desktop builds](docs/RUNNING_THE_DESKTOP.md#build).
Desktop staging needs `--systoolchain_dir` for the target `objcopy`.
Supply BusyBox and Vim together, matching compositor and desktop builds,
and each build's manifest SHA-256. Use `--backend=native` on the desktop
builder for the default OS backend. The builder itself defaults to Wayland.
Xmake configuration uses `--kernel_sdk`. Individual build tasks that
take an SDK use `--kernel-sdk`. Use `rootfs-desktop` for development and
[the release procedure](docs/RELEASES.md) for `rootfs-product`.

Keep **i386, x86_64, aarch64, arm32, rv64, rv32, loongarch64, mips, mips64
and ppc**. The `arch-matrix` task builds sysroot and apps across those
profiles using the default per-profile SDK layout. It rejects a single
SDK override. With explicit exports configure each profile separately.
Image linkage, packaging and guest checks are separate steps.

## Style and inputs

* Write documentation, identifiers and short explanations of intent in
  English. Localise user-facing strings in both English and Chinese.
* Use the repository's xmake definitions and C11 conventions. Build kernel
  extensions as freestanding C++23. Prefer static dispatch in hot algorithms.
  Keep run-time interfaces at module and device boundaries.
* Use `.clang-format` and clang-format 22.1.8. Set `CLANG_FORMAT` if the
  executable is outside PATH. `scripts/format.py` accepts individual paths.
  CI uses its check mode on tracked sources. Regenerate the icon table from
  `tools/desktop/icons.py` when changing icons.
* Pin third-party archives and record licences. Keep upstream material in
  the port workflow. Implement interface behaviour independently. Do not
  copy Linux or other GPL-2.0 source into the OS.

## Add a program

For a separately distributed app, follow [APP_SDK.md](docs/APP_SDK.md).
The [examples](examples/app-sdk/xmake.lua) include the exported
`xmake/app.lua` and set a target name, output directory and the `ok.app`
rule with `app_interface = 1`, version and C sources. Set `gui = true`
for a window. Check the executable and inspect the resulting package with
the SDK tool. A store [launcher entry](docs/PACKAGES.md#store-launcher-entries)
has its own metadata and points to an exported command.

For a built-in desktop application, follow [Calculator](apps/gui/calc).

1. Put the application and its model under `apps/gui/NAME` and tests under
   `tests/desktop`. Use `lib/gui` for the window and translated controls.
   New apps and services target musl and the Linux personality. The frozen
   `modules/system-gui` renderer has no product launchers.
2. In [build_desktop.py](tools/build_desktop.py) declare sources, compile
   and link the binary, include it in the appropriate program inventories
   and cover sources and headers in `source_hashes` for each backend.
   Check the hosted build as well as the target build.
3. Add an [entry](apps/gui/entries/calc.desktop) and list its ID in
   `launcher_files()`. Match the basename and `ID`, give an absolute
   `EXEC`, a `NAME_KEY` from [names.tsv](apps/gui/names/names.tsv) and a
   unique numeric `ORDER`. Supply a matching icon or select one with `ICON`.
   Update the launcher tests, Help and any scripted workflow ordering.
4. Rebuild the desktop and restage the root with the new hash. In a guest,
   launch the program as an ordinary user, perform an operation, close and
   reopen it, then check logout and shutdown.

## Add a store recipe

Start with [the SQLite descriptor](ports/sqlite/port.json) and
[build_store.py](tools/build_store.py). Set the name to the port directory,
pin the version, archive, URL, SHA-256 and licence, list dependencies and
use build system `sources` with the builder path. Start with `planned` and
an empty profile list. Record execution only for profiles actually tested.
The source inventory compares the checkout with tracked inputs. Update the
expected descriptor inventory in `tests/tools/test_ports.py`.

```sh
python3 -B tools/ports.py validate
python3 -B tools/ports.py order sqlite
```

Replace `sqlite` with the new dependency root to see the fetch order.
Register a `Recipe` in `RECIPES` with the builder, summary, notice mapping
and any extra build inputs. The builder receives the build helper, source
directory and unpacked dependencies. Return a mapping of relative package
paths to built files. Files under `bin/` become exported commands. Include
licences, test the package inventory and update `scripts/test_store_package.py`
with a meaningful guest check. Keep target execution out of host builds.

Follow [STORE.md](docs/STORE.md) for the cross build and
[PACKAGES.md](docs/PACKAGES.md#product-seed) for the producer record, catalogue
and signed seed. Keep signing material outside the product. Verify install,
use, reboot, removal and interrupted updates on disposable disks.

## Choose the checks that match the change

Add a regression that fails before a fix when a hosted model can show the
problem. Use focused unittest names from the OS root. For example, these
commands cover the handbook and selected SDK rejection paths.

```sh
PYTHONPATH=tests/tools python3 -B -m unittest test_documentation \
    test_desktop_tools.FontSetTests.test_guide_pages \
    test_desktop_tools.FontSetTests.test_incomplete_guide \
    test_desktop_tools.AdmissionTests.test_guide_image \
    test_desktop_tools.AdmissionTests.test_calculator_image \
    test_desktop_shell_tools.EntryTests.test_format
PYTHONPATH=tests/tools python3 -B -m unittest \
    test_kernel_sdk.KernelSdkTests.test_reject_wrong_arch_and_mode \
    test_kernel_sdk.KernelSdkTests.test_reject_mismatched_native_interface_abi \
    test_kernel_sdk.KernelSdkTests.test_mismatched_compiler_abi
```

The hosted modules below live under `tests/tools`. Guest runners live
under `scripts`. Use their required artifacts for the same profile.

| Change | Hosted checks | Integration checks |
| --- | --- | --- |
| SDK, okcrt or ABI | `test_kernel_sdk`, affected `test_native_*_sdk` and wrapper models | Rebuild `kernel-sdk-check`, `uapi-test`, `libc-test`, `distro_image`, rootfs and modules. Check native acceptance and the desktop. |
| Init, login or session | `test_native_control`, `test_native_login_main`, `test_sessiond`, `test_rootfs_profiles` | `test_getty_login.py`, `test_desktop_services.py`, `test_power_actions.py` |
| Windows, apps or input | `test_desktop_tools`, `test_desktop_shell_tools`, affected `tests/desktop` and `tests/window_compositor` models | `test_desktop_shell.py`, `test_desktop_workflow.py`, `test_input_method.py` |
| Drivers and devices | `test_virtio_drivers`, `test_desktop_drivers`, `test_audio_mixer`, `compat-test` for Linux models | Check module loading and the relevant block, net, input or playback runner. |
| Storage or staging | `test_mkext4`, `test_stage_rootfs`, `test_rootfs_profiles` | `test_persistent_ext4.py`, `test_durable_ext4.py` and reboot with the same disk |
| Ports or packages | `test_ports`, `test_build_store`, `test_package_manager`, `test_package_seed` | `test_musl_shell.py`, `test_store_package.py`, `test_packages.py` |
| Release | `test_build_release`, `test_release_notices` with pinned archives | Validate the shipped pair and signed seed with `test_product_packages.py`. |

For installed Help, edit the marked block in
[Running the desktop](docs/RUNNING_THE_DESKTOP.md#quick-guide) and the
[Chinese TSV](apps/gui/editor/guide.zh.tsv) together. Each blank-line-separated
English paragraph, with whitespace collapsed, is a key. Give it one tab and
its Chinese text. Keep the first line in sync with the guest clipboard test.
Rebuild the fonts and desktop if their inputs change. Staging compares
the English and Chinese Help files with the generated pages.
Index each new Markdown manual once in [docs/README.md](docs/README.md).
The hosted link test checks repository-relative inline links, images and
Markdown heading fragments. It does not fetch external URLs or check the
separate kernel repository.

## What CI runs

[The workflow](.github/workflows/ci.yml) runs on pushes, pull requests
and manual dispatch. [CI.md](docs/CI.md) explains the artifact handoffs.

* Source formatting runs independently. The kernel job exports debug SDKs
  for x86_64, arm32 and ppc. Consumers verify each manifest pin. Four
  hosted shards per SDK discover `tests/tools/test_*.py`. Coverage checks
  completed module runs. Distribution jobs build images and check native
  guests and terminal sessions. x86_64 adds compatibility models, the
  frozen renderer guest and ext4 persistence.
* x86_64 and arm32 share port builds with the musl and desktop jobs.
  Package recovery, installer and Python guest checks in the musl job
  run on x86_64. Desktop jobs build assets and references, run hosted
  models including sanitizer checks and exercise native and Wayland images.
  The native job also exports the app SDK and builds its examples.
* The store job builds the `build_store.py` recipes on all ten profiles.
  Its package guests run on x86_64 and arm32. A successful cross build
  alone says nothing about execution on the other eight.
