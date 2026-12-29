# Build a store package

Copy this directory including `.github/workflows/build.yml` into your project.
Put `app.json` and `recipe.py` next to `build.sh`. For a working example copy
both files from `examples/sdk-store/nano` in the application SDK. Keep local
patches, notices and configuration here too. For ordinary sources use the
files created by `oksdk new` instead. Exclude `archives/` and `build/` from
version control.

Use a trusted Linux x86_64 build host with Python 3.10+, cc, gcc, GNU make,
standard shell utilities and the matching SysToolchain. Verify the publisher's
archive checksums before unpacking or executing any SDK. Keep exports read-only.
Supply the upstream files listed in app.json in `archives/` or set `ARCHIVES`
to an absolute offline directory. The recipe runs as trusted host code.

For one x86_64 release build use absolute paths and independently recorded pins.

```sh
export OK_APP_SDK=/opt/sdk/x86_64/app-sdk OK_APP_MODE=release
export OK_APP_TOOLCHAIN=/opt/tc/x86_64-elf
export OK_APP_SHA256="$PUBLISHED_MANIFEST_PIN" OK_APP_TARGET_RELEASE="$SYSTEM_VERSION"
./build.sh
```

For the full matrix set `OK_APP_SDK` to the authenticated x86_64 export
for the CLI and `OK_APP_PROFILES` to an absolute JSON file. Each key maps
to a row like the following, with paths relative to the file.

```json
{"x86_64":{"sdk":"sdk/x86_64/app-sdk","sha256":"MANIFEST_PIN","mode":"release","toolchain":"tc/x86_64-elf"}}
```

Add i386, aarch64, arm32, rv64, rv32, loongarch64, mips, mips64 and ppc.
The ppc row also needs `ppc_clang` pointing at the pinned Clang frontend.
Run `./build.sh all` for ten serial builds or `./build.sh arm32` for one.
Missing rows fail the full build. All rows target the same system version.

The manual workflow checks out this project only. Configure an isolated
`obfuscation-sdk` runner with the SDK, profiles, target release and archive
environment above. The build runs offline. Only run trusted revisions.
Collect packages from `build/ARCH/MODE/repo/` and keep `records/` private
for the separate release check and signing process. No signing key belongs
on the build runner.
