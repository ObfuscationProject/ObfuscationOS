# A bilingual window from an empty directory

Use a Linux host with Python 3.10+, a host C compiler and the matching
SysToolchain including its C++ frontend. Start in an empty directory.
Have the authenticated application SDK unpacked elsewhere. Set
`OK_APP_SDK` and `OK_APP_TOOLCHAIN` to their absolute directories,
`OK_APP_SHA256` to the publisher's manifest pin, and `OK_APP_ARCH` and
`OK_APP_MODE` to the matching profile, for example x86_64 and debug.
PowerPC also needs `OK_APP_PPC_CLANG`. Run these blocks in one shell.

Make a greeting in C. AppKit's `appkit_show` opens a native window, draws
the text, handles close and releases the fonts. The two arguments to
`gui_text` are the English and Chinese translations. Change both in
`window.c`. The menu uses the corresponding `NAME_EN` and `NAME_ZH`
in `assets/share/applications/sdk-greeting.desktop`. Its `APP_ID` matches
the identifier passed to AppKit. Choose a command name that is free on
the target image. The maintenance image already provides `/bin/hello`.

```sh
set -eu
export PATH="$OK_APP_SDK/bin:$PATH"
oksdk new sdk-greeting --template window
cd sdk-greeting
oksdk lint
oksdk build
oksdk package
cd ..
```

Here is the same program in C++20. Open `welcome/window.cpp` to see how
the two strings travel together as a Label. Both templates work with
the base C SDK. They start as private examples. Before distributing your
own program, choose its licence, replace LICENSE and set the matching
identifier in app.json. Review the source and notice requirements of
the linked libraries too.

```sh
oksdk new welcome --template window-cpp
cd welcome
oksdk lint
oksdk package
cd ..
```

Create a disposable key outside the publication directories. Sign and
verify each repository. The signature covers the index with the exact
length and hash of the package. Keep the key private.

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

Each signed snapshot is ready in the project's
`build/$OK_APP_ARCH/$OK_APP_MODE/repo/`. Publish only that directory.
A guest needs to trust your public key first. Keep the tagged
`signing.pub` on the host. The [guest key file](PACKAGES.md) contains
only the 64 lowercase hex digits and a newline. The disposable key grants
no rights on product images. Use a new output directory and a higher
serial for the next snapshot. See the application guide for QEMU and
debugging instructions.
