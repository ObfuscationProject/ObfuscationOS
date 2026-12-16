# Wayland compositor (WT3.2)

First increment of `feat/compositor`: a Wayland compositor process on seat0,
built from pinned libwayland and pixman, with a test client and a guest gate
that checks a presented frame and an input round trip. The prelinked desktop in
`modules/system-gui` (docs/GUI.md) is unchanged and still renders; it is
disabled only when the compositor reaches the completion marker of the plan
(docs/PLAN.md, WT3.2). Results: docs/qualification/COMPOSITOR.md.

## Processes

```
 kernel seat0 UAPI (native personality only)
   /dev/seat0, /dev/displayN, /dev/input/eventN
        |
 seatbridge  (okcrt, native)          apps/seatbridge
   lease, dumb buffer, input queues, present + vblank
        |  AF_UNIX socketpair (descriptor 3): 64-byte records
        |  + the shared frame (memfd passed with SCM_RIGHTS)
 compositor  (static musl, Linux)     apps/compositor
   libwayland-server, pixman, xdg-shell, wl_shm, wl_seat
        |  $XDG_RUNTIME_DIR/wayland-0
 clients     (static musl, Linux)     apps/wlprobe (test client)
```

`seatbridge -- /bin/compositor [OPTIONS] [-- CLIENT ARGS...]` starts the
session. The compositor creates `/tmp/wayland-runtime/wayland-0` (options
`--runtime-dir`, `--socket`), starts CLIENT with `WAYLAND_DISPLAY` and
`XDG_RUNTIME_DIR`, and with `--exit-with-client` ends when the client
disconnects; seatbridge then releases the lease (the kernel rescue console
takes the display back) and exits with the compositor's status.

### Why a bridge

The kernel routes `OK_SEAT_IOC_*`, `OK_DISPLAY_IOC_*`, `OK_INPUT_IOC_*`,
display `mmap` and input `read` for the native personality only:
`linux_bootstrap`'s ioctl path handles interface and terminal requests and
nothing else, and kernel `docs/modules/display-input.md` lists "Linux
personality access" under "Not yet". libwayland needs a POSIX C library
(musl), and musl programs run under the Linux personality. seatbridge is
therefore the native lease holder and the compositor draws into a frame it
shares with the bridge; each present costs one extra copy (frame to dumb
buffer) on top of the kernel's copy into the driver framebuffer. When the
Linux personality reaches seat0, the compositor opens the devices itself and
`apps/seatbridge` becomes the compositor's in-process backend (the protocol
maps one to one onto the UAPI calls); a seatd-style broker then only hands
out device descriptors (WT3.5).

### Bridge protocol

`apps/seatbridge/protocol.h`, version 1, records in host byte order:

| Record | Direction | Meaning |
| --- | --- | --- |
| `HELLO` + frame fd | bridge to compositor | version, mode, pitch, refresh, input count, lease generation, display name |
| `DEVICE` | bridge to compositor | one per input device: index, capabilities, name |
| `PRESENT` | compositor to bridge | scan out the frame; the rectangle whose read-back digest to report |
| `PRESENTED` | bridge to compositor | copied, presented, its vblank started: sequence, timestamp, read-back digests of the rectangle and the whole frame |
| `INPUT` | bridge to compositor | one evdev event of a device (type, code, value, timestamp) |
| `REVOKED` | bridge to compositor | the kernel revoked the lease (rescue chord); the compositor exits with status 3 |
| `BYE` | compositor to bridge | the compositor is done |

The compositor sends the next `PRESENT` only after `PRESENTED`, so frames
are paced by the display's (software) vblank and frame callbacks complete
when their frame's vblank started. The digest is 32-bit FNV-1a over the
pixels' 0x00RRGGBB values (four little-endian bytes each).

## Compositor

`apps/compositor` (C, static musl): one output, software composition with
pixman into the shared XRGB8888 frame.

