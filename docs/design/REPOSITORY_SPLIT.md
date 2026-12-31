# Moving application builds out of ObfuscationOS

This inventory covers the current cross builds at module ABI 108, including
files read for provenance even when they do not enter a link. Paths are
relative to the OS checkout. Follow the rows in order. Move each recipe,
upstream pins, patches, package-specific code, tests and notices together.
Keep image selection, guest integration tests, release review and signing
policy in the distribution.

Recipes for nano, Lua, SQLite, Mbed TLS with https-fetch, Neovim, tree, GNU
Make, less, tmux, htop, curl and Git exist for the ObfuscationPorts
repository. The recipes here stay until a release has been built from that
repository. With one SDK all twelve give the same package bytes as
`tools/build_store.py` on x86_64, and the seven checked on ppc as well.
On arm32 the two differ on purpose: the SDK compiles with
`-fno-short-enums`, as the Linux EABI wants, while the store recipes here
take the bare-metal compiler's short enumerations. A program built with the
SDK should link the static libraries of an external build, not of a local one.

## Inputs shared by the rows

The table starts at the Python builder. When invoked through xmake,
`xmake.lua` loads `xmake/ports.lua` for `port-build` (Vim and BusyBox),
`xmake/compositor.lua` for `compositor-build` and `wayland-bridge-build`,
`xmake/shared_musl.lua` for `libstdcxx-build`, and `xmake/app_sdk.lua`
for `app-sdk`. Pass the toolchain explicitly. Otherwise `port-build`
can read the configured architecture and `systoolchain_dir` or package.
The independent template calls the exported CLI directly.

* **Descriptors** means `tools/ports.py:load` reads **all**
  `ports/*/port.json` and checks the glob against `git ls-files` when
  `.git` exists. In a source export it checks regular files. `validate`
  also stats the named builders, config fragments and patches. Each row
  names the actual dependency closure besides musl. Use each descriptor's
  `archive`, `version`, `sha256`, `license` and ordered `build.patches`.
  Upstream archives live in the caller's archive directory. There is no
  top-level store source directory.
* **Static** adds `tools/{ports,musl_source,build_musl_probe,mips64_softfp,kernel_sdk,plan_ledger,musl_cc}.py`,
  `docs/plans/contracts/{ledger,mips64-softfp}.json`,
  `ports/musl/{port.json,static-exec.ld}`. These are the inputs of
  `ports.target_inputs`, compiler selection and musl admission. Supply
  arch, mode, fresh output, the matching musl manifest and its hashed
  `sysroot/` (headers, crt1, crti, crtn, archives and COPYRIGHT).
  The freestanding toolchain supplies GCC, builtin headers, libgcc,
  as, ld, ar, ranlib, strip, nm, objcopy, objdump and readelf. PowerPC
  requires the pinned Clang and GCC nof multilib. MIPS64 requires the
  pinned soft-fp manifest, archive and notices. These are producer inputs
  to the application SDK. A consumer uses its wrappers and sysroot.
* **Clean environment** is `ports.clean_env()`. It retains the caller's
  environment except CPATH, C_INCLUDE_PATH, CPLUS_INCLUDE_PATH,
  OBJC_INCLUDE_PATH, LIBRARY_PATH, GCC_EXEC_PREFIX, COMPILER_PATH, CFLAGS,
  CPPFLAGS, LDFLAGS, DESTDIR, CC, CROSS_COMPILE, MAKEFLAGS, MFLAGS,
  KCONFIG_CONFIG and KCONFIG_ALLCONFIG. It sets LC_ALL=C,
  SOURCE_DATE_EPOCH=1708128000, KCONFIG_NOTIMESTAMP=1 and
  PYTHONDONTWRITEBYTECODE=1. Use Python 3.10+, a POSIX shell, standard
  Unix utilities and writable temporary space. Configure recipes assume
  an x86_64 Linux build host. The tools select target names from the
  ledger. No build requires a target process to run.
