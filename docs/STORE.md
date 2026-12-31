# Additional store packages

These optional programs use pinned upstream sources and static musl 1.2.5 on
all ten profiles, with the [TinyCC exceptions](#tinycc) below. A signed
product seed can offer them offline without preinstalling them.
[PACE](PACE.md) carries a native platform patch series and
uses the static libraries in the shared musl sysroot. The other recipes below
use the [static musl build](../ports/README.md).
Descriptors stay planned with no qualified profiles until guest runs.

The optional [GNU libc runtime](design/GLIBC.md) uses its own producer and
[guest gate](qualification/GLIBC.md). It exports no commands and is excluded
from the default images and the command-line store set below.

| Package | Fetch these ports | Contents |
| --- | --- | --- |
| sqlite | sqlite | SQLite 3.50.4, `sqlite3`, `lib/libsqlite3.a`, public headers |
| lua | lua | Lua 5.4.9, `lua`, `luac`, `lib/liblua.a`, public headers |
| nano | nano, ncurses | GNU nano 8.6 with ncursesw 6.5 and four terminfo entries |
| neovim | `tools/ports.py order neovim` | Neovim 0.13.0, `nvim`, Lua 5.1, eight static parsers and a compact runtime |
| mbedtls | mbedtls, cacert | Mbed TLS 3.6.8, Mozilla roots dated 2026-12-03 and `https-fetch` |
| git | git, curl, mbedtls, cacert, zlib | Git 2.50.1, pack helpers and HTTP(S) transport |
| curl | curl, mbedtls, cacert, zlib | curl 8.15.0 and Mozilla roots |
| tmux | tmux, libevent, ncurses | tmux 3.5a (package 3.5-1), libevent 2.1.12-stable |
| less | less, ncurses | less 679 |
| make | make | GNU Make 4.4.1 |
| tree | tree | tree 2.2.1 |
| htop | htop, ncurses | htop 3.4.1 and default process view |
| tcc | tcc, musl | TinyCC 0.9.27, musl headers, startup objects and static libraries. See [availability](#tinycc). |
| pace | pace, libstdcxx, openssl, zlib, cacert, tomlplusplus, doctest | PACE 1.3.11, paced, pace-get, static SDK and roots |

## Build and verify

For PACE follow [the offline C++ build](PACE.md#offline-build) with
`tools/build_pace.py`. Its package uses the same guest runner and producer
record. Keep the test fixtures beside the package for that run. The
following build commands cover the recipes in `tools/build_store.py`.

The command-line ports use pins from the offline `ports4/SHA256SUMS`.
Verify each URL, release and SHA-256 against upstream before qualification.
Fetch rechecks the bytes.
Use a checkout with the new descriptors tracked, as required by the ports
inventory check, or an exported source tree.

```sh
for name in $(python3 -B tools/ports.py order sqlite lua nano neovim mbedtls git curl tmux less make tree htop tcc); do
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
paths, sizes, hashes and any `not_offered` entries. Each `OUT/NAME/manifest.json` records commands,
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
These commands have no window or launcher entry. Each source dependency
is declared in `port.json`. The signed producer record covers its transitive
closure. Libraries are linked privately and data is installed alongside
each consumer so there is no installation order or shared runtime upgrade.
Retain the complete pinned sources, patches, local inputs and rebuild
instructions with the release, including what is needed to relink.

For a reproducibility check run the same command in two fresh directories
using the same inputs and compare each pair of package files with `cmp`.
The build fixes the release file timestamps used by Automake, maps compiler
paths and checks the final bytes against the producer roots. Compare the
packages separately from private manifests, logs and test keys.

Run `python3 -B tests/tools/test_build_store.py` on the host. For each
package and architecture, use a fresh journalled rootfs-ext4 built with
the matching disposable packages build and its test signing key.

```sh
suffix=$(python3 -IB tools/oap.py extension)
python3 -B scripts/test_store_package.py --arch x86_64 --qemu QEMU --kernel KERNEL \
    --rootfs ROOTFS --packages-build PACKAGES --package "OUT/packages/sqlite-3.50.4$suffix" \
    --out EVIDENCE
```

The guest installs from a signed repository, exercises the program before
and after a synced power cut, verifies the package, removes it and checks
the disk and exports. Keep results outside the OS tree.

The `store-packages` CI job runs `--name all` on all ten profiles.
It tests each resulting package in a guest on x86_64 and arm32.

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
xterm, xterm-256color and wlterm-256color entries. The last comes from
`apps/gui/terminal/wlterm.terminfo` and is also installed with system Vim. The target library searches the active
package's `share/terminfo`. No system terminfo installation is needed.
Use the release makefiles and nano's portable terminal handling. The
editor does not probe Linux virtual consoles.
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
target, run the guest command above with `"OUT/packages/neovim-0.13.0$suffix"`.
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
| Procfs | The kernel supplies `/proc/self/fd/N` descriptor links. It lacks `/proc/self/exe`. Neovim can resolve argv[0] through PATH for re-exec. libuv can use the inherited TTY descriptor with blocking writes. Keep `/usr/pkg/bin` in PATH. |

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
include directory (some header names exceed OAP's component limit).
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

## Git and curl

Install either package independently with `admin pkg install git` or
`admin pkg install curl`. Git omits Perl, Python, Tcl/Tk, gettext, Expat
and OpenSSL. It uses the bundled regex implementation for REG_STARTEND.
The private `libexec` directory contains the HTTP transport, its HTTPS
alias and links for upload-pack, receive-pack and upload-archive. The
package includes the description template and no sample hooks.

Both programs link libcurl with zlib and the portable Mbed TLS configuration
in `ports/curl/tls.h`. They use the upstream system entropy source and
`share/cacert.pem` under their own active package. Git uses the GPL-2.0
option for Mbed TLS and curl uses Apache-2.0. Keep the MPL-2.0 notice with
each unmodified PEM. Refresh both consumer packages when updating roots.

The guest creates a repository, stages a file, commits with a local identity,
checks the log and clones from the local directory using `--no-local` to
exercise upload-pack. It checks the clone again after reboot. For curl the
guest checks the TLS backend and fetches a known response from a one-shot
HTTP server on 127.0.0.1. On a networked guest also run `git ls-remote`
against a known HTTPS repository and repeat the certificate checks above
with curl. The local checks need neither DNS nor an external server.

## Terminal and build tools

Use `admin pkg install NAME` with `tmux`, `less`, `make`, `tree` or `htop`.
The three terminal applications include ncursesw and vt100, xterm,
xterm-256color, wlterm-256color, screen, screen-256color, tmux and
tmux-256color entries.
tmux links only the libevent core. GNU Make uses fork and the system shell
without Guile or loadable objects. htop uses Linux procfs and starts with
user threads hidden. Its small capability layout declaration supplies the
two data words per set that the version 3 capability query can write.
Sensors, libcap, delay accounting and hwloc are disabled.

Build the disposable packages fixture for the same profile. The guest
runner checks the recorded hash of `programs/store-peer` before staging it
under `/srv` for curl, less, make or htop. For each terminal check the peer
opens a PTY, runs the installed command, waits for actual output and checks
its exit status. It quits the pager and process viewer with `q`. The htop
check requires a row for the peer process. The Make recipe requires a
terminal on stdout. The runner also checks that tmux creates a detached
session, splits it into two panes and shuts down, and that tree lists a
nested file. It repeats the checks after reboot. Check attached tmux
input, resize and pane hangup interactively.

## TinyCC

The pinned TinyCC 0.9.27 has native Linux backends for **i386, x86_64,
arm32 and aarch64**. The compiler is not offered on **rv32, loongarch64,
mips, mips64 or ppc**. **rv64 is blocked** because the archive lacks
both the RISC-V code generator and ELF relocation backend. A pinned
RISC-V-capable release and native runtime objects are needed before
offering rv64. An explicit unsupported build fails. The aggregate build
lists the omission and builds the other packages on every profile.

Install with `admin pkg install tcc`. Compile a C file with
`tcc -o hello hello.c` and run `./hello`, or use `tcc -run hello.c`.
The compiler finds its own headers, libtcc1, the admitted target musl
headers, crt objects and static libraries relative to its library directory.
Arm32 selects the soft-float calling convention explicitly and also links
the matching libgcc archive from the musl compiler for EABI arithmetic.
Use `-B` with the relocated `lib` directory for a hosted check.

The patches under `ports/tcc/patches` select static Linux executables at
the profile load address and resolve static calls and data references.
For `-run` the compiler links into a private temporary directory, executes
the file with its arguments, waits and cleans up. This avoids writable
executable mappings and gives musl normal startup. The guest compiles
a stdio program both ways and reruns the linked file after reboot.
For the optional hosted checks, set `STORE_ARCHIVES` to the directory
containing the command-line archives and SHA256SUMS to check pins, patches
and the AArch64 runtime with GCC. Set `STORE_TCC` to an x86_64 release
package for the compile, ELF and execution test.

## Kernel interface review for the command-line ports

This is a source review against the Linux personality at module ABI 107.
It identifies missing interfaces and limited behaviour in these builds.
A successful cross-link does not establish guest behaviour. Check the
guest logs on each profile, including errors from optional probes.

| Consumer | Gaps and consequences |
| --- | --- |
| Git | `/proc/self/exe` is absent. The build fixes the helper and template paths in the package prefix. `sync_file_range` is unavailable and disabled. There is no native inotify monitor. Local repositories need working file locks, links, rename, fsync, file-backed mappings and exec pipes. Exercise pack transfer, object permissions and lock cleanup. |
| curl and Git HTTP | The socket ABI lacks the Linux `AF_NETLINK` route dump used by musl `getifaddrs` for interface selection. Do not rely on enumeration by interface name. `TCP_KEEPIDLE`, `TCP_KEEPINTVL`, `TCP_KEEPCNT` and TCP Fast Open are outside the exposed TCP options. Check ordinary connect, poll, SO_ERROR, TCP_NODELAY, SO_KEEPALIVE and read/write shutdown separately. HTTPS also needs entropy and correct realtime. The image supplies resolver configuration through netd. |
| tmux | `/proc/PGID/cwd` and the `/proc/SID/cwd` fallback are absent. Pane working directory discovery can fail. `/proc/PID/cmdline` and `/proc/PID/fd` exist. Confirm Unix socket credentials, SCM_RIGHTS, flock, libevent reinitialization after fork and PTY hangup. The PTY pool is bounded. |
| less | No missing ioctl identified on the configured termios path. The old terminal driver and line discipline alternatives are inactive. Test paging on a controlling terminal, input, resize and mode restoration. |
| GNU Make | No missing call identified for the serial recipe. The kernel handles FIFO creation through mknod/mknodat. Check the parallel jobserver and SIGCHLD separately. `/proc/loadavg` reports zero load averages, which limits load-based scheduling. |
| tree | No missing interface identified for ordinary directory traversal. Owner and group names depend on the image account databases. Check symlinks, nested directories and file types. |
| TinyCC | Writable executable memory for the upstream in-process runner is unavailable. The patched runner needs a writable temporary directory with executable files, fork, execve, wait4, unlink and rmdir. The linked program must run without the compiler process. |
| htop | `capget`, `ioprio_get` and `ioprio_set` are absent. Capability and I/O priority information or changes are unavailable. The basic view uses `/proc/stat` including btime, `meminfo`, `uptime`, `loadavg` and process records. Missing entries below limit optional fields and meters. |

The reviewed PTY paths use `/dev/tty`, `/dev/ptmx`, `/dev/pts/N`,
TIOCSPTLCK, TIOCGPTN, TIOCSCTTY, TIOCGSID, TIOCGPGRP, TIOCSPGRP,
TCGETS, TCSETS, TCSETSW, TCSETSF, TIOCGWINSZ, TIOCSWINSZ, FIONREAD and
FIONBIO. The kernel routes these requests. No missing mandatory ioctl
was identified. Verify the request numbers and behaviour in each guest.

The following htop file probes lack entries in the process and CPU providers.

* `/proc/PID/task/` including per-thread stat and io, `/proc/PID/ns/pid`
  including self, and `/proc/PID/{attr/current,autogroup,cgroup,cwd,environ,exe,fdinfo,io,maps,oom_score,smaps,smaps_rollup}`.
* `/proc/1/mounts`, `/proc/cpuinfo`, `/proc/diskstats`, `/proc/net/dev`,
  `/proc/pressure/{cpu,io,memory}`, `/proc/sys/fs/file-nr`,
  `/proc/sys/kernel/{pid_max,sched_autogroup_enabled}`, `/proc/tty/drivers`,
  `/proc/spl/kstat/zfs/arcstats`, `/proc/acpi/ac_adapter/AC/state` and
  `/proc/acpi/battery/*/{info,state}`.
* `/sys/block/zramN/{disksize,mm_stat}`, `/sys/class/power_supply/*/{type,online,uevent}`,
  `/sys/devices/system/cpu/cpuN/cpufreq/scaling_cur_freq`,
  `/sys/fs/selinux/enforce` and
  `/sys/kernel/mm/hugepages/*/{free_hugepages,nr_hugepages}`.

Files such as `/etc/os-release`, timezone data, per-user settings and shell
profiles are image policy. They are distinct from kernel-provided files.

## External Lua and nano recipes

See `docs/design/REPOSITORY_SPLIT.md` in the
distribution for the remaining builders and their dependencies.

The export includes independent projects under `examples/sdk-store/lua`
and `examples/sdk-store/nano`. Copy each project's app.json and recipe.py
to an empty directory outside the SDK. The JSON records the same versions,
archive names, licences and SHA-256 pins as the port descriptors. Supply
the named upstream archives in one directory. The SDK supplies musl and
its COPYRIGHT. Configure [oksdk](APP_SDK.md) and run these commands
from each project.

```sh
oksdk lint
oksdk package --archives "$ARCHIVES"
```

A recipe is trusted host Python. Its `build` function receives a builder
and the verified extracted trees by name. The SDK sets extracted file
timestamps to its fixed `SOURCE_DATE_EPOCH` and builds in UTC so that
`__TIMESTAMP__` is reproducible. Return a map of package paths
to built files and notices. The SDK handles permissions, ELF checks,
stripping, packing and producer records. Lua builds two commands and a
deterministic archive stripped of debug information. Nano builds host tic,
compiles the three standard terminfo entries and the SDK's wlterm-256color
description, then links the target ncursesw archive. The distribution keeps
its reviewed recipes and release catalogue checks. An external producer
record alone cannot substitute for that review.

The hosted SDK test checks descriptor pins, substitutes small local
archives, builds both ways and compares every package byte. It checks the
dependency, notices, exports, file modes and static payload without running
target code. This comparison covers the model inputs. To repeat it with
release sources, build the matching in-tree recipes and compare the files
in their `packages` directories with those in the corresponding external
`repo` directories using `cmp`. Keep mode, architecture and input hashes
the same. Private producer paths and catalogue fields differ by design
and are outside the packages.

The optional `source_dir` field on a tar input selects a single top-level
directory, for example `sqlite-autoconf-3500400` or `Python-3.15.3`.
An input with `"kind":"file"` passes the checked regular file to the
recipe, useful for a pinned CA bundle. The default is a tar with a
`name-version` directory. Keep one unique name and archive filename per
input. A tar with symlinks is refused. `skip_symlinks` names the ones to
leave out, each by its full path in the archive.

The returned map takes a string for a relative symlink inside the package.
Files below `libexec/` are helper programs: the SDK checks, strips and marks
them like the exported commands. They must be regular files.

The private project record contains the declared versions, licences
and hashes and the hashes of app.json and recipe.py. A recipe opens its own
patches and configuration through `b.local("name")`, which returns the
absolute path and records the hash under `files`. `b.arch` and `b.mode`
name the profile. Recipes can read the SDK's wlterm
description and the network helper sources in `apps/net` and `lib/netproto`.
These source files are for rebuilding a port at its pin. They do not add
public headers to the target sysroot.

### Real archive check

Run on Linux x86_64 with bubblewrap, user namespaces,
inotify, Python 3.10+, a host C compiler, GNU make, tar and standard
configure utilities. Supply a trusted SDK tar with top directory `app-sdk`,
the corresponding SysToolchain and the two original release archives.
Use a private scratch directory with space for the build.

```sh
TMPDIR="$SCRATCH" python3 -IB tests/tools/sdk_nano.py \
    --sdk-archive "$SDK_TAR" --sha256 "$SDK_TAR_SHA256" \
    --toolchain "$TOOLCHAIN" --archives "$ARCHIVES"
```

Each run unpacks its own copy, uses the exported repository template,
checks the package, signs a disposable index and verifies it. The two mount
names and build directories differ. Only the toolchain, SDK tar, source
archives, private workspace and standard host facilities are available.
Neither namespace mounts the checkout. At its original path the test mounts
a read-only copy of the file names with empty contents, excluding scratch
and Git directories. Inotify watches on those private directories fail the
test if a build process opens a file or directory there. A control checks
that file opens are visible.
The test compares all package bytes and never executes nano.