| Global | Version | State in this increment |
| --- | --- | --- |
| `wl_compositor` | 5 | surfaces with attach, damage (whole-surface repaint), frame callbacks, commit; regions accepted and ignored; buffer scale 1 and the normal transform only |
| `wl_shm` | 1 | libwayland's, ARGB8888 and XRGB8888; the buffer is copied at commit and released at once |
| `wl_output` | 3 | the bridge's mode |
| `wl_seat` | 5 | keyboard and pointer from every seat0 input device; no touch |
| `xdg_wm_base` | 1 | toplevels, centred and stacked, click to focus and raise, `activated` state; move, resize, maximize and fullscreen requests are accepted and ignored; positioners are accepted, popups refused with a protocol error |

Keyboard: no XKB keymap yet (`wl_keyboard.keymap` announces `no_keymap`), so
clients see evdev key codes; modifiers carry the XKB default masks. Pointer:
relative devices and the wheel; absolute devices (tablets) are not routed;
no cursor image is drawn. Markers are listed in `apps/compositor/main.c`.

## Ports

| Port | Version | Archive SHA-256 | Independent check | Build |
| --- | --- | --- | --- | --- |
| `wayland` | 1.26.0 | `64176eaa46e4969903e286f8e5ef8331affc17fdf03ac9b58381d2b23162b7a3` | SHA-512 equals Alpine aports `main/wayland` | libwayland-server, libwayland-client, host wayland-scanner (expat) |
| `wayland-protocols` | 1.50 | `4460c20cfcf68b994a5ee206ed15fc19ad312f16c96075186e83b0e3f4aa48a5` | SHA-512 equals Alpine aports `main/wayland-protocols` | `stable/xdg-shell/xdg-shell.xml` |
| `pixman` | 0.46.4 | `d09c44ebc3bd5bee7021c79f922fe8fb2fb57f7320f55e97ff9914d2346a591c` | SHA-512 equals upstream `pixman-0.46.4.tar.gz.sha512` | libpixman-1, generic C paths only |