* **Store** means Descriptors + Static + Clean environment,
  `PATH=/usr/bin:/bin`, `HOME=OUT`, `tools/{build_store,build_python,build_neovim,static_elf,release_paths,oap,package_seed}.py`,
  `lib/oap/include/oap/oap.h`, `LICENSE`, `ports/musl/NOTICES`
  and the musl COPYRIGHT. The Python helpers are imported even for a
  single recipe. The native store builder constructs its own cc shim.
  `build_python.ARCH_CFLAGS` adds `-mno-explicit-relocs` on loongarch64.
  The SDK's `ok-cc` supplies that flag. Its recipe builder passes only
  TMPDIR, LC_ALL, TZ and SOURCE_DATE_EPOCH plus its own PATH, HOME,
  MAKEFLAGS=-j1, PKG_CONFIG_LIBDIR, OK_APP_DRIVER and OK_APP_COMMANDS.
  For multiple archives use each pin's actual tar root. In particular
  lua51 unpacks as `lua-5.1.5`. See `build.source_version` in the
  descriptors for exceptions to upstream version naming.
* **Parser** runs for aggregate store indexing, PACE package admission,
  SDK publication and repository signing. It needs host C11 `cc`,
  `tests/packages/oap_cli.c`, `lib/oap/include/oap/oap.h`,
  `lib/oap/src/{crypto,format,text}.c`, `lib/netproto/include/netproto/netproto.h`
  and `lib/netproto/src/sha256.c`. Launcher validation also reads
  `lib/image/{image,internal,inflate}.h` and
  `lib/image/{image,probe,png,inflate,jpeg,gif}.c`. The SDK inventories all
  of them. `OAP_EXTENSION` in that header is the filename suffix source.
  Use `oap.package_filename` or query `sdk pkg extension` in shell.

## Order and remaining dependencies

