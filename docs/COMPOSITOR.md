# Wayland compositor (WT3.2)

`feat/compositor`: a Wayland compositor process on seat0, built from pinned
libwayland and pixman, with two test clients and a guest gate that checks
presented frames, input round trips and growing wl_shm pools. The prelinked
desktop in `modules/system-gui` (docs/GUI.md) is unchanged and still renders;
it is disabled only when the compositor reaches the completion marker of the
plan (docs/PLAN.md, WT3.2). Results: docs/qualification/COMPOSITOR.md.

Increments:

1. The stack on ten profiles with a native lease holder (`seatbridge`) and
   user-space shims for what the Linux personality lacked.
2. (This state.) The kernel's `feat/linux-desktop-abi` closed those gaps
   (kernel `docs/modules/desktop-abi.md`): the compositor holds the seat0
   lease itself, libwayland runs on the kernel's epoll, eventfd, flock and
   mremap, and clients use ordinary resizable memfds. `seatbridge`,
   `lib/epoll-shim` and libwayland patches 2 (no mremap) and 3 (bind with the
   terminator) are gone.

## Processes

```
 kernel seat0 UAPI (both personalities)
   /dev/seat0, /dev/displayN, /dev/input/eventN
        |
 compositor  (static musl, Linux)     apps/compositor
   seat backend (backend_seat0.c): lease, dumb buffer, present + vblank, input
   libwayland-server, pixman, xdg-shell, wl_shm, wl_seat
        |  $XDG_RUNTIME_DIR/wayland-0
 clients     (static musl, Linux)     apps/wlprobe, apps/wlgrow (test clients)
```

`compositor [OPTIONS] [-- CLIENT ARGS...]` takes the lease, opens the first
display (or `--display NAME`) and every input device, creates
`/tmp/wayland-runtime/wayland-0` (`--runtime-dir`, `--socket`), starts CLIENT
with `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR`, and with `--exit-with-client`
ends when the client disconnects, releasing the lease (the kernel rescue
console takes the display back) and returning the client's status. A lease
revoked by the rescue chord ends it with status 3.

The seat backend is chosen at link time (`apps/compositor/backend.h`):
`backend_seat0.c` in the distribution, `tests/compositor/backend_fake.c` (an
in-memory display and scripted input) in the hosted model test. The
compositor composes directly into the mapped dumb buffer and presents it with
a vblank event; it sends the next frame after that vblank started, and frame
callbacks complete then. The display descriptor (vblank, lease revoked) and
the input descriptors are sources of libwayland's event loop.

## Compositor

`apps/compositor` (C, static musl): one output, software composition with
pixman.

| Global | Version | State |
| --- | --- | --- |
| `wl_compositor` | 5 | surfaces with attach, damage (whole-surface repaint), frame callbacks, commit; regions accepted and ignored; buffer scale 1 and the normal transform only |
| `wl_shm` | 1 | libwayland's, ARGB8888 and XRGB8888; sealed or unsealed pools, grown with `wl_shm_pool.resize` (libwayland remaps with `mremap`); the buffer is copied at commit and released at once |
| `wl_output` | 3 | the leased display's mode |
| `wl_seat` | 5 | keyboard and pointer from every seat0 input device; no touch |
| `xdg_wm_base` | 1 | toplevels, centred and stacked, click to focus and raise, `activated` state; move, resize, maximize and fullscreen requests are accepted and ignored; positioners are accepted, popups refused with a protocol error |

Keyboard: no XKB keymap yet (`wl_keyboard.keymap` announces `no_keymap`), so
clients see evdev key codes; modifiers carry the XKB default masks. Pointer:
relative devices and the wheel; absolute devices (tablets) are not routed;
no cursor image is drawn. Markers are listed in `apps/compositor/main.c`.

Test clients (patterns in `apps/wlprobe/pattern.h`):

- `wlprobe`: a sealed pool; patterns A, B (on KEY_A) and C (on BTN_LEFT),
  exits on KEY_ESC.
