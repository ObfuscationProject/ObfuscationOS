# Additional store packages

These optional programs use pinned upstream sources. They do not change
the image, kernel SDK, Python interpreter or package manager. All ten profiles
use the static musl 1.2.5 build from [ports](../ports/README.md).
Descriptors stay planned with no qualified profiles until guest runs.

| Package | Fetch these ports | Contents |
| --- | --- | --- |
| sqlite | sqlite | SQLite 3.50.4, `sqlite3`, `lib/libsqlite3.a`, public headers |
| lua | lua | Lua 5.4.9, `lua`, `luac`, `lib/liblua.a`, public headers |
| nano | nano, ncurses | GNU nano 8.6 with ncursesw 6.5 and three terminfo entries |
| neovim | `tools/ports.py order neovim` | Neovim 0.13.0, `nvim`, Lua 5.1, eight static parsers and a compact runtime |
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
python3 -B tools/build_store.py --name sqlite --arch x86_64 --mode release \
    --archives ARCHIVES --musl-build MUSL --toolchain TOOLCHAIN --out OUT
```

Repeat for each package with a fresh output directory. Supply the matching
`--ppc-clang` on ppc and `--softfp-build` and `--softfp-manifest-sha256` on
mips64. The tool builds serially, records commands and inputs in
`manifest.json`, checks stripped static Linux executables and writes
`packages/NAME-VERSION.okpkg`. See [PACKAGES](PACKAGES.md) for signing.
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

## SQLite

Install with `admin pkg install sqlite`. Run `sqlite3 data.db` or
`sqlite3 :memory: 'select 6*7;'`. The shell links the packaged library.
Loadable extensions are disabled. The guest checks commit, rollback,
persistence and integrity. This does not add the Python sqlite3 module.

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
Install with `admin pkg install nano`, then run `nano notes.txt`.
The guest types text on a vt100 console, saves on exit and reads it back
after reboot. Also check resizing and editing in a terminal session.

Keep the exact nano, ncurses and musl sources and build instructions with
the distribution for GPL source fulfilment. The binary package includes
nano's COPYING and AUTHORS, ncurses COPYING and the musl notice.

## Neovim

Install with `admin pkg install neovim`. Run `nvim notes.txt` or
`nvim --headless -l script.lua`. No separate Lua package is needed.
This package exports only `nvim` and is independent of the image editor.

```sh
for name in $(python3 -B tools/ports.py order neovim); do
    python3 -B tools/ports.py fetch --name "$name" --dir ARCHIVES
done
python3 -B tools/build_store.py --name neovim --arch x86_64 --mode release \
    --archives ARCHIVES --musl-build MUSL --toolchain TOOLCHAIN --out OUT