| Order and output | Current OS recipe, files and offline inputs beyond the shared sets | Extra host tools and environment | What must change before removal |
| --- | --- | --- | --- |
| 1. GNU nano 8.6 | Store, nano and ncurses 6.5. `build_store.nano` and `build_ncurses` read `apps/gui/terminal/wlterm.terminfo`. `examples/sdk-store/nano/{app.json,recipe.py}` is the independent equivalent. | Host gcc and GNU make build tic from ncurses. Target configure uses CC, BUILD_CC, AR, RANLIB, STRIP, CFLAGS, PKG_CONFIG=false, CPPFLAGS, LDFLAGS and disables both ncurses config probes. | The SDK ships the description. Keep the four terminfo entries, COPYING files and AUTHORS. Admit the external recipe for release and check editing and resize in a guest. |
| 2. Lua 5.4.9 | Store and lua. `build_store.lua` has no other local payload input. `examples/sdk-store/lua/{app.json,recipe.py}` selects the same sources and readme notice. | Direct compiler and deterministic ar, no host Lua. | Review the external producer, both commands and liblua.a. Keep the Neovim Lua 5.1 pin separate. |
| 3. SQLite 3.50.4 | Store and sqlite. `build_store.sqlite`, `sqlite_notice` read the amalgamation, shell and headers. No local patch file. | Direct compiler and deterministic ar. | Copy the public domain notice extraction and installed-header URI rewrite. Set `source_dir` to `sqlite-autoconf-3500400`. Check transactions after restart. |
| 4. Mbed TLS 3.6.8 and https-fetch | Store, mbedtls and cacert. `build_store.TLS_INPUTS` adds `ports/mbedtls/{store_config.h,store_entropy.c}`, `ports/cacert/NOTICE`, `apps/https-fetch/main.c`, `apps/net/net.{c,h}`, `lib/netproto/include/netproto/netproto.h`, `lib/netproto/src/{text,dns,http}.c`. | GNU make static with CC, AR, ARFLAGS=rcsD and CFLAGS. Use the release with generated source files. The dated PEM is a raw file. | Move client, entropy hook, config and CA policy. Use the SDK network sources at their exact pin. Preserve the header tar, third-party notices and the Apache choice. Verify guest entropy, clock, DNS and trust failures. |
| 5. Neovim 0.13.0 | Store and `tools/build_neovim.py`. Inputs are neovim, libuv, lua-compat-5.3, lua51, luv, utf8proc, tree-sitter and tree-sitter-{c,diff,lua,markdown,query,vim,vimdoc}. Read `ports/neovim/include/linux/errqueue.h`, `ports/neovim/patches/{0001-static-parsers,0002-runtime-examples,0003-preload-name,0004-vt100}.patch` and `ports/python/runtime.c`. Dependencies can fall back to `nvim/`. | patch, gcc, host Lua 5.1.5 and nlua0.so built from those inputs. Clear LUA_INIT and set LUA_PATH and LUA_CPATH empty. No system Lua or CMake. | Move the generators, source lists, compact runtime, patches and shim. Use SDK arithmetic and atomic supplements. Preserve all eight parser checks, PTY tests and the 256-entry bound. |
| 6. CPython 3.15.3 | Descriptors, Static, `tools/build_python.py` host and package, python and zlib, `ports/python/runtime.c`, `tools/{oap,package_seed,static_elf}.py`, the format header, `LICENSE` and `ports/musl/NOTICES`. The producer also imports build_store and build_neovim. | Clean environment with PATH=/usr/bin:/bin. Host gcc, configure, make, host zlib development files, matching host Python build and manifest for compileall. Target sets CC, AR, RANLIB, READELF, STRIP, CFLAGS, LDFLAGS, LINKFORSHARED, MODULE_BUILDTYPE, ZLIB_CFLAGS, ZLIB_LIBS, LIBS and CONFIGURE_CACHE. | Port the two stages, cache answers, path remapping and deterministic ZIP. Use `source_dir=Python-3.15.3`, SDK readelf and runtime supplements. Use manual staging for the python link to python3. |
| 7. PACE 1.3.11 | Descriptors, pace, libstdcxx, openssl, cacert, zlib, tomlplusplus and doctest. See the exact PACE file list below. Takes pinned shared-musl and hosted libstdc++ builds, including GCC work-tree notices. | Clean environment also dropping CXX, CXXFLAGS, AR, RANLIB, LD and OPENSSL_LOCAL_CONFIG_DIR. patch, Perl Configure, GNU make, recorded GCC and g++, ar and ranlib. Sets `__OBFUSCATIONOS__` and undefines Linux selectors. | Require a hosted C++ export for each profile. Compare startup, unwinder and static link layout first. Move the OpenSSL target and patches. Separate the fixtures, alias and compressed SDK payload. Exercise the event queue and TLS in guests. The build reads `event_queue.h` and `syscall.h` of a Kernel SDK. |
| 8. Vim 9.2.1617 | Descriptors, Static, `tools/{build_vim,build_store,build_python,build_neovim,static_elf,oap,package_seed}.py`, format header, vim and ncurses. Reads nano's wlterm input and `ports/vim/{patches/0001-console-policy.patch,runtime.txt,vimrc}`. | Same environment, tic and make as nano, plus patch. `compile_vim` uses relative CC and include paths, vim_cv_* answers, COMPILEDBY, VIMRCLOC and VIMRUNTIMEDIR. | Export an image stage with the runtime list, filtered tags, notices and system terminfo. Change `build_vim.admit` and rootfs validation together. The vi, view and vimdiff links are OS policy. |
| 9. BusyBox 1.37.0 | Descriptors, Static and `ports.py:build_kconfig`. Reads busybox, `ports/busybox/{busybox.config,NOTICES}` and `patches/{0003-runtest-link-only-the-applets-under-test,0006-ash-cell-boundaries,0007-ash-history}.patch` there. | Clean environment, patch, make and host gcc as HOSTCC. Kconfig uses O, CC and CROSS_COMPILE, allnoconfig and oldconfig. PowerPC adds `-DBB_GLOBAL_CONST=`. | Keep config convergence and exact applet checks. Agree on a signed stage for busybox, applets, resolved config, testsuite and notices. Preserve rescue precedence and guest shell tests. |
| 10. Wayland libraries | Descriptors, Static, `tools/{build_compositor,freetype_sources,startup_flags}.py`, wayland 1.26.0, wayland-protocols 1.50, pixman 0.46.4, libxkbcommon 1.7.0, xkeyboard-config 2.43 and freetype 2.14.3. See the coupled inputs below. | Host cc with Expat, patch, Bison, admitted wayland-scanner and its manifest. Commands inherit the host environment. `OK_STARTUP_TRACE=1` changes the compositor. The driver takes the matching Kernel SDK. | Extract scanner, generated public headers, library archives and keymap stage first. Untangle private protocols, image and bridge admission from the library build. Keep session roles and desktop tests in the OS. |

