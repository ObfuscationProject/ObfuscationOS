# Pinned image inputs from ObfuscationPorts

The default build uses the [local port recipes](../ports/README.md). No task
looks for stages. A stage directory contains exactly `manifest.json` and
`stage/`. Use a private, stationary directory for the whole build. Take
each SHA-256 from an independently reviewed record, authenticated by release
engineering for a release. A digest printed by a producer identifies bytes
but cannot establish their provenance.

## Configure an image

Use the same architecture, mode, toolchain directory, exported kernel SDK
and admitted static musl build as the application SDK export. Supply the
unpacked application SDK and the SHA-256 of **its manifest**, not the tar.
For example, with reviewed pins in the environment and directories under
`$D`, run

```sh
xmake f -c -y -a x86_64 -m debug --kernel_sdk="$K" --systoolchain_dir="$TC" \
  --stage_musl_build="$D/musl" --stage_app_sdk="$D/app-sdk" \
  --stage_app_sdk_manifest_sha256="$APP_PIN" \
  --busybox_stage="$D/stages/busybox" --busybox_stage_manifest_sha256="$BUSYBOX_PIN" \
  --vim_stage="$D/stages/vim" --vim_stage_manifest_sha256="$VIM_PIN"
xmake -y -b rootfs-ext4
```

Each pair replaces just one pair in the usual configuration. Keep
`--userland_build` and `--userland_manifest_sha256` for local BusyBox,
or `--vim_build` and `--vim_manifest_sha256` for local Vim. Never give
both forms for one component. Vim needs BusyBox. A minimal userland can
omit Vim. Reconfigure with `-c` when changing providers. The same choices
apply to the full, desktop, setup and release trees where those components
are installed. Rescue and product boot archives stay independent.

`tools/stage_rootfs.py` takes the corresponding hyphenated options, plus
`--arch`, `--mode`, `--kernel-sdk` and `--stage-toolchain`. The image builder
checks the SDK release, interface, exact kernel manifest, ABI, compiler and
binutils, source pins, musl profile and exported musl files, linker script
and terminal description. Local peers must use the same musl manifest and
cross tools. A matching architecture or kernel ABI alone is insufficient.

The x86_64 BusyBox binaries can differ with identical input versions and
configuration. Ports passes `ARCH=x86_64` to make. The x86_64 makefile
requests `-malign-data=abi`. A local build that derives the architecture
from the full cross-tool path can miss this flag. For a controlled
comparison, set `ARCH=x86_64` in the environment of the local BusyBox
build. Keep the usual independent ELF and guest checks.

## Wayland target libraries

Use the same application SDK as above. Pass the following options to
`xmake compositor-build`, `xmake wayland-bridge-build` and
`xmake desktop-build --backend=wayland`, alongside the standard profile,
musl, toolchain, output and any architecture-specific options.

```sh
  --kernel-sdk="$K" --stage-app-sdk="$D/app-sdk" --stage-app-sdk-manifest-sha256="$APP_PIN" \
  --wayland-stage="$D/stages/wayland" --wayland-stage-manifest-sha256="$WAYLAND_PIN"
```

Keep the admitted host scanner for the compositor and desktop. They generate
the system shell, input method and virtual keyboard protocols locally.
The bridge needs neither the scanner nor source archives. The desktop still
needs `--archives` for HarfBuzz and its usual font inputs. The native SDK
bootstrap and hosted tests keep their own source builds. Keep the local
window, input, ELF, session, OAP and package checks.

To assemble the Wayland desktop pass the usual pinned compositor and
desktop builds, the shared stage SDK and musl options above, and
`--wayland_stage="$D/stages/wayland" --wayland_stage_manifest_sha256="$WAYLAND_PIN"`
to `xmake f`. Both builders must name that same stage and SDK. For an
already built bridge fixture, pass `--wayland-stage-manifest-sha256` to
`xmake packages-build` with the bridge build and its pin. Target input
records bind the stage and reader. Consumed archives are recorded separately
from locally built ones. Include the stage pin in any target build cache key.

## Review and updates

* `tools/image_stage.py` reads format 1. It checks canonical JSON, all pins,
  the complete tree, file types, sizes, modes and hashes. Images pass the
  static Linux ELF inspector. Library stages require ordinary ar archives.
  Review target archive members and ABI before approving a library pin.
* `tools/image_inputs.py` binds upstream filenames and hashes to the local
  descriptors. Compare the producer's descriptor, recipe and shared helper
  with `config/image-stages.json`. Patches, Vim selection, vimrc and BusyBox
  notices must match local bytes. Review the BusyBox fragment and
  `config/busybox-applets.txt` together with store exports. The resolved
  configuration pin normalizes only debug and PowerPC extra flags after
  checking both. Review the entire payload against a fresh reference build.
  `data_pin` hashes the sorted JSON file table (Python default separators,
  no trailing newline), excluding the program and separately checked
  BusyBox configuration. It covers paths, modes, sizes and hashes.
* `config/wayland-stage.json` contains the six source records from the Ports
  descriptor, recipe inputs, XML copyright hashes and a hash of the sorted
  non-archive paths relative to `stage/`, one per line with a final newline.
  `tools/wayland_stage.py` checks those records against local sources,
  patches and notices, and requires the five named archives. Review the
  complete inventory, including the 27 XKB files, before updating the pins.
