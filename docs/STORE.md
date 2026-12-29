# Additional store packages

These optional programs compile from unmodified upstream sources. A signed
product seed can offer them offline without preinstalling them. All ten profiles
use the static musl 1.2.5 build from [ports](../ports/README.md).
Descriptors stay planned with no qualified profiles until guest runs.

| Package | Fetch these ports | Contents |
| --- | --- | --- |
| sqlite | sqlite | SQLite 3.50.4, `sqlite3`, `lib/libsqlite3.a`, public headers |
| lua | lua | Lua 5.4.9, `lua`, `luac`, `lib/liblua.a`, public headers |
| nano | nano, ncurses | GNU nano 8.6 with ncursesw 6.5 and three terminfo entries |
| mbedtls | mbedtls, cacert | Mbed TLS 3.6.8, Mozilla roots dated 2026-12-03 and `https-fetch` |

## Build and verify

The descriptor notes link to published hashes. Verify each URL, release and
SHA-256 against upstream before qualification. Fetch rechecks the bytes.
Use a checkout with the new descriptors tracked, as required by the ports
inventory check, or an exported source tree.

```sh
for name in sqlite lua nano ncurses mbedtls cacert; do
    python3 -B tools/ports.py fetch --name "$name" --dir ARCHIVES
done
python3 -B tools/build_store.py --name all --arch x86_64 --mode release \
    --archives ARCHIVES --musl-build MUSL --toolchain TOOLCHAIN --out OUT \
    --track "$TRACK" --minimum-abi "$MIN_ABI"
```

Use a fresh output directory and the admitted musl build for this profile.
Supply the matching `--ppc-clang` on ppc and both `--softfp-build` and
`--softfp-manifest-sha256` on mips64. The tool builds serially, checks stripped static Linux executables
and tests the combined repository with the guest format parser. It stops
on the first error. Check `OUT/report.json` for the overall status, package
paths, sizes and hashes. Each `OUT/NAME/manifest.json` records commands,
inputs and the private `package.producer` record.

Use `OUT/packages` as the repository and `OUT/catalogue.json` as the private
catalogue for [indexing and signing](PACKAGES.md#product-seed). The builder
does not hold a signing key. Omit both track and ABI options to build
without a catalogue. For a single package, use e.g. `--name sqlite` without
those options. Its manifest and `packages/` are directly under `OUT`.
Keep the manifests and catalogue private because they contain build paths.
Keep the pinned archives for [release packaging](RELEASES.md).

The active package root is `/var/pkg/store/NAME/cur/files`. Only commands are
exported. See `share/licenses` there for upstream notices, including musl.

Run `python3 -B tests/tools/test_build_store.py` on the host. For each
package and architecture, use a fresh journalled rootfs-ext4 built with
the matching disposable packages build and its test signing key.

```sh
python3 -B scripts/test_store_package.py --arch x86_64 --qemu QEMU --kernel KERNEL \
    --rootfs ROOTFS --packages-build PACKAGES --package OUT/packages/sqlite-3.50.4.okpkg \
    --out EVIDENCE
```

The guest installs from a signed repository, exercises the program before
and after a synced power cut, verifies the package, removes it and checks
the disk and exports. Keep results outside the OS tree.

The `store-packages` CI job builds the set on all ten profiles and runs
this guest check for each package on x86_64 and arm32.

## Add a package

Pin the port and all its dependencies under `ports/`. Add its builder and
one `RECIPES` entry in `tools/build_store.py`. The builder receives its
source tree and the dependency trees by name, except for musl. Return a map
from installed paths to files. The recipe maps paths under `share/licenses`
to paths within the corresponding port archive or to local `Path` objects.
List any additional OS inputs in the recipe. The build, signing, seed
admission, CI fetch and release notice checks use this table and the port
dependency graph. Add a guest exercise to `scripts/test_store_package.py`
and test the new builder with small archives in `tests/tools/test_build_store.py`.

## SQLite

Install with `admin pkg install sqlite`. Run `sqlite3 data.db` or
`sqlite3 :memory: 'select 6*7;'`. The shell links the packaged library.
Loadable extensions are disabled. The guest checks commit, rollback,
persistence and integrity. This does not add the Python sqlite3 module.
Only the installed `sqlite3.h` changes the sample URI path to
`/var/db/data.db` so the examples pass the release home-directory check.

## Lua

Install with `admin pkg install lua`. Try `lua -e 'print(6*7)'`.
POSIX functions and Lua source modules are available. Dynamic C modules and
readline are disabled. The guest writes a script, compiles it with `luac`
and runs the bytecode after reboot on the same profile.

## GNU nano

Fetch both ports and build with `--name nano`. Host gcc and make build
`tic` from the same ncurses archive. It compiles the vt100 (login default),
xterm and xterm-256color entries. The target library searches the active
package's `share/terminfo`. No system terminfo installation is needed.
Use the release makefiles and nano's portable terminal handling. The
editor does not probe Linux virtual consoles.
Install with `admin pkg install nano`, then run `nano notes.txt`.
The guest types text on a vt100 console, saves on exit and reads it back
after reboot. Also check resizing and editing in a terminal session.

Keep the exact nano, ncurses and musl sources and build instructions with
the distribution for GPL source fulfilment. The binary package includes
nano's COPYING and AUTHORS, ncurses COPYING and the musl notice.

## Mbed TLS and HTTPS

Fetch `mbedtls` and `cacert`, then build with `--name mbedtls`. Use the
[official release archive](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8)
with generated files and third-party sources. The [curl CA
extract](https://curl.se/docs/caextract.html) is an unmodified MPL-2.0 PEM
file. Its trust policy lacks some of Firefox's extra constraints. Review
the dated bundle and upstream security updates before shipping. A change of
roots requires a new pin and a new package version for upgrades.

```sh
admin pkg install mbedtls
https-fetch --check
https-fetch https://example.org/ page.html
```

The client uses the system resolver, sends the DNS name to Mbed TLS for
SNI and certificate verification and loads only the package's CA file.
It needs trusted `getrandom` and a correct realtime clock. It accepts a
DNS name, an optional port (default 443) and a path with optional query.
It requires HTTP 200, follows no redirects and limits the body to 33 MiB.
The output is replaced by rename after the complete body is written.
A close-delimited response requires an authenticated TLS close. The other
supported forms are Content-Length and chunked. Repository signatures,
hashes and replay checks remain necessary. The existing `pkg` and `fetch`
clients still use HTTP.

For a future static consumer, extract `include/headers.tar` into a private
include directory (some header names exceed OKPKG's component limit).
Use that include path and `-DMBEDTLS_USER_CONFIG_FILE='"store_config.h"'`.
Link the matching profile's `libmbedtls.a`, `libmbedx509.a` and
`libmbedcrypto.a` in that order. The last includes the guest entropy hook.
The build selects the Apache-2.0 licence for Mbed TLS.

The automated guest run parses the roots, seeds the generator, initializes
TLS and checks refusal of plain HTTP. The hosted transport model covers
response framing and failure paths. Neither tests a live peer. On a
networked guest with synchronized time, fetch a known file from a trusted
HTTPS server and compare its digest. Repeat with a wrong hostname, an
expired certificate and an untrusted issuer. Each must fail and preserve
the previous file. Also check a truncated response and a redirect.