## Coupled inputs

**PACE** hashes `build_pace.recipe_files()` even for conditional sources.
These are `tools/{build_pace,build_libstdcxx,build_python,build_shared_musl_tests,release_paths,static_elf,ports,package_seed,oap}.py`,
`tests/musl/shared/{cxx_crt,ppc_eabi}.c`,
`tests/pace/{guest.cpp,fairness.hpp,queue_model.cpp}`, `lib/eq/eq.h`,
`ports/{cacert/NOTICE,python/runtime.c,libstdcxx/i386-alltypes.h,openssl/obfuscation.conf}`.
Imports also reach `tools/{build_shared_musl,musl_source,kernel_sdk,plan_ledger,build_store,build_neovim,build_musl_probe,mips64_softfp,musl_cc}.py`.
Under `ports/pace/patches/` apply
`{0001-musl,0002-sockets,0002b-peer-credentials,0003-event-queue,0004-trust,0005-stream-credit,0006-http-get,0007-multicall}.patch`
in that order. The archive root is `PACE-1.3.11`.
Add Parser, `LICENSE`, `ports/musl/NOTICES`, the shared sysroot's COPYRIGHT,
crt and libc, the C++ headers, libraries and runtime paths in both manifests
and `work/source/gcc-14.2.0/{COPYING3,COPYING.RUNTIME}` from the hosted
build. The hosted SDK supplies GCC notices, crt markers, libgcc, C++
headers and archives, the PowerPC entry shim and the public event queue
header with its error constants. The queue model is a test fixture.

**Wayland** uses `ports/wayland/patches/{0001-connection-invoke-without-libffi,0002-event-loop-no-duplicate-descriptor}.patch`
and `ports/libxkbcommon/patches/0001-include-path-without-stat.patch`.
The scanner takes the patched Wayland sources alone after descriptor
validation. Both target builds generate the core, xdg-shell, xdg-decoration
and text-input protocols from the archives plus
`protocols/{ok-shell-v1.xml,input-method-unstable-v2.xml,virtual-keyboard-unstable-v1.xml,pins.json}`.
The library source lists are WAYLAND_UTIL, WAYLAND_PRIVATE, WAYLAND_SERVER,
WAYLAND_CLIENT, PIXMAN, XKBCOMMON and freetype_sources.SOURCES.
The following file sets explain why moving the entire builder would still
require a checkout.

* Both variants hash `apps/compositor/{compositor,backend,frame_digest,pointer_frame,input_dispatch,input_batch,text_input}.h`,
  `apps/seat/{display_size,scanout,present,seat_protocol}.h`, `drivers/input/loss.h`,
  `apps/wlprobe/pattern.h`, `lib/gui/{reports,gui,theme}.h`, `lib/gui/fileio.c`
  and `apps/compositor/{surface,xdg,seat,text_input,data_device,output}.c`.
* `build_compositor.source_hashes()` adds
  `apps/compositor/{main,modes,launch,session,control,seat_client,window,render,title,shell,input_method,backend_seat0}.c`,
  `apps/{wlprobe,wlgrow,wlshell}/main.c`, `apps/seat/seat_protocol.c`,
  `apps/lib/startup.h`, `apps/seat/seat_text.h` and
  `tests/compositor/{backend_fake,clip_client,input_loss_tests,text_client}.c`.
  Even the hosted-only fixture hashes enter the target record.