- `wlgrow`: an ordinary memfd (no `MFD_ALLOW_SEALING`, no seals) that grows
  with `ftruncate` and `wl_shm_pool.resize` by one buffer per KEY_SPACE, the
  third time to a size that is no multiple of the page; patterns D, E and F
  in buffers of the grown parts; exits on KEY_ESC.

## Ports

| Port | Version | Archive SHA-256 | Independent check | Build |
| --- | --- | --- | --- | --- |
| `wayland` | 1.26.0 | `64176eaa46e4969903e286f8e5ef8331affc17fdf03ac9b58381d2b23162b7a3` | SHA-512 equals Alpine aports `main/wayland` | libwayland-server, libwayland-client, host wayland-scanner (expat) |
| `wayland-protocols` | 1.50 | `4460c20cfcf68b994a5ee206ed15fc19ad312f16c96075186e83b0e3f4aa48a5` | SHA-512 equals Alpine aports `main/wayland-protocols` | `stable/xdg-shell/xdg-shell.xml` |
| `pixman` | 0.46.4 | `d09c44ebc3bd5bee7021c79f922fe8fb2fb57f7320f55e97ff9914d2346a591c` | SHA-512 equals upstream `pixman-0.46.4.tar.gz.sha512` | libpixman-1, generic C paths only |