`tools/build_compositor.py` (task `xmake compositor-build`) builds them from
explicit source lists (upstream uses meson) through `tools/musl_cc.py`, like
the other ports, and links the compositor and wlprobe statically: the shared
musl loader (WT3.1) is not merged. Switching to shared objects changes only
the archive and link steps in `build_stack`. wayland-scanner runs on the host
and only generates C. mips64 links the binary128 runtime
(`tools/mips64_softfp.py`, musl's printf needs it); ppc compiles with the
pinned clang frontend. The build refuses a program with `.ctors` entries.

Patches to libwayland (`ports/wayland/patches`):

1. `connection.c` invokes listeners without libffi: every Wayland argument is
   a 32-bit integer or a pointer, passed as sign-extended `intptr_t` words,
   which is the calling convention of all ten profiles for such arguments.
2. `wayland-shm.c` uses `mremap` only when the configuration says it exists,
   else libwayland's own emulation.
3. The server binds its socket with the terminating NUL included.

pixman's configuration omits `TOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR`: the
freestanding `*-elf` GCCs put constructors in `.ctors`, which musl's startup
never runs, and pixman then chooses its implementation lazily.

## Kernel gaps

Found while bringing the stack up; none is worked around in the kernel.

| Gap | Effect | User-space handling now |
| --- | --- | --- |
| seat0 UAPI (ioctl, display mmap and read, input read) not routed for the Linux personality | a musl program cannot lease, present or read input | seatbridge (native) holds the lease |
| no `epoll_create1`/`epoll_ctl`/`epoll_pwait` | libwayland-server's event loop | `lib/epoll-shim`: level-triggered emulation over `poll`/`ppoll` |
| no `eventfd2` | `wl_display_create` | `lib/epoll-shim`: a pipe; `wl_display_terminate` is not usable |
| no `flock` | `wl_display_add_socket`'s lock file | `lib/epoll-shim`: validates and succeeds (one compositor per runtime directory) |
| no `mremap` | `wl_shm_pool.resize` | patch 2 (libwayland's emulation) |
| AF_UNIX `bind`/`connect` require the NUL inside the address length | libwayland's server bind fails with `EINVAL` | patch 3 |
| `send`/`sendto` route only for IP sockets | `send()` on the bridge socket | `write()` |
| memfd: sized once, in whole pages, mapped only after `F_SEAL_SHRINK` and `F_SEAL_GROW`; `MFD_ALLOW_SEALING` required | ordinary clients (unsealed, growing pools) cannot share buffers | wlprobe and seatbridge size, round and seal their memfds |

These are Linux-personality and memfd gaps, not seat0 UAPI gaps; the seat0
UAPI itself provided everything the compositor needs (lease, dumb buffers,
present with vblank events, input queues, revocation) once reached from the
native personality.

## Tests

- Model (scope=model, no guest): `tests/tools/test_compositor_tools.py`
  (artifact-test discovery: build configuration, admission, port pins, the
  harness's digest, frame and screendump checks) and
  `tests/compositor/run_host_tests.py` (`xmake compositor-host-test`): the
  epoll shim unit test, then seatbridge with an in-memory seat
  (`tests/compositor/seat_fake.c`), the compositor and wlprobe built with the
  host compiler from the same pinned sources, with scripted input and frame
  dumps; a revocation scenario; and, given `--musl-x86_64`, the same session
  with the cross-built static musl x86_64 programs.
- Guest (scope=hardware, QEMU devices): `scripts/test_compositor.py` boots the
  compositor fixture (`xmake compositor-fixture-image`, the distribution image
  whose boot archive also carries `/bin/compositor` and `/bin/wlprobe`) with
  a virtio-gpu and a seat keyboard and mouse bound to its console, runs the
  session on the serial shell and checks, for patterns A, B and C: wlprobe's
  digest equals the pattern's, the compositor's composed rectangle digest and
  seatbridge's read-back after the present; the QMP screendump shows the
  pattern inside the window and the background outside; KEY_A, a pointer
  motion, BTN_LEFT and KEY_ESC travel kernel, seatbridge, compositor,
  `wl_keyboard`/`wl_pointer` and wlprobe; every process exits 0 and the lease
  is released.

```sh
python3 tools/ports.py fetch --name wayland --dir ARCHIVES        # also wayland-protocols, pixman
python3 tools/build_compositor.py scanner --archives ARCHIVES --out SCANNER
xmake compositor-build --arch=A --mode=debug --musl-build=MUSL --toolchain=TC \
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

1. Kernel: route the seat0 UAPI for the Linux personality (or a native-call
   gate for registered processes), epoll, eventfd, flock, mremap, the
   unterminated AF_UNIX address form, `send`/`recv` on AF_UNIX, and resizable,
   unsealed memfds. Then the compositor reaches seat0 directly, the bridge
   becomes its backend, and `lib/epoll-shim` and patches 2 and 3 go away.
2. Shared libraries once WT3.1 merges: libwayland-client, libwayland-server
   and pixman as shared objects; clients link libwayland-client dynamically.
3. Compositor breadth: an XKB keymap (xkbcommon for clients, a generated
   keymap file from the compositor), a cursor image and `wl_pointer.set_cursor`,
   damage tracking (repaint only damaged regions), `xdg_popup` and
   positioners, `wl_subcompositor`, `wl_data_device_manager` (clipboard),
   xdg-decoration and server-side window chrome, interactive move and resize,
   absolute pointers and touch, `wl_output` hot plug and several displays,
   mode selection, and `zwp_linux_dmabuf` only if a GPU path appears.
4. Session: a seat and session manager (seatd hands the lease or the device
   descriptors to the session; sessiond tracks the logind-like session and
   VT/rescue switching, WT3.5); a greeter as a Wayland client that
   authenticates through WT2.2's account policy and starts the user session;
   a panel (launcher, clock, network and session status) as a layer-shell-like
   client; then `modules/system-gui` rendering is disabled once the session
   reports its completion marker, keeping its renderer tests as visual
   fixtures.
5. Desktop applications on the toolkit (WT3.3).