* `bridge_inputs()` adds `apps/wayland-bridge/{session,server,surfaces,input,clipboard,picture,text}.c`,
  `apps/wayland-bridge/{bridge,bridge_protocol,picture}.h`,
  `lib/gui/{canvas,names}.c`, `lib/gui/{native/desktop_keys,shortcuts,native,access}.h`, `LICENSE`
  and `ports/{musl,wayland,pixman,libxkbcommon,xkeyboard-config}/NOTICES`.
  It also reads `tools/{oap,package_seed}.py`, the format header and the
  store imports for producer review. It stages upstream licence files and
  XML copyrights. The bridge uses window and input UAPI, the compositor
  uses display and input. Neither role belongs in a client SDK.
* The other client library consumer is `tools/build_desktop.py` with its
  Wayland backend. It rebuilds libwayland-client and ties its input set to
  `source_hashes(False)`. The native SDK export never uses that backend.

## Other store recipes and release ownership

All remaining entries in `tools/build_store.py:RECIPES` use Store. Move
these after their respective dependencies, before the image programs.

| Group | Additional archives, local inputs and tools | Blocker |
| --- | --- | --- |
| tree, GNU Make | tree or make, host make and the GNU Make configure script | Preserve feature exclusions and test shell execution. |
| less, tmux, htop | Each program archive, ncurses, wlterm and nano's host tools. tmux adds libevent and `ports/tmux/NOTICES`. htop adds `ports/htop/{htoprc,include/linux/capability.h}`. | Preserve the extra terminal entries, configure cache and PTY checks. |
| curl, Git | curl, mbedtls, zlib, cacert, `ports/{curl/tls.h,cacert/NOTICE}`, make and configure. Git adds git, `ports/git/{NOTICES,LGPL-2.1}` and helper links. | Separate the two Mbed TLS licence choices and trust stores. Stage executable helpers and links explicitly. |
| TinyCC | tcc, `ports/tcc/{run.h,NOTICES,GPL-2,COPYING.RUNTIME}`, three descriptor patches, `LICENSE`, musl headers and static libraries, arm32 libgcc. | Preserve the explicit backend limits in STORE.md. Keep the GCC exception with the SDK when the port moves. |

The SDK exports the host tools, target files and shared inputs under a
pinned inventory. It contains neither the upstream archives nor distribution
signing policy. A package repository owns the remaining recipe-specific
files in its row. A direct build can use `sdk configure`, the wrappers,
`sdk check` and `sdk pkg pack` for layouts beyond the high-level recipe
builder. In particular, the recipe unpacker rejects symlinks. Preserve
the archive-specific skips in the Git, htop and Wayland builders. Keep all
ten profiles in the build matrix. Record unsupported upstream backends
explicitly. The [hosted SDK](../APP_SDK.md#hosted-c) uses an i386-elf
type header. Rebuild every i386 C++ dependency with that export.

Keep the SDK producer's copies of `ports/python/runtime.c` (atomic
helpers), the GCC source pin from `ports/libstdcxx/port.json` and
`ports/tcc/COPYING.RUNTIME` available when removing those ports.
The external projects consume the resulting archives and licence texts.

Before deleting a local recipe, replace the checkout lookups in
`tools/package_seed.py:{recipe,source_inventory}` and the source and notice
checks in `tools/build_release.py` with reviewed external source pins,
patch order, build inputs, notices and authenticated producer records.
Keep the release keys and track policy separate. The SDK record alone
cannot admit a product seed. Keep `scripts/test_{store_package,python_package,wayland_bridge}.py`,
`tests/store/neovim.lua`, rootfs staging and desktop integration here.
The Linux compatibility library and external drivers require the Kernel
SDK's freestanding module contract. Application interface 1 gives them no
module ABI guarantee.