* `tools/build_release.py product` receives stages separately from local
  `--input` pairs. It rechecks the inputs and installed image programs,
  links, runtime and licences. The ordinary product input names remain.
  `image_stages` records SDK, musl, manifest, recipe and data pins.
  `wayland_stage` records SDK, policy and archive pins. Source and licence
  packaging still checks the original archives and XML.

## Consumer inventory

| Area | Consumers and responsibilities |
| --- | --- |
| Production | `xmake/ports.lua`, `tools/ports.py` and `tools/build_vim.py` build the local programs. `tools/build_store.py` shares the ncurses build and owns store recipes. `tools/export_app_sdk.py` supplies the native bootstrap. |
| Image | `xmake.lua`, `xmake/arch.lua`, `xmake/targets.lua` and `tools/stage_rootfs.py` select maintained roots, desktop defaults, applet and editor links, rescue precedence, tests, licences, full ext4 (journalled and legacy), login, setup and product images. `xmake/tasks.lua` carries same-profile choices through reconfiguration, QEMU and shell gates. |
| Runtime | `apps/login/main.c` and `apps/gui/terminal/main.c` choose Vim when installed. Terminal, `apps/admind/command.c` and `apps/sessiond/process.c` use or advertise the system shell. |
| Store and packages | `tests/tools/test_ports.py` checks BusyBox against store commands. Image admission also checks seed OAP exports. `tools/build_packages.py`, `tools/package_seed.py`, `tools/package_compositor_fixture.py` and `xmake/{packages,compositor}.lua` check bridge fixtures and provenance. |
| Desktop | `tools/build_compositor.py` builds compositor, probes and bridge. `tools/build_desktop.py` builds clients. `xmake/{compositor,desktop}.lua` pass explicit inputs. `scripts/test_desktop_apps.py` and `scripts/test_desktop_shell.py` exercise installed commands. |
| Acceptance | `scripts/test_musl_shell.py`, `ports/busybox/testsuite-gate.txt` and `tests/userland/{sh-acceptance.sh,busybox-suite.sh,vim-check.sh,interactive.py}` use the guest tree or explicit binaries. `scripts/startup_size.py` accounts for both programs. `scripts/test_desktop_clipboard.py` and `tests/python/checks.py` use separate command copies. |
| Release | `tools/release_records.py` binds builders and profiles. `tools/build_release.py` packages records, archives and notices. `tools/release_paths.py` recognizes Vim guest literals. |
| Automation | `.github/actions/archives/inputs.py` and `.github/workflows/ci.yml` retain local archive, ports, store, musl-userland and desktop jobs. See `tests/tools/test_{rootfs_profiles,ports,build_store,musl_shell_runner,tty_sessions_runner,build_release,release_notices,tool_shards}.py` and the stage tests. |

## One Ports set per profile

Local recipes remain the default. For the external path, use a native
application SDK bootstrapped against the same Kernel SDK, static musl,
compiler and mode. In ObfuscationPorts run
`python3 scripts/release_set.py release --arch "$ARCH" --mode release --sdk "$APP" --sdk-sha256 "$APP_PIN" --toolchain "$TC" --archives "$A" --out "$SET"`.
The `release-small` rehearsal keeps the three stages and selects tree,
Lua and TinyCC. The full selection matches `build_store.RECIPES`.
Unsupported TinyCC profiles record `not_offered`. A missing offered
program, extra result, conflicting provider or different profile fails.

Authenticate the SHA-256 of `$SET/manifest.json` as `$SET_PIN`. The
canonical manifest binds the Ports Git export, SDK manifest, recipe
hashes, upstream archive pins, all three stage manifests and each OAP.
Keep the entire directory stationary. The set supplies the SDK pin.
A separate SDK pin, if supplied, must agree.

Pass `--ports-set="$SET" --ports-set-manifest-sha256="$SET_PIN" --stage-app-sdk="$APP"`
to both Wayland builders in place of the individual stage options above.
Use their usual scanner, kernel, musl, fonts, archive and toolchain
arguments. Prepare the [offline seed](RELEASES.md#ports-offline-seed)
from this exact set. With the resulting public-only packages build,
configure the product with the usual compositor, desktop, network and
packages pairs and these options

```sh
  --desktop_backend=wayland --desktop_session=y \
  --ports_set="$SET" --ports_set_manifest_sha256="$SET_PIN" \
  --stage_app_sdk="$APP" --stage_musl_build="$MUSL" --systoolchain_dir="$TC"
```

Omit local userland and Vim pairs and individual stage options.
Review `config/ports-store.json` against the committed store descriptors,
exports and recipes. The distribution retains its source closure, OAP,
notice, BusyBox collision and key policies. The signed seed must contain
exactly the selected OAPs and name the same set digest. The record keeps
the entire manifest and its digest alongside the image and library records.

## Remaining migration work

Before retiring local recipes, publish authenticated set and SDK pins for
all ten profiles and both modes, retain matching SDK exports, and switch
CI including artifact and cache inventories. Qualify the full store,
mixed and staged roots, PTY, guest, desktop and release gates across that
matrix. Replace remaining dependencies on local descriptors, store policy,
notices, tests, scanner inputs and the native FreeType bootstrap. Individual
stages supplied outside a set still need separate producer source records.
