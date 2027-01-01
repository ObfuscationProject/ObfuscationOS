# A bilingual window from an empty directory

Use Linux, Python 3.10 or newer, GNU env with `-S`, a host C11 compiler
named `cc` and the matching SysToolchain including its C++ frontend.
There is no checkout step. Get the application SDK and its checksums
from the distributor. For the optional guest steps also get a matching
**maintenance** image bundle, QEMU for the target and e2fsprogs
(`debugfs` and `resize2fs` on PATH). A product login disk will not work.

## Set up once

Start in an empty writable directory beside an authenticated, unpacked
SDK. If you have a tar, [check its hash before unpacking](APP_SDK.md#from-an-empty-directory-to-a-launcher).
Use the publisher's **manifest.json** SHA-256 for OK_APP_SHA256.
Substitute your paths, pin and profile in this x86_64 debug example.

```bash
export OK_APP_SDK="$PWD/../app-sdk"
export OK_APP_SHA256='replace-with-64-hex-digit-manifest-pin'
export OK_APP_ARCH=x86_64 OK_APP_MODE=debug
export OK_APP_TOOLCHAIN=/path/to/x86_64-elf
export PATH="$OK_APP_SDK/bin:$PATH"
oksdk doctor --cxx
```

The toolchain directory contains `bin/x86_64-elf-gcc`. Check
`toolchain.triple` in manifest.json for other targets. PowerPC also needs
`OK_APP_PPC_CLANG`. If only guest tools are missing you can still build
and sign. Continue in this shell.

## Make and package a window

```sh
set -eu
export PATH="$OK_APP_SDK/bin:$PATH"
oksdk reference
oksdk new sdk-greeting --template window
cd sdk-greeting
oksdk lint
oksdk build
oksdk package
cd ..
```

Open `sdk-greeting/window.c`. Change both strings in `gui_text` to edit
the English and Chinese greetings. `appkit_show` opens a native window,
draws the text and frees the fonts on close. The menu labels are
`NAME_EN` and `NAME_ZH` in `assets/share/applications/sdk-greeting.desktop`.
Keep APP_ID identical to the ID in the source. Pick a command name free
on your image. For example, the maintenance image already has /bin/hello.
After editing, rerun `oksdk package` beside app.json before signing.

The same project in C++20 uses a Label in `welcome/window.cpp`.
Both templates work on the base SDK. The minimal C++ template uses
neither libstdc++ nor exceptions. See [hosted C++](APP_SDK.md#hosted-c)
for standard library support.

```sh
oksdk new welcome --template window-cpp
cd welcome
oksdk lint
oksdk package
cd ..
```

Try `oksdk new counter --template controls` for a button and callback.
The [examples](APP_SDK.md#from-an-empty-directory-to-a-launcher) also
include drawing, files, sound and a worker. `oksdk reference` prints
the path to the checked API manual inside your SDK.

## Sign for a local test

Create a disposable key outside the publication directories. The signature
covers the index with the length and hash of each package.

```sh
oksdk keygen keys
for app in sdk-greeting welcome; do
    cd "$app"
    oksdk repo build --serial 1
    oksdk sign --key ../keys/signing.key
    oksdk repo check --pub ../keys/signing.pub
    cd ..
done
```

Expect one verified package per project. Only
`build/$OK_APP_ARCH/$OK_APP_MODE/repo/` is for publication. Keep
signing.key, catalogue.json and records private. The disposable key
grants no rights on product images. Templates start with a private
placeholder. Before distribution replace LICENSE and the licence ID in
app.json and review the linked libraries. **The GUI library is GPL-3.0**
(GPL-3.0-only). The kernel interface headers under `include/ok/uapi`
are being moved to **MPL-2.0**. Check the notices for your exact release.

## Install and run on a disk in QEMU

Set IMAGE to the absolute path of a trusted development tar containing
disk.img, window-probe and kernel.bin.
Use the same release, architecture and mode. The following commands run
on the host. Each boots a fresh disk copy, installs the signed package
with guest pkg and discards the copy on exit. The runner converts
signing.pub into the guest's hex key file. No manual transfer is needed.

```bash
cd sdk-greeting
oksdk test --image "$IMAGE" --pub ../keys/signing.pub
oksdk run --image "$IMAGE" --pub ../keys/signing.pub --display none --arg=--window-test
oksdk run --image "$IMAGE" --pub ../keys/signing.pub
cd ..
```

The first command prints the greeting on serial. The second waits for a
presented frame, prints `Greeting frame presented` and exits. The third
leaves the window open until you close it. Use `cd welcome` for C++.
With separate files replace `--image "$IMAGE"` with
`--kernel "$KERNEL" --rootfs "$DISK" --probe "$PROBE"`.
For a quick edit and run, omit `--pub` to rebuild and sign a temporary
snapshot. For another saved snapshot, pass the same fresh `--out DIR`
to package, repo, sign and run and increase the serial.
See [running and debugging](APP_SDK.md#run-test-and-debug).