`tools/build_compositor.py` (task `xmake compositor-build`) builds them from
explicit source lists (upstream uses meson) through `tools/musl_cc.py`, like
the other ports, and links the compositor and the clients statically: the
shared musl loader (WT3.1) is not merged. Switching to shared objects changes
only the archive and link steps in `build_stack`. The compositor's backend
includes the seat0 UAPI headers (`ok/uapi/display.h`, `ok/uapi/input.h`) of
the explicit `--kernel-sdk` for the profile; nothing else of the SDK is
used and no kernel source is compiled. wayland-scanner runs on the host and
only generates C. mips64 links the binary128 runtime
(`tools/mips64_softfp.py`; musl's printf needs it); ppc compiles with the
pinned clang frontend. The build refuses a program with `.ctors` entries.

One libwayland patch remains (`ports/wayland/patches`): `connection.c`
invokes listeners without libffi -- every Wayland argument is a 32-bit
integer or a pointer, passed as sign-extended `intptr_t` words, which is the
calling convention of all ten profiles for such arguments. pixman's
configuration omits `TOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR`: the
freestanding `*-elf` GCCs put constructors in `.ctors`, which musl's startup
never runs, and pixman then chooses its implementation lazily.

## Kernel interfaces used

The compositor needs, from the Linux personality: the seat0 ioctls, display
`mmap` and `read`, input `read` and `poll` of those nodes; `epoll_create1`,
`epoll_ctl`, `epoll_pwait`/`epoll_wait` (libwayland-server's event loop),
`eventfd2` (`wl_display`), `flock` (the socket lock file), `mremap` (wl_shm
pool growth), AF_UNIX `bind`/`connect` with the address length excluding the
NUL, `sendmsg`/`recvmsg` with `SCM_RIGHTS`, `getsockopt(SO_PEERCRED)`, and
memfds that are created without sealing, resized and mapped unsealed. All are
kernel `feat/linux-desktop-abi` (module ABI 90 at merge, validated at 88;
UAPI 0.17.0); against main's kernel (ABI 88) the compositor stops at
`OK_COMPOSITOR fail=acquire` (the Linux personality has no seat0 there). No
fallback is kept: the OS branch merges with the kernel branch.

Kernel limits the stack lives with (`desktop-abi.md`, "Not implemented"):
level-triggered epoll only (libwayland uses no `EPOLLET`), no nested epoll,
a memfd shrink that would drop a mapped page is refused, `sendto`/`recvfrom`
with flags never park.

## Tests

- Model (scope=model, no guest): `tests/tools/test_compositor_tools.py`
  (artifact-test discovery: build configuration, admission, port pins, the
  harness's digest, frame and screendump checks) and
  `tests/compositor/run_host_tests.py` (`xmake compositor-host-test`): the
  compositor with the in-memory seat, wlprobe and wlgrow built with the host
  compiler from the same pinned sources -- scripted input, frame dumps, the
  growing unsealed pool, a revocation -- and, given `--musl-x86_64`, the
  cross-built static musl x86_64 clients against it.
- Guest (scope=hardware, QEMU devices): `scripts/test_compositor.py` boots the
  compositor fixture (`xmake compositor-fixture-image`, the distribution image
  whose boot archive also carries `/bin/compositor`, `/bin/wlprobe` and
  `/bin/wlgrow`) with a virtio-gpu and a seat keyboard and mouse bound to its
  console and runs two sessions on the serial shell: wlprobe (patterns A, B,
  C; KEY_A, pointer motion, BTN_LEFT, KEY_ESC) and wlgrow (patterns D, E, F
  in a pool grown twice, KEY_SPACE, KEY_ESC). For every pattern the client's
  digest equals the pattern's and the compositor's digest of the window in
  the frame it presented, and the QMP screendump shows it; both sessions end
  with exit status 0 and the lease released.

```sh
python3 tools/ports.py fetch --name wayland --dir ARCHIVES        # also wayland-protocols, pixman
python3 tools/build_compositor.py scanner --archives ARCHIVES --out SCANNER
xmake compositor-build --arch=A --mode=debug --musl-build=MUSL --toolchain=TC --kernel-sdk=SDK \
    [--ppc-clang=/usr/lib/llvm-18/bin/clang] [--softfp-build=SOFTFP --softfp-manifest-sha256=HEX] \
    --scanner=SCANNER --archives=ARCHIVES --out=BUILD
xmake f -c -y -m debug -a A --systoolchain_dir=STC --kernel_sdk=SDK \
    --compositor_build=BUILD --compositor_manifest_sha256=$(sha256sum BUILD/manifest.json | cut -d' ' -f1)
xmake -y -b compositor-fixture-image && xmake -y -b rootfs-simplefs
python3 scripts/test_compositor.py --arch A --qemu QEMU \
    --kernel build/A/debug/fixtures/compositor/distro/kernel.bin \
    --rootfs build/A/debug/rootfs.simplefs.img --out OUT [--native-profile]
xmake compositor-host-test --archives=ARCHIVES --output=OUT2 [--sanitize]
```

## Next increments

1. Shared libraries once WT3.1 merges: libwayland-client, libwayland-server
   and pixman as shared objects; clients link libwayland-client dynamically.
2. Compositor breadth: an XKB keymap (xkbcommon for clients, a generated
   keymap file from the compositor), a cursor image and `wl_pointer.set_cursor`,
   damage tracking (repaint only damaged regions), `xdg_popup` and
   positioners, `wl_subcompositor`, `wl_data_device_manager` (clipboard),
   xdg-decoration and server-side window chrome, interactive move and resize,
   absolute pointers and touch, `wl_output` hot plug and several displays,
   mode selection, and `zwp_linux_dmabuf` only if a GPU path appears.
3. Session: a seat and session manager (seatd hands the lease or the device
   descriptors to the session; sessiond tracks the logind-like session and
   VT/rescue switching, WT3.5); a greeter as a Wayland client that
   authenticates through WT2.2's account policy and starts the user session;
   a panel (launcher, clock, network and session status) as a layer-shell-like
   client; then `modules/system-gui` rendering is disabled once the session
   reports its completion marker, keeping its renderer tests as visual
   fixtures.
4. Kernel follow-ups that toolkits will want: edge-triggered and nested
   epoll, `timerfd` and `signalfd` (libwayland's timer and signal sources),
   and a memfd shrink while mapped (with a file-fault path).
5. Desktop applications on the toolkit (WT3.3).
