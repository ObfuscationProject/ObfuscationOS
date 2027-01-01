# Build an application for ObfuscationOS

ObfuscationOS runs ordinary programs as user processes. This SDK builds
static C and hosted C++ programs against musl and marks them for the
system's Linux system call interface. Hosted exports also support
[dynamic musl executables](#hosted-c) for development images. The desktop toolkit draws into windows managed
through `/dev/windows`. A command-line program needs no desktop.

You can build on a Linux host without checking out ObfuscationOS or
ObfuscationKernel. You need Python 3.10 or newer, a host C11 compiler
called `cc` for the package parser, GNU env with `-S` and the matching
SysToolchain installation. Set `OK_APP_TOOLCHAIN`
to the directory containing `bin/<triple>-gcc` and the matching Binutils.
The manifest gives the target triple in `toolchain.triple`.
For minimal C++ include the C++ frontend (cc1plus on GCC).
For hosted C++ install the matching `bin/<triple>-g++` too.
The SDK supplies libraries and build tools. It does not contain a compiler,
an operating system image or any signing key.

**Licences.** The GUI library (okgui including AppKit) is GPL-3.0
(GPL-3.0-only). The kernel interface headers under `include/ok/uapi`
are being moved to MPL-2.0. Check the notices on the specific version
you receive. This change concerns the headers only. The SDK links the GUI
library statically. Its licence and the notices for musl, fonts, compiler
runtime and other components still matter when distributing an application.
See `manifest.json` and `sysroot/usr/share/licenses`.

## Use oksdk

Start with the [tested bilingual window tutorial](SDK_TUTORIAL.md) and
[interface 1](SDK_INTERFACE.md). Both ship inside the SDK. Use only an
authenticated export. Follow [setup](SDK_TUTORIAL.md#set-up-once) to set the five OK_APP variables and put
`$OK_APP_SDK/bin` on PATH. The executable `oksdk` uses Python's standard
library. It needs no checkout, kernel headers or Python packages. The
host compiler builds the guest format and icon parsers in scratch space.
xmake is optional for this workflow.

- `oksdk reference` checks and prints the path to `docs/SDK_REFERENCE.md`.
  This searchable manual is generated at export from the installed headers,
  package format header and interface.json. It includes inline functions,
  callbacks, constants, record layouts, ownership notes and working examples.
  The SDK directory is read-only throughout.
- `oksdk doctor` checks the pin, files, ABI, compiler and tools, including
  nm, host cc, debugfs, resize2fs and the profile's QEMU executable.
  Add `--cxx` to check the minimal C++ frontend.
  Each pinned cross tool must be a regular file with execute permission.
  Use `--qemu PATH` or OK_APP_QEMU to override its name. Missing guest
  tools don't prevent building or publishing.
- `oksdk new demo --template console` creates a C program. Use `window`
  for C with AppKit or `window-cpp` for C++20. Use `--dir .` in an empty
  directory. The C++ example uses the compiler frontend without the
  standard library, exceptions or RTTI. Remove `minimal_cxx` for an SDK
  with hosted libstdc++. Try `oksdk new demo --template controls` for a
  C window with a Done button. The template names `drawing`, `files`,
  `sound` and `worker` also make complete projects with launchers.
  Use short lowercase names with digits and hyphens. Start with a letter
  or digit. At version 1.0 the maximum is 23 characters.
- Run the other project commands beside `app.json`. It names the version,
  summary, exported commands, licence identifier, sources, optional
  launcher ID and guest tests. Put additional files below `assets/share`.
  Lint and packaging fail if an asset directory cannot be read.
  Replace the private placeholder LICENSE and identifier before publishing.
  `oksdk lint` checks names, common SPDX identifiers or a LicenseRef,
  a nonempty notice, literal includes and private imports. The guest
  parser checks the bilingual launcher, command and icon, including PNG
  decoding. Templates require an explicit icon. Lint cannot prove licence
  compliance or follow arbitrary generated code or macros.
- `oksdk build` writes a checked executable in `bin`, unstripped copies
  in `symbols` and `compile_commands.json` under `build/ARCH/MODE`.
  Point the editor there. Pick debug mode for source lines. `oksdk package`
  rebuilds and writes to `repo` and `records` there. If a file replacement
  fails, the publisher restores the previous files under the repository
  lock. Keep the output on one filesystem with hard link support. Use `--out DIR`
  consistently for a different output. The tutorial shows indexing, signing
  and verification. The index covers every package in that directory.
  Combine multiple projects by packaging into a common fresh output
  for the same profile. Publish only the signed repo. Keep its sibling
  catalogue, records and keys private.
- For multiple profiles, put one object per architecture in a local JSON
  file. For example, one entry is
  `"arm32":{"sdk":"sdk/arm32","mode":"debug","sha256":"PIN","toolchain":"tc/arm"}`.
  Paths are relative to that file. Include `ppc_clang` on ppc.
  `oksdk build --arch all --profiles profiles.json` requires all ten
  entries and builds serially into separate directories. The same works
  with doctor and package. Select one with `--arch rv64`.

### If a step fails

| Symptom | What to check |
| --- | --- |
| Shell cannot find oksdk | Prepend the absolute SDK bin directory to PATH. Unpack the tar with execute permissions preserved. |
| SHA-256 mismatch | Use the trusted manifest pin for the unpacked profile. Use the archive pin only to check the tar. A compiler with the same version can have different bytes. |
| cc or headers missing | Install the host C development tools for lint and packaging. For target headers use the SDK compiler flags. A base export supports minimal C++ only. |
| Cannot find app.json | Change into the directory created by new. Keep the SDK and project separate. |
| Launcher rejected | Match ID to the desktop filename, use an exported EXEC under /usr/pkg/bin and try ICON=app. Keep both UTF-8 names on single lines. |
| Already indexed | Choose a fresh output, e.g. `oksdk package --out next`. Pass `--out next` on every repo, sign and signed guest command. |
| No serial prompt or no window | Use the maintenance bundle for this profile. Check QEMU display support with `-display help`. For the greeting try `--display none --arg=--window-test`. |

### Existing projects

For an independent repository copy `sdk/templates/repository/` from the
export, including its hidden workflow directory. Its README describes the
offline inputs, one-profile build and serial ten-profile build. The
[store examples](STORE.md#external-lua-and-nano-recipes) are ready to copy
beside the build script. A package build consumes the application SDK alone.
The SDK producer has already checked the matching Kernel SDK.

Use `oksdk new demo --template port --system cmake` and put the trusted
existing project in `demo/upstream`. Choose `autoconf` for a release tree
with an executable configure or `make` for a Makefile. Set `program` to the
built executable relative to the build directory, `options` to an argument
array for configure, CMake or make, and `cxx` to true for hosted C++
startup. Makefiles must honour CC, CXX, AR and RANLIB. Use cross-aware
projects that never execute target tools at build time. Each build keeps
its generated port sources under the profile output for editors. Remove
old port directories when finished. See the [external recipes](STORE.md)
for independent pinned archives and dependencies.

Alternatively use the export's `cross/toolchain.cmake` with
`-DCMAKE_TOOLCHAIN_FILE=`, `cross/meson.ini` as the Meson cross file
(with @DIRNAME@ support), or include `cross/xmake.lua` for the okgui
package. Use bin/ok-cc, bin/ok-c++, bin/ok-ar, bin/ok-ranlib, bin/ok-strip,
bin/ok-nm, bin/ok-readelf, bin/ok-objcopy and bin/ok-objdump for target
tools. Clear PKG_CONFIG_PATH and set PKG_CONFIG_LIBDIR to the
absolute `cross/pkgconfig` directory for okgui and image. The wrappers
select the same compiler, headers, startup files, link script, supplements
and personality marker as oksdk. They verify the SDK on standalone use.
For repeated invocations configure once as below and point OK_APP_DRIVER
at the resulting private driver.json for that build. Regenerate local
build directories, drivers and editor databases after moving the SDK.

### Run, test and debug

Get the separate `sdk-image-ARCH-debug` artifact from the same native CI
build as `app-sdk-ARCH-debug` (x86_64 or arm32), or the equivalent from
your distributor. Check the tar against its trusted SHA-256. Set IMAGE to
the absolute path of sdk-image.tar. Run beside app.json. The [tutorial](SDK_TUTORIAL.md#install-and-run-on-a-disk-in-qemu)
shows how to install the exact snapshot you signed.

Use a matching disposable **maintenance** image with a journalled ext4
root, /bin/pkg, /srv and a root oksh prompt on serial. A product login
image will not work. For windows include the native window compositor
and fonts on the disk and supply the same build's window-probe with
`--app` support. The probe is an image fixture. Its manager interface
stays outside the SDK. Image publishers can bundle the disk as
`disk.img`, the loader as `kernel.bin` and the optional `window-probe` as
regular files at the root of a tar. The runner also accepts `kernel.elf`
in older non-x86 archives.
For a URL require an independent SHA-256 of the tar. Use only trusted
images and projects.

```sh
oksdk test --kernel "$KERNEL" --rootfs "$DISK"
oksdk run --kernel "$KERNEL" --rootfs "$DISK" --probe "$PROBE"
oksdk run --image "$IMAGE" --image-sha256 "$IMAGE_PIN" --gdb 1234 --timeout 900
```

By default both commands rebuild and sign with a random key in memory.
With `--pub PATH/TO/signing.pub` they verify the existing signed output
and its package record instead. Keep the corresponding records, symbols
and app.json. Edits to the source need a new package. Both modes use
resize2fs and debugfs to stage the signed repository on a fresh disk
copy with a guest public key file containing 64 lowercase
hex digits and a newline. The guest installs the exact
version using pkg with a temporary key directory. The serial console
streams to the terminal. A failed install, missing journalled root,
nonzero exit, lost prompt or timeout fails the command. The default
timeout is 300 seconds per step, including time waiting to send input.
After boot the runner waits for a distinct completion record and the
shell prompt after each command. QEMU and scratch files go away on exit.
Choose a QEMU display with `--display` (default sdl for windows).
`oksdk run` opens a graphical session for projects with a launcher.
Only `run` takes repeated `--arg=VALUE` options.

`oksdk test` runs the first exported command with each entry in `tests`, for
example `[{"args":["--test"],"expect":"passed"}]`. Expected lines are
optional. Use short printable ASCII arguments. The greeting tests the
translation path without opening a window. Set `"window":true` on a
test for a graphical session. This requires a launcher and the probe.
Other entries still run on the maintenance console. The probe starts
the compositor, creates a desktop and runs the application as uid 1000.
The maintenance console itself runs programs as root. The probe supplies
a window session only. Use a normal signed-in desktop with audiod for
sound and a writable user home for settings. The five interactive sample
templates use `oksdk run`. Add tests to app.json before using `oksdk test`
with those templates.

With `--gdb 1234`, QEMU pauses before boot and listens on loopback.
In a target-aware GDB use `file PATH/sdk-greeting.debug` from the printed symbol
directory, `target remote 127.0.0.1:1234`, `hbreak main` and `continue`.
Map `/usr/src/app` to the project with GDB's `set substitute-path`.
This is a system debugger. Other processes may map the same addresses.
Verify the instruction bytes and current process at a stop.

## From an empty directory to a launcher

This alternative needs xmake, tar, sha256sum, cut and install.
The xmake project below builds eleven examples, including a window with
a packaged launcher.

Get the SDK archive for your system's **architecture and mode** and its
SHA-256 from a trusted source. Start in a fresh directory containing
`app-sdk.tar`. Set `TRUSTED_ARCHIVE_SHA256` to the expected hash and
substitute your toolchain directory below. This example uses x86_64 debug.
The archive contains the complete project. Its windowed hello example
opens a label and a primary Done button. Follow the signing and installation
steps below in the same shell.

```sh
set -e
printf '%s  app-sdk.tar\n' "$TRUSTED_ARCHIVE_SHA256" | sha256sum --check --strict
tar -xf app-sdk.tar
export OK_APP_SDK="$PWD/app-sdk"
export OK_APP_SHA256="$(sha256sum "$OK_APP_SDK/manifest.json" | cut -d' ' -f1)"
export OK_APP_ARCH=x86_64 OK_APP_MODE=debug
export OK_APP_TOOLCHAIN=/path/to/x86_64-elf
export PATH="$OK_APP_SDK/bin:$PATH"
sdk() { python3 -IB "$OK_APP_SDK/tools/app_sdk.py" --interface 1 "$@"; }
sdk verify
oksdk reference
mkdir project
install -m 644 "$OK_APP_SDK"/examples/app-sdk/* project/
cd project
xmake build -P . -j2
for name in hello button welcome notes pictures network gallery drawing files sound worker; do
    sdk check "build/bin/sdk-$name"
done
sdk pkg inspect "build/repo/sdk-welcome-1.0$(sdk pkg extension)"
```

Verify the archive checksum **before unpacking or running any SDK code**.
The example obtains the manifest pin from an authenticated archive.
Keep that pin in the consuming project's build configuration. Recomputing
it on each invocation would accept a replacement SDK. An adjacent checksum
alone cannot authenticate a download.

The [examples](../examples/app-sdk) create commands in `build/bin`,
installable store packages in `build/repo` and one JSON producer record per
package in `build/records`.

| Target | What to try |
| --- | --- |
| `sdk-welcome` | Windowed hello and a packaged launcher. Start a project with `welcome.c`, `sdk-welcome.desktop` and its target in `xmake.lua`. |
| `sdk-drawing` | Scroll a chart painted with clipped fills and discs. |
| `sdk-files` | Read the first line of /etc/os-release or a small regular file supplied as an argument. |
| `sdk-sound` | Play a short pulse on a worker. The label reports an unavailable mixer outside a signed-in audio session. |
| `sdk-worker` | Press Wake worker within five seconds. The UI kicks a waiting event queue and AppKit delivers the result on the UI thread. |
| `sdk-notes` | Type a single-line note. Enter saves it privately. Close and reopen to load it. |
| `sdk-pictures` | Pass picture paths as arguments. Browse with Previous and Next and scroll tall images. Without arguments it opens the desktop's ridge sample. The example scales the first frame in file orientation to 400 pixels wide and at least one pixel high. Its painter samples only the intersection of the scaled image and the scroll clip. |
| `sdk-network` | Send Hello to a UDP echo service on loopback port 7070. The UI stays responsive. A missing service produces a failure label. |
| `sdk-gallery` | Switch Light and Dark, open Options and try all controls. Drag rows to progress. Show a dialog and dismiss its toast. |
| `sdk-hello`, `sdk-button` | Earlier console and low-level okgui examples. |

Each package exports its command under `/usr/pkg/bin`. Keep each build
profile in a separate output directory. The commands are target programs.
Do not try to run them on the build host.

The ten architecture names are `i386`, `x86_64`, `aarch64`, `arm32`, `rv64`,
`rv32`, `loongarch64`, `mips`, `mips64` and `ppc`. Modes are `debug` and
`release`. For ppc, also set `OK_APP_PPC_CLANG` to the pinned Clang 18.1.3
executable. It compiles for Linux. The powerpc-eabi GCC links with its
`nof` soft-float multilib. A hard-float-only toolchain will fail.

## Write your own program

Use a normal `main` function. The example project includes the SDK rule once.
The bundled Welcome target looks like this. To start a new project, keep
the first two lines of the example `xmake.lua`, add the target below and
bring along its source and declaration.

```lua
target("sdk-welcome")
    set_kind("phony")
    set_targetdir("build")
    add_rules("ok.app", {app_interface = 1, version = "1.0", gui = true,
                         launcher = "sdk-welcome.desktop", sources = {"welcome.c"}})
```

The rule owns compilation, linking, stripping, inspection and packing.
For a GUI target `launcher` (CLI `--launcher`) copies a declaration to
`share/applications` in the store package. The host runs the guest parser
before publishing. Match ID to the file stem, EXEC to the exported command
and APP_ID to the identifier passed to `ak_create`. Provide both labels.

```text
ID=sdk-welcome
EXEC=/usr/pkg/bin/sdk-welcome
NAME_EN=Welcome
NAME_ZH=欢迎
ORDER=100
APP_ID=org.example.welcome
ICON=app
```

Set the optional `summary` rule field (CLI `--summary`) to a store description
of up to 120 printable ASCII characters. The bilingual names stay in the
launcher. Older rules ignore this field.

Use a built-in icon in this rule. For an additional PNG or other assets
follow the manual staging instructions below.
The rule rechecks the SDK on every build. Omit `gui` for a console application.
The target name is also the package name and exported command. Use lowercase
letters, digits, `+`, `-` and `_`, starting with a letter or digit. Keep the
complete filename including the suffix from `sdk pkg extension` within 31 bytes.

The rule and `sdk build` compile GUI C sources with `-std=c11` and
`-D_POSIX_C_SOURCE=200809L`. They map absolute source directories to
stable names under `/usr/src`, including filenames used by `__FILE__`.
For C-only programs they reject a nonempty `.ctors` section before
packaging. Musl runs `.init_array` at startup. Only the C++ link adds
the startup code that walks `.ctors`.

For a project with its own build system, the same operations are available
without xmake.

```sh
sdk build --name sdk-welcome --version 1.0 --gui --launcher sdk-welcome.desktop --out separate welcome.c
sdk configure --out local
python3 -IB "$OK_APP_SDK/tools/musl_cc.py" local/driver.json -O2 -s hello.c -o local/hello
sdk check local/hello
```

`configure` verifies the compiler and writes a **local** driver profile.
Regenerate it after moving the SDK, toolchain or project. Run `sdk verify`
before using that profile directly. The C driver takes GCC-style arguments.
For a manual GUI link put `-lokgui -lharfbuzz -lfreetype` after your objects.
Add `-limage` for PNG encoding. Shared objects and PIE are outside this
driver's contract. Use `sdk build` for automatic stripping and packaging.

## The application interface

Interface **1** covers the documented C entry point and headers, native
window and font conventions, static Linux executable format, rule and
package workflow. Raise it before a breaking change to those contracts,
including a change that forces existing applications to rebuild to keep
running. Compatible additions and fixes get a new manifest hash. Require
an exact interface number and pin a specific SDK even within one interface.
A newer library fix reaches an installed static executable only after a
rebuild. See [the interface policy](SDK_INTERFACE.md).

| Surface | What an application can use |
| --- | --- |
| C | The static musl headers, startup objects and archives under `sysroot/usr`. The kernel implements a subset of Linux system calls. A declaration alone does not guarantee a feature works. |
| AppKit | [AppKit 1 reference](APPKIT.md), `<gui/appkit.h>` and the optional `<gui/appkit.hpp>` owner. The stable C layer handles the event loop, widgets and services. |
| Desktop | `<gui/gui.h>` for windows, drawing, text and widgets, `<gui/find.h>` for searching and `<gui/theme.h>` for colours and sizes. The rule enables `OK_GUI_NATIVE` and `OK_GUI_SERVER_FRAME`. |
| Sound | `<audio/audio.h>` from libokgui.a. Use a launcher for automatic linking. See the [sound example](../examples/app-sdk/sound.c). |
| Event queue | Header-only `<eq/eq.h>` over `<ok/uapi/event_queue.h>`. In strict C11 define _POSIX_C_SOURCE=200809L before including headers. See the [worker](../examples/app-sdk/worker.c). |
| Images | `<image/image.h>` for the desktop decoder in `libokgui.a`. Keep input bytes until `image_free`. Use `<image/png_encode.h>` and `png_encode` in `libimage.a`. The caller frees the returned buffer. The stride counts pixels. |
| Window protocol | `<ok/uapi/window.h>` for the program role and `<ok/uapi/input.h>` for key and button codes. Prefer the toolkit. Direct record access is provisional and bound to the recorded window version. |
| Packages | OAP 1 store layout, the host `pkg` subcommands and private producer records. The guest accepts signed repository indexes using keys it already trusts. |

AppKit loads fonts automatically. With low-level okgui, open UI fonts with `gui_open_ui_fonts(NULL, OK_THEME_FONT_UI)`. At runtime
`GUI_FONT_DIR` is `/usr/share/fonts/okgui`. The UI uses
`NotoSans-Regular-subset.ttf` then `NotoSansMonoCJKsc-subset.otf` as fallback.
The monospaced set uses the second file alone. Both subsets ship in the SDK
under `sysroot/usr/share/fonts/okgui` for host-side inspection and on the
native desktop image. Use theme tokens and measure text. Glyph coverage,
pixel metrics, theme values and public struct layouts can change across
builds. Do not persist toolkit structs or mix headers and archives across pins.

The window service gives an ordinary program access to its own desktop.
Clients handling keys directly can distinguish `OK_WINDOW_KEY_FORWARD`
and `OK_WINDOW_KEY_CONSUME` and report `OK_WINDOW_KEY_DISPATCHED`.
Launch from a logged-in graphical session so the process inherits
`OK_DESKTOP`. The session manager, shell and input method have separate
privileges. Their protocols, seat leases, compositor scene access, the
Wayland bridge, kernel modules, okcrt, toolkit internals, FreeType and
HarfBuzz APIs are private. The package parser sources are host build inputs.
They do not extend the target's public headers.

## Hosted C++

Check `manifest.json` for a non-null `cxx` object. A C-only export reports
`This SDK has no hosted C++ runtime.` from `ok-c++`. The minimal window
template still builds through `oksdk` on a C-only export. On a hosted
export remove `minimal_cxx` from that template to use the standard library.

With the five OK_APP variables set as above and `$OK_APP_SDK/bin` on PATH,
copy the example into a new directory. The project includes a guest test.

```sh
cp -R "$OK_APP_SDK/examples/sdk-cxx" demo-cxx
cd demo-cxx
oksdk package
ok-c++ -O2 -pthread -c main.cpp -o main.o
ok-c++ -static -s main.o -o hello
sdk check hello
oksdk test --kernel "$KERNEL" --rootfs "$DISK"
```

The test expects `Hosted C++ passed` and a zero exit status. It checks
static initialization, exception handling, RTTI, two threads, destruction
of thread-local objects, 64-bit atomics, iostreams, `std::filesystem` and
`std::locale("C")`. Use the generic C locale. Other locales and
`<stacktrace>` are outside the supported profile.

`ok-c++` defaults to C++20 and a static executable. It accepts a source
and link options together, or objects and archives. Use it for the final
link even when some inputs came from `ok-cc`. The wrapper puts the hosted
and target-specific C++ headers before musl, supplies the compiler's
builtin headers and maps `-pthread` to `_REENTRANT`. Musl supplies the
thread functions. The startup objects surround the program and libraries
to run constructors and register exception frames. The same driver serves
`sdk build` and `oksdk` for `.cc`, `.cpp`, `.cxx`, `.C`, `.cp`, `.c++` and
`.CPP` sources. Use `sdk configure --out local` and set
`OK_APP_DRIVER="$PWD/local/driver.json"` for a long build.

For a development image containing the matching shared musl install,
`ok-c++ -dynamic -s main.o -o hello-dyn` selects a non-PIE ET_EXEC
with the interpreter named in `cxx.loader`. The link copy of `libc.so`
is under `sysroot/usr/lib/cxx`. The image supplies the loader and runtime.
The current GCC 14.2 recipe builds static libstdc++ and libsupc++ on
all ten profiles. A dynamic binary still carries C++ and the unwinder
statically when `cxx.shared` is empty. A profile with both
`libstdc++.so.6` and `libgcc_s.so.1` records them there for dynamic links.
PIE and building shared objects are unsupported. Keep store packages,
`sdk check` and `oksdk` builds static.

### Toolchain details

- The `cxx` record pins g++, names the GCC header version, configure host,
  supplemental archives in link order and any Linux Binutils overrides.
  When `cxx.binutils` is nonempty, set `OK_APP_CXX_BINUTILS` to the
  toolchain's compiler adapter directory. It must select the recorded ld
  on rv32, rv64 and loongarch64, and ld and as on mips and mips64.
  The driver checks the hashes. No shared-musl or GCC build path is needed.
- MIPS uses abicalls and a separately built unwinder. Put `llvm-strip-18`
  or `llvm-strip` on PATH for MIPS and MIPS64 export and packaging.
  The bare-metal strip can damage Linux MIPS symbol tables and program
  headers. For a standalone binary use `ok-c++ -s` to strip at link time.
  PowerPC uses g++
  with secure PLT, a startup shim and its own unwinder. Its C frontend
  remains Clang. ARM static executables map the program headers so musl
  can find thread-local storage.
- i386-elf uses `unsigned long` for `size_t` and `long` for `ptrdiff_t`.
  Musl uses `unsigned int` and `int`. The widths agree but C++ overloads
  and mangled names differ, including `operator new`. The hosted builder
  and SDK put the same C++-only `bits/alltypes.h` ahead of musl, so the
  global and standard-library typedefs agree with the compiler. Rebuild
  all C++ objects with that SDK. Do not mix i686-linux-musl C++ objects
  with this ABI. The C headers remain unchanged.
- Both base and hosted SDKs supply `<eq/eq.h>` for the event queue
  and the kernel error numbers it translates. Ports can use it without
  a Kernel SDK.
  The public C interface stays at version 1. Pin the whole export for
  C++ builds because the C++ ABI can change.

## Check and sign a repository

Use the SDK for the **destination** release. Its `manifest.json` field
`target_release` matches `VERSION_ID` in the image's `/etc/os-release`.
Set `OK_APP_TARGET_RELEASE` to the version you intend to deploy or pass
`--target-release` to an oksdk project command. A mismatch stops the
build. `sdk verify` prints the release alongside the application interface.

To check a package made by another SDK, set the destination SDK variables
as above. Supply the producer's original trusted private record.

```sh
oksdk check-package "$PACKAGE" --record "$PRODUCER_RECORD"
```

The host checks the package hash, producer paths, guest format and target
identity. Older exports for the same release and application contract can
have different hashes. See [the compatibility rule](SDK_INTERFACE.md).
`oksdk repo build` and both SDK signing commands also check the records.
Keep the catalogue private. Store packages and signed indexes retain their
existing byte format. The guest enforces its architecture and signer policy
and has no access to the private SDK records.

The guest verifies the signature on `INDEX`, which binds each package's name,
size and SHA-256. There is no separate per-package signature. To try signing
locally with a new disposable key, run the following in the example project.
Use a new repository directory for each signed snapshot.
The SDK serializes publication with index creation. Before indexing, a
rebuild can replace its own package and producer record. A different name,
version, architecture or layout at the same filename fails. Once `INDEX`
or `INDEX.sig` exists, use a fresh output directory for `sdk build`.

```sh
oksdk keygen build/test-keys
oksdk repo build --out build --serial 1
oksdk sign --out build --key build/test-keys/signing.key
oksdk repo check --out build --pub build/test-keys/signing.pub
```

The private catalogue maps each complete package filename to its producer
record. It holds absolute build roots for the path leak check. Keep the
catalogue, records and secret key outside the published directory. Use the
real producer's record, even when signing on a different host. A new local
key does not grant installation rights on a production image.

### Install Welcome

For automatic installation on a QEMU disk, use the [signed project
walkthrough](SDK_TUTORIAL.md#install-and-run-on-a-disk-in-qemu).
The following manual steps are for the xmake output above.

Use a disposable matching debug image with an empty package state.
The guest reads a public key as hex and a newline. On the host, compare
the ID in the verified signature with the ID printed by keygen and
prepare a separate test key directory.

```sh
mkdir build/guest-keys
id=$(cut -d' ' -f2 build/repo/INDEX.sig)
cut -d' ' -f2 build/test-keys/signing.pub > "build/guest-keys/$id.pub"
```

Transfer `build/guest-keys` through a trusted channel to the guest at
`/root/guest-keys` and `build/repo` to `/srv/welcome`. Keep the private key
on the host. In the guest's root console use that test key directory
for this installation.

```sh
pkg -K /root/guest-keys -r /srv/welcome install sdk-welcome
pkg verify sdk-welcome
```

On an image with an existing trust policy use the operator's admitted
signer and a fresh serial instead. From the logged-in desktop open the
launcher and choose **Welcome**. It runs `/usr/pkg/bin/sdk-welcome`.
Press Enter or click Done. To remove the test package run
`admin pkg remove sdk-welcome` from the session terminal.
See [store launchers](PACKAGES.md#store-launcher-entries) for the declaration limits.

To package extra data, stage your own directory with `bin/NAME` mode 0755,
data files and applicable licence notices. Run `sdk check` on every program,
then use `sdk pkg pack --name NAME --version 1.0 --layout store --arch
"$OK_APP_ARCH" --root STAGE --export bin/NAME --out "REPO/NAME-1.0$(sdk pkg extension)"
--record RECORD --build-root BUILD`. Repeat `--build-root` for all source
and build directories. See [PACKAGES](PACKAGES.md) for size limits,
catalogues, key admission and installation. Welcome also includes its launcher declaration. Review the component licences and source distribution
requirements before redistribution.

## Refuse the wrong SDK

For an unpacked directory with an independently supplied manifest pin, run a
**trusted copy** of `tools/app_sdk.py` first. This file uses the Python
standard library alone for admission. Keep it outside the directory being
checked. After admission, keep the SDK read-only while building.

```sh
python3 -IB /trusted/app_sdk.py --sdk "$OK_APP_SDK" --sha256 "$OK_APP_SHA256" \
    --arch "$OK_APP_ARCH" --mode "$OK_APP_MODE" --interface 1 verify
```

The same check is available as `app_sdk.admit(directory, sha256, arch, mode,
interface, kernel_sha256=None, target_release=None)` with a `pathlib.Path` directory. It returns
the manifest or raises an error. Set `OK_APP_KERNEL_SHA256` or supply
`--kernel-sha256` to require the exact Kernel SDK used for a particular image.
No Kernel SDK files are needed on the application build machine.

- `manifest.json` uses canonical sorted JSON. Its SHA-256 is the external
  pin. The `files` map holds the SHA-256 of every other regular file by
  relative path. Added, missing, altered, symlinked and special entries fail
  admission. Never put local build output or Python bytecode inside the SDK.
- The manifest records schema, application interface, target, mode, backend,
  package format, kernel version, module ABI, window version and Kernel SDK
  manifest hash. Components record versions, licences and upstream source
  pins where applicable. Admission checks the source SHA-256 format and
  matches libgcc and libstdc++ versions to the toolchain and C++ records,
  respectively. Licence files are under `sysroot/usr/share/licenses`.
  The `gcc` directory contains the GPL and Runtime Library Exception for
  libgcc. Hosted exports include the GCC source archive's exact
  `COPYING3` and `COPYING.RUNTIME` under `libstdcxx` for redistribution.
  The GCC source pin identifies the
  corresponding upstream release. The selected archive's bytes have their
  own hash in `files`.
  The FreeType directory must contain both `LICENSE.TXT` and `FTL.TXT`.
- The driver and toolchain records contain ABI flags, target triple, link
  layout, compiler version and tool hashes. Admission requires the target's
  exact flags, including int-sized enums on arm32. Building binds local executable
  and builtin-header paths and checks the tools. Use a trusted installation
  of the complete toolchain. The hashes cover the named tools, not every
  compiler subprocess or builtin header.
- `sdk check` reads the actual ELF. It checks class, byte order, machine,
  Linux OSABI 3 and ABI version (1 on both MIPS profiles, 0 elsewhere),
  static ET_EXEC, load bounds and permissions, executable entry and stripped
  sections. It rejects dynamic segments, interpreters, symbol tables and
  debug sections. It requires section names for inspection. It cannot
  establish syscall support or prove that a process ran.

## Export an SDK from the distribution

Only the OS maintainer needs this step. Start from a validated
Kernel SDK, a matching static
musl build and the output of
`xmake desktop-build --backend=native` for the same architecture, mode and
compiler. Retain the desktop's `lib`, `stage` and `manifest.json`. Take
`DESKTOP_SHA256` from that build. From the OS checkout run

```sh
xmake app-sdk --arch=x86_64 --mode=debug --toolchain="$TOOLCHAIN" \
    --kernel-sdk="$KERNEL_SDK" --musl-build="$MUSL" \
    --desktop-build="$DESKTOP" --desktop-manifest-sha256="$DESKTOP_SHA256" \
    --out=build/app-sdk/x86_64/debug
```

`python3 -B tools/export_app_sdk.py` accepts the same options. The output
must be new. The producer validates the Kernel SDK against GCC, checks the
desktop pin and its exact musl and kernel identities, rechecks source inputs,
staged files and the selected archives, then assembles and admits the SDK
before publishing the directory. Record the printed manifest SHA-256.

- ppc requires `--ppc-clang=FILE`. mips64 requires `--softfp-build=DIR`
  and `--softfp-manifest-sha256=HEX` for the desktop's binary128 supplement.
  The SDK includes the selected libgcc and MIPS64 popcount helpers, plus
  atomic helpers including 64-bit fetch-XOR on mips, ppc and rv32.

### Produce a hosted export

Build shared musl for the same profile and compiler with
`xmake musl-shared-build`. Supply the profile's linker and runtime
supplements as for the shared musl tests. Use the pinned GCC source
archive named in `ports/libstdcxx/port.json`. For example, after obtaining
the shared manifest pin from the trusted build, run

```sh
xmake libstdcxx-build --arch=x86_64 --mode=debug --toolchain="$TOOLCHAIN" \
    --archive="$ARCHIVES/gcc-14.2.0.tar.xz" --jobs=3 --out="$CXX_BUILD" \
    --shared-build="$SHARED" --shared-manifest-sha256="$SHARED_SHA256"
CXX_SHA256=$(sha256sum "$CXX_BUILD/manifest.json" | cut -d' ' -f1)
xmake app-sdk --arch=x86_64 --mode=debug --toolchain="$TOOLCHAIN" \
    --kernel-sdk="$KERNEL_SDK" --musl-build="$MUSL" \
    --desktop-build="$DESKTOP" --desktop-manifest-sha256="$DESKTOP_SHA256" \
    --shared-build="$SHARED" --shared-manifest-sha256="$SHARED_SHA256" \
    --libstdcxx-build="$CXX_BUILD" --libstdcxx-manifest-sha256="$CXX_SHA256" \
    --out=build/app-sdk-cxx/x86_64/debug
```

Keep the GCC notices in `work/source/gcc-14.2.0` until export. Pass all
four shared and libstdc++ options together. Omitting all four gives a
C-only SDK. Reuse these builds for repeat exports. In an x86_64 debug
comparison, hosted support added about 19.8 MiB of file contents, including
6.5 MiB for both stripped C++ archives (about 47 MiB before stripping).
The C archives, headers and original seven example package payloads matched the
C-only build. Private producer records carry the new manifest hash.

The hosted C++ build maps its own build, source, toolchain and shared musl
paths. The exporter strips debug and file symbols from private copies of
libgcc, the hosted C++ archives and their support libraries before hashing.
It checks the payload and manifest for producer paths before publication.
For identical input bytes and tools, repeat the export to a second directory
and compare manifest hashes. Paths and dates from the build logs stay out of
the manifest. The private records and configured driver contain local paths
by design. Compare the packages themselves across builds. CI creates a
sorted tar with fixed ownership, modes and time, unpacks it outside the OS
checkout and builds the bundled examples there for x86_64 and arm32 debug.
Run `python3 -B tests/tools/test_app_sdk.py` with `OK_TEST_KERNEL_SDK` set
to an x86_64 debug SDK for the full hosted model.

For guest qualification, use a matching image and a repository signed with
a trusted test key. Install the example packages. Run `sdk-hello` and check the
greeting and zero exit status. In a terminal on the native desktop, start
`sdk-button`, check the text and colours, click twice, activate it with the
keyboard, then close the window. Exercise the AppKit examples above, verify the installed packages and remove them. Repeat on the target matrix before claiming coverage.