NEOVIM_ARCHIVES=ARCHIVES python3 -B tests/tools/test_build_store.py
```

The builder also accepts `neovim-0.13.0.tar.gz` at the archive root with
dependencies under `nvim/`. A flat file takes precedence and a bad hash is
fatal. Use the flat layout for release source assembly. Dependency pins
come from the release's `cmake.deps/deps.txt`. Host gcc builds Lua 5.1.5
and `nlua0.so` for the upstream generators. The explicit recipe uses no
system Lua, CMake, target execution or LuaJIT. All ten profiles link one
static musl program with Lua 5.1.5, luv, lua-compat-5.3, libuv 1.53.0,
utf8proc, Tree-sitter and the bundled grammars. Retain the source archives,
patches and build instructions for rebuilding and relinking, including xdiff.

The compiled runtime path is `/var/pkg/store/neovim/cur/files/share/nvim/runtime`.
The x86_64 release build measured 11,843,574 bytes (11.29 MiB), with
11,817,594 payload bytes and 254 entries. Check each target against the
32 MiB payload and 256-entry limits. Most Lua modules are
preloaded as source so word size and byte order can differ from the host.
The runtime includes health checks, filetype detection, selected plugins,
syntax, indentation and help with a local tag index. See `FILETYPES`,
`RUNTIME_FILES` and `HELP` in `tools/build_neovim.py` for the exact subset.
Some help links and uncommon filetypes lack local files. Neovim uses built-in
terminal descriptions without unibilium and slow startup mode for the vt100 console.
The upstream static registry serves C, diff, Lua, Markdown, Markdown inline,
query, Vim and Vimdoc. Small `parser/*.static` files let the runtime discover
them and their queries. Additional native plugins and parsers cannot be
loaded dynamically.

With `NEOVIM_ARCHIVES` set, the hosted test builds a native editor and
exercises both headless and interactive operation on a host PTY. For each
target, run the guest command above with `OUT/packages/neovim-0.13.0.okpkg`.
`tests/store/neovim.lua` checks the active runtime, parses with every grammar,
exchanges data with a shell via `jobstart`, runs `:terminal` with a real TTY
and prints `:checkhealth vim.health vim.treesitter`. The update probe is
disabled offline. Only missing curl and unsupported terminal graphics are
accepted as errors. The guest then waits for the embedded server to answer
the TUI, types a file, saves, quits and checks the bytes again after reboot.

### Linux personality requirements

This is a source review of the Linux syscall profiles, descriptor, wait and
TTY implementations against the pinned libuv and Neovim. Guest runs still
need to establish that these operations work together under load.

| Path | Kernel interface and consequence |
| --- | --- |
| Event loop | `epoll_create1`, `epoll_ctl` ADD/MOD/DEL and `epoll_pwait` support the level-triggered path. The kernel has 16 epoll instances, one watch per process FD per instance and 32 eventfd counters. Regular files and directories give EPERM. Async wakeups need `eventfd2` with nonblocking, close-on-exec and eight-byte counter reads and writes. Failure here can prevent loop startup or strand callbacks. |
| Signals | libuv uses `sigaction`, signal masks, a process lock pipe and a nonblocking self-pipe per loop. It reinitializes state after fork and reaps SIGCHLD with `waitpid(WNOHANG)` via wait4. The kernel also provides signalfd, which this path does not need. Pipe or descriptor exhaustion can break signal delivery and child completion. |
| TUI and jobs | `ui_client_start_server` launches the same executable with `--embed`. Neovim's `event/libuv_proc.c` creates separate streams with `uv_pipe` and passes inherited FDs. The kernel routes `pipe2(O_CLOEXEC)`, FIONBIO for the parent end, fcntl flags and duplication, dup2/dup3, poll, reads, writes and close. Both ends need correct EOF/HUP and backpressure. libuv's generic created streams can also use a Unix stream socketpair. An RPC listening socket alone does not test the TUI. |
| Spawn | Static musl cannot resolve the optional spawn extensions using dlsym. The kernel implements vfork and `CLONE_VM\|CLONE_VFORK` as copy-on-write fork. libuv's shared-write probe therefore selects fork. Child setup needs descriptor remapping, signal reset, setsid for detachment, execve and a close-on-exec status pipe. A leaked write end can hang startup. |
| PTY | `forkpty` opens `/dev/ptmx`, unlocks and queries it with TIOCSPTLCK and TIOCGPTN, opens `/dev/pts/N`, sets termios and window size, then uses setsid, TIOCSCTTY and dup2. The kernel has a bounded PTY pool. Check master readiness, resize, hangup and child exit as well as initial output. |
| File watches | inotify_init1, inotify_add_watch and inotify_rm_watch are absent (ENOSYS). The automatic file watcher plugin is omitted. Use `:checktime` for external changes. Plugins requesting native watches can fail. |
| I/O submission | io_uring_setup, io_uring_enter and io_uring_register are absent (ENOSYS). Failed setup falls back to direct epoll_ctl and synchronous or worker-thread filesystem calls. Filesystem SQPOLL is optional. |
| Metadata | All profiles route the 256-byte statx ABI, including AT_EMPTY_PATH and AT_SYMLINK_NOFOLLOW. libuv can fall back to stat, lstat or fstat on ENOSYS, EINVAL, EPERM or EOPNOTSUPP. Check file modes, sizes and timestamps when editing. |
| Procfs | The Linux-style `/proc/self/exe` and `/proc/self/fd/N` links are missing. Neovim can resolve argv[0] through PATH for re-exec. musl ttyname_r can fail, so libuv uses the inherited TTY descriptor with blocking writes. Keep `/usr/pkg/bin` in PATH. |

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
