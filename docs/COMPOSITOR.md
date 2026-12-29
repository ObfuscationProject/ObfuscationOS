# Wayland compositor (WT3.2)

`feat/compositor` and `feat/compositor-2`: a Wayland compositor process on
seat0, built from pinned libwayland, pixman, libxkbcommon and FreeType, with two test
clients and a guest gate that checks presented frames, input round trips,
growing wl_shm pools and the window-system features below. It is the
distribution's display server: PID1 starts it in the graphical session
(docs/plans/DESKTOP_SESSION.md), and no distribution image has the former
prelinked desktop (docs/GUI.md). Results: docs/qualification/COMPOSITOR.md.

Increments:

1. The stack on ten profiles with a native lease holder (`seatbridge`) and
   user-space shims for what the Linux personality lacked.
2. The kernel's `feat/linux-desktop-abi` closed those gaps (kernel
   `docs/modules/desktop-abi.md`): the compositor holds the seat0 lease
   itself, libwayland runs on the kernel's epoll, eventfd, flock and mremap,
   and clients use ordinary resizable memfds. `seatbridge`, `lib/epoll-shim`
   and libwayland patches 2 (no mremap) and 3 (bind with the terminator) are
   gone.
3. (`feat/compositor-2` on kernel `feat/linux-desktop-abi-2`.)
   Damage tracking, a software cursor plane and `wl_pointer.set_cursor`,
   `xdg_popup` and `wl_subcompositor`, server-side decorations
   (xdg-decoration) with interactive move and resize, an XKB keymap from
   libxkbcommon and a staged xkeyboard-config subset, clients repeating keys
   on a timerfd, and the compositor's own timerfd and signalfd sources.
4. (`feat/ds-core`.) The graphical session's display server: sessions, the
   OKCOMP1 control socket, the seatd client, `ok_shell_v1`, minimize and
   maximize, resizing from every edge, and frames in the desktop's theme.

The optional [Wayland bridge](../apps/wayland-bridge/README.md) also builds
the surface, xdg, seat, output, text-input and data-device handlers here.
Only that target defines OK_WAYLAND_BRIDGE. The remaining sections describe
the seat-owning compositor that ships today.
## Input dispatch

Each level-triggered input callback reads at most nine batches of 64 events.
A readable descriptor returns on the next loop pass. A change in the drop
count discards the queued snapshot across as many callbacks as needed.
A loss marker in a non-full queue preserves the events after it. A full
queue can have lost records after the marker as well. A SYN_DROPPED
marker or seat loss cancels that device's presses and incomplete report.
Each device stages keys and pointer state until SYN_REPORT. On loss the
entire suffix through the next SYN_REPORT is discarded. Changing the shown
session cancels grabs, held keys, IME work and partial reports. Input resumes
only for records timestamped after the first completed picture. A report
straddling that boundary is discarded through its own synchronization.

The kernel timestamps records when collected from the driver. To extend
this boundary to events still buffered below seat0, the paired SDK needs
a lease-checked input barrier. It must discard queued reports and pending
driver input atomically per device, identify the new generation on read,
and mark an incomplete report through synchronization. A timestamp alone
cannot distinguish a late harvest. A driver loss marker behind an earlier
read also cannot retract records already delivered.

A key or button held on two devices stays down until the last owner lets
go. A cancelled grab sends pointer leave and forgets its delivered buttons.
Only a matching press in the current grab permits a release, even when
a different device still holds a button from the previous grab. Keyboard loss
renews focus, cancels repeat and keeps modifiers held by other keyboards.

## Processes

```
 kernel seat0 UAPI (both personalities)
   /dev/seat0, /dev/displayN, /dev/input/eventN
        |
 compositor  (static musl, Linux)     apps/compositor
   sessions, OKCOMP1 (sessiond), OKSEAT1 (seatd), ok_shell_v1
   seat backend (backend_seat0.c): lease, dumb buffer, present + vblank, input
   libwayland-server, pixman, libxkbcommon, FreeType, xdg-shell, xdg-decoration
        |  /run/wayland/greeter, /run/wayland/session-N
 clients     (static musl, Linux)     the greeter, the desktop, applications
                                      apps/wlprobe, wlgrow, wlshell, and
                                      tests/compositor/text_client.c (test clients)
```

Without arguments the compositor is the session mode described below. Any of
`--runtime-dir`, `--socket`, `--exit-with-client` or `-- CLIENT` selects the
gates' mode instead, which takes the lease directly:
`compositor [OPTIONS] [-- CLIENT ARGS...]` compiles its keymap from the
xkeyboard-config tree (`--xkb-root`, default `/usr/share/X11/xkb`) before it
takes the lease, opens the first display (or `--display NAME`) and every
input device, creates `/run/wayland/wayland-0` (`--runtime-dir`,
`--socket`), starts CLIENT with `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR`, and
with `--exit-with-client` ends once the client disconnected and its SIGCHLD
arrived through libwayland's signalfd source (3 s at most, a timerfd),
releasing the lease and returning the client's status. A lease revoked by
the rescue chord ends it with status 3. `--repeat RATE,DELAY` sets the key
repeat clients are told (default 25 per second after 400 ms).

The seat backend is chosen at link time (`apps/compositor/backend.h`):
`backend_seat0.c` in the distribution, `tests/compositor/backend_fake.c` (an
in-memory display and scripted input) in the hosted model test.

## Live output changes

On acquisition and `MODE_CHANGED`, the seat backend reads the active mode
again. It prepares a new mapped buffer and both pixman images before
releasing the previous ones. A failed allocation requests the previous
mode or, at startup, tries smaller modes in order. The compositor cancels
the old vblank wait and carries frame callbacks to the next full repaint.

Every bound `wl_output` receives the current mode and (since version 2)
`done`. All sessions, including the greeter and hidden sessions, get new
layer sizes and positions. The panel reserves its edge again. Maximized
windows follow the usable area. Restoring one clamps its saved position to
the current usable area, keeping its title bar in reach. Until the client
commits, layout constrains that destination separately from the old picture.
The pointer follows the new proportions. Absolute samples stay in device
units until SYN_REPORT, including across a resize.

The hosted repaint model switches modes during pending presents, with
three clients, lock changes, full-width panels and a tablet report split
by the switch. It compares partial and full repaints at the new size.

The private `ok_display_v1` global lists the backend modes. A bound client
receives the latest host suggestion, checked once per second. The Wayland
desktop offers this size without overriding a manual choice. Only a client
of the visible, unlocked user session (or local test session) may request
a trial. The compositor owns a single 15-second monotonic deadline. Only
that request object can keep the mode. Losing the object, locking, switching
sessions or suspending the lease cancels it. Suspension drops confirmation
authority immediately and defers the return until reacquisition. No mode
ioctl runs on DISABLE. A busy device delays recovery by one second. Other
failures retry after 10, 20, 40 and at most 60 seconds. If mapping fails
after the switch, the seat retains the prior mapping and blocks presentation
until it has a matching mode and buffer. No second trial may start during
recovery.
The holder checks the deadline again on Keep, even with a busy event loop.

Before switching, the compositor records the previous dimensions in
`display-previous` in its session directory (local mode uses the runtime
directory). The lease holder closes a temporary file and renames it
before changing the display. An existing, unreadable or malformed record
blocks new trials. A replacement compositor
restores this size before considering any machine preference. Successful
rollback or Keep removes the record.

On Keep, the compositor uses okgui's durable replacement for
`/var/display/size` and reports a save failure separately from a mode failure.
On acquisition it accepts only a complete `WIDTHxHEIGHT` line matching a
listed mode. An absent, malformed or unavailable choice leaves the boot
mode in use. Trial state never goes into the machine file.

## Sessions

[DESKTOP_CONTRACT](plans/DESKTOP_CONTRACT.md) has the interfaces. Started by
PID1 as the user `display` with no arguments, the compositor compiles the
keymap, opens the devices (no lease yet), makes sure that `/run/wayland` is
its own (by `fchmod`, which only the owner may do: the kernel does not `stat`
RAM filesystem nodes for Linux programs), listens on `/run/wayland/control`,
and connects to `seatd`. The control socket can serve sessiond while the seat
is pending. The compositor announces readiness and writes `R` to
`OK_SERVICE_READY_FD` only after a nonzero lease generation and its first
completed presentation. The first frame may be the background.
Every lease, change of shown session and LOCK starts a new picture. A
pending watchdog gets a fresh second. Only a frame composed afterwards
can confirm the picture. Every missed vblank forces a full repaint, even
when the lock background has no frame callbacks.

If platform reclaim delays activation, PRESENT can return `EBUSY` with
the lease still valid. The compositor keeps the lease and frame callbacks
and retries a full repaint every 25 ms for up to one second. Only a
submitted frame starts the vblank watchdog. Suspension and revocation
cancel the retry. At expiry the compositor releases the lease and reports
`ACQUIRE-FAILED` to seatd. If RELEASE detects a rescue chord at expiry,
the compositor reports only `REVOKED`. Without a broker it exits with status 1.

While registered without a grant it sends `W` every five seconds to extend
startup without declaring readiness. Tests that type into the greeter
must also wait for its focus. Options:
`--session-dir`, `--seatd PATH|none`, `--control-uid`, `--idle-period`
(seconds, 60) and `--trace`. Input, frame and content tracing requires
both this option and the [root-owned report marker](DESKTOP_APPS.md#markers-and-the-reference-renderer).
Without the marker the compositor hides client titles and application IDs.
It hides key codes, symbols and modifiers for the greeter, Settings and
Terminal, including releases after focus moves.

- `session.c`: a session is one socket and everything its clients own:
  windows, layers, the focus, the task list, the clipboard. The peer's
  `SO_PEERCRED` uid is checked at accept, before a request is read. Exactly
  one session is *shown*, or none; `comp_session_update_shown` alone decides:
  nothing without the lease, the active user session once it mapped a surface
  and while it is unlocked, the greeter otherwise. Composition, hit testing,
  focus, input and frame callbacks look at the shown session only, so a
  locked session cannot be drawn or typed into by a forgotten check. A client
  gets the release of a key only if it got the press. The idle timer runs
  only while the active user session is shown. Showing it again starts a
  fresh idle period.
- `control.c`: OKCOMP1. `LOCK` hides the session and answers when a frame
  composed afterwards was presented (never for one already on its way, and
  not for a lost vblank); without the lease it answers at once. Losing the
  connection drops replies and events and nothing else.
- `seat_client.c`: OKSEAT1. The lease is taken on `ENABLE` and given back
  inside `DISABLE`'s handler. The first completed frame confirms the grant.
  A failed automatic grant backs off for 1, 2, 4 and then 8 seconds.
  A failed explicit switch needs another switch. Sessions and
  sockets stay open. Every lease ends in one function: EACCES on release
  means the rescue chord was first and reports `REVOKED` before anything else
  about the grant. Other release errors force exit without acknowledging
  `DISABLED`.
  The nodes leave the event loop with the lease (they poll as errors without
  it). A lost `seatd` releases the lease, and the client reconnects every 500 ms.
  Ctrl+Alt+Backspace revokes the lease in the kernel: the compositor stays,
  reports `REVOKED grant=G` even before the first frame and leaves the seat free.
  Before readiness it sends PID1 `W` every 5 s while waiting under the hold
  and on retirement of a grant. Only a completed frame permits `R`.
  `seatctl revoke` and then `seatctl switch ID` give it the seat again.
- `shell.c`: `ok_shell_v1`. `window.c` keeps toplevels inside the exclusive
  zones: new ones open centred there, maximized ones fill the area and follow
  it when a panel appears.

`tests/compositor/hosted_session.py` runs a greeter and a session leader on
the hosted compositor without a guest (its header has the commands).

## Rendering

The event loop flushes queued client messages before composing or
presenting. A slow present can then overlap client input handling.
Wayland still handles blocked writes through its event loop.

Every commit copies only the damaged part of the client's buffer (all of it
when its size changes) into the surface's image, so the client gets
`wl_buffer.release` at once, and adds that part at the surface's position to
the output damage; mapping, unmapping, moving, restacking and focus changes
add the window's outer box. Resizing damages both outer boxes, including
the old title bar, border and shadow even if the origin stays fixed.
Changing format or maximizing also invalidates the shadow.
Even with tracing, greeter frames produce no content, damage or scene
digests. A repaint composes an offscreen scene image
inside the damage only: the background colour, then the shown session's
background layer, its toplevels and popups bottom to top (hard shadow,
server-side frame, subsurfaces below, itself, subsurfaces above), and the
panel, overlay and lock layers. A reverse pass removes the area covered by
each XRGB image from lower images, frames, shadows and the background.
ARGB images keep their underlay. If coverage, a clip or any part of a frame
or shadow has no memory, the compositor repaints bottom up with one clip for
the original damage. If that fails too, or the scanout clip, the compositor
retains damage and callbacks for a timed retry. No presentation or lock acknowledgement is
issued for the incomplete frame. The compositor copies damaged scene
pixels to the leased dumb buffer. It restores the cursor's old and new
rectangles clipped to the output, even for extreme client hotspots.
It blends the cursor when its shape, position or visibility
changes or when scene damage touches it:
a software cursor plane, so the scene (and the digests the gate compares)
never contain the cursor. The frame is presented with a vblank event; frame
callbacks of the commits it shows complete at that vblank, and the next
repaint waits for it (a 1 s timerfd watchdog recovers a lost vblank).
A retiring display or outstanding GPU command can return `EAGAIN` on
`PRESENT`. Busy activation (`EBUSY`) gets the same treatment.
The compositor keeps damage and callbacks and retries after 25 ms,
doubling up to 1 s. The timer delays repaint while the event loop continues
to serve clients and the seat. Only an accepted frame advances the serial,
records content and starts the vblank watchdog. Suspension cancels the retry.

One second of continuous busy activation returns the lease. A pending GPU
completion (`EAGAIN`) has no such deadline. The compositor reports the
expired grant to seatd and keeps the sessions for the next grant.
Without a broker, activation expiry ends the compositor with status 1.

What damage must cover is checked by comparison:
`tests/compositor/repaint_tests.c` runs the compositor and random clients in
one process and compares the output after a repaint of the damage with a
repaint of everything. `tests/compositor/run_host_tests.py` runs a fixed set
of seeds; `--seeds N` runs more. After a change of what a window shows, run
some hundreds.

## Compositor

`apps/compositor` (C, static musl): one output, software composition with
pixman.

| Global | Version | State |
| --- | --- | --- |
| `wl_compositor` | 5 | surfaces with attach, damage and damage_buffer (both tracked), frame callbacks, commit; committed input regions including synchronized children; buffer scale 1 and the normal transform only |
| `wl_subcompositor` | 1 | subsurfaces with position, place_above/below, synchronized (state cached until the parent commits, or until its own first commit that is no longer synchronized) and desynchronized modes |
| `wl_shm` | 1 | libwayland's, ARGB8888 and XRGB8888 up to 16,384 pixels on each axis; sealed or unsealed pools, grown with `wl_shm_pool.resize` |
| `wl_output` | 3 | the leased display's mode |
| `wl_seat` | 5 | keyboard (XKB keymap, modifiers from the seat's xkb_state, repeat info) and pointer (cursor surfaces); no touch |
| `wl_data_device_manager` | 3 | the clipboard selection (below); a drag is refused by cancelling its source |
| `zwp_text_input_manager_v3` | 1 | text fields of applications (below) |
| `zwp_input_method_manager_v2`, `zwp_virtual_keyboard_manager_v1` | 1 | the session's input-method engine (below) |
| `xdg_wm_base` | 1 | toplevels (centred in the usable area, stacked, click to focus and raise, `activated`, `resizing` and `maximized` states, minimum and maximum sizes for interactive resizes, `move`/`resize` from every edge on a button press, `set_minimized`; fullscreen is answered with a configure without the state) and popups placed by `xdg_positioner` (anchor, gravity, offset; slide adjustment onto the output), dismissed by a click outside |
| `zxdg_decoration_manager_v1` | 1 | server-side frames by default for clients that bind it, drawn from `lib/gui/theme.h` like okgui's own: a 32-pixel title bar with the cinnabar focus line, a 2-pixel ink border, minimize and close boxes, a hard shadow. The title bar moves the window; its border and the 6 pixels outside it resize. The title is drawn with FreeType from the desktop's fonts (`--font-dir`, default `/usr/share/fonts/okgui`; without them the bar is empty), character by character: Latin and GB 2312, no shaping |
| `ok_shell_v1` | 1 | layer surfaces, exclusive zones and the task list (private: `protocols/ok-shell-v1.xml`) |

The compositor requests 64 records per read. The kernel can refill its
64-record temporary buffer within a larger read, up to the 512-record
queue capacity. A dispatch makes at most nine reads so other devices and
display events get a turn.
Only a batch with non-SYN input after the last loss marker refreshes the
idle clock, once per batch. Event times and unfinished pointer frames
survive batch boundaries.
When the shown session changes, each device with an unfinished pointer
report discards that report through its next SYN_REPORT.
The new session starts without held keys, modifiers, buttons or grabs.
Releases from an earlier picture reach no client.

Keyboard: the keymap is `evdev+aliases(qwerty)` keycodes, the complete types
and compat, and `pc+us+inet(evdev)` symbols, compiled by libxkbcommon from
explicit components (no rules files: xkeyboard-config generates them at
install, and they are not staged) and sent to every keyboard as a memfd.
The staged symbol files retain only `pc(pc105)`, `us(basic)`, `inet(evdev)`,
`srvr_ctrl(fkey2vt)`, `keypad(x11)` and `keypad(operators)`. The full upstream
archive also contains layouts with their own terms. See
[`ports/xkeyboard-config/NOTICES`](../ports/xkeyboard-config/NOTICES).

The seat records which devices hold each key or button. The first press
and last release reach the merged seat. Suspension clears ownership, so a
release from a device whose press was discarded during lease acquisition
cannot release another keyboard's modifier or end another pointer's drag.
The seat0 backend checks each node's `OK_INPUT_IOC_GET_INFO` dropped-record
counter, first at every lease acquisition and then on input
(`apps/compositor/input_dispatch.h`). A change, or a driver's
`SYN/OS_INPUT_SYN_DROPPED` (`drivers/input/loss.h`) in the records, is a loss.
It discards that node's partial frame and gives up its codes that have no other
owner: a key is released, and a button's press is cancelled. The client gets
`wl_pointer.leave` and then an enter without a button, never a release, so that
a lost release cannot act as a click; a window drag ends where it is. A drag
also ends on loss of the device whose press started it, even if it has
already released the button and another device still holds it.
The remaining release does nothing, and the old
serial cannot start a new drag. Losing a different device holding another
button leaves the initiating device's drag alone.
A batch read while the counter changed is discarded, because the loss could have
happened before or after the read, unless it holds the marker: then the
records behind the marker are whole, if the queue is not full.
The compositor ignores further events from that node through the
next SYN_REPORT. A surviving button could otherwise land at the position
from an earlier frame. Other devices continue normally.

Pointer: every pointing device moves the one pointer. Relative devices (mice)
add to it. An absolute device (virtio-tablet, usb-tablet) maps the range of its
ABS_X and ABS_Y axes, read with `OK_INPUT_IOC_GET_AXIS` when the device is
opened, onto the output: value v of [min, max] is the position
(v - min) * extent / (max - min + 1), so every pixel is reachable and
max lands inside the last one (`apps/compositor/pointer_frame.h`). A device whose ranges the kernel
does not tell is reported (`axis device=... state=unknown`) and its absolute
events are ignored. The USB driver waits for a valid X and Y together from
each new tablet before sending input. It then reports both coordinates with
every change, even if the first click involves no motion. At SYN_REPORT
the compositor applies each device's position first, then its buttons and
finally its wheel, whatever order the device sent them in. Relative deltas
saturate as they accumulate. Position and wheel scaling use 64 bits before
clamping to the signed 24.8 range. Clients see
ordinary `wl_pointer` events. Markers are listed in `apps/compositor/main.c`.

Test clients (patterns in `apps/wlprobe/pattern.h`):

- `wlprobe`: a sealed pool, server-side decorations; patterns A, B (on
  KEY_A) and C (on BTN_LEFT); then KEY_D (partial redraw of 40x24), KEY_P
  (a popup), KEY_S (a subsurface); it compiles the keymap, repeats held keys
  on a timerfd, sets a 16x16 cursor surface and redraws at configured sizes;
  KEY_ESC exits.
- `wlshell`: flat layer surfaces and toplevels, the task list and every event
  it gets, driven by lines on stdin; `wlshell --driver` stands in for
  `sessiond` in the guest gate.
- `wlgrow`: an ordinary memfd (no `MFD_ALLOW_SEALING`, no seals) that grows
  with `ftruncate` and `wl_shm_pool.resize` by one buffer per KEY_SPACE, the
  third time to a size that is no multiple of the page; patterns D, E and F
  in buffers of the grown parts; exits on KEY_ESC.

## Ports

| Port | Version | Archive SHA-256 | Independent check | Build |
| --- | --- | --- | --- | --- |
| `wayland` | 1.26.0 | `64176eaa46e4969903e286f8e5ef8331affc17fdf03ac9b58381d2b23162b7a3` | SHA-512 equals Alpine aports `main/wayland` | libwayland-server, libwayland-client, host wayland-scanner (expat) |
| `wayland-protocols` | 1.50 | `4460c20cfcf68b994a5ee206ed15fc19ad312f16c96075186e83b0e3f4aa48a5` | SHA-512 equals Alpine aports `main/wayland-protocols` | `stable/xdg-shell/xdg-shell.xml`, `unstable/xdg-decoration/xdg-decoration-unstable-v1.xml` |
| `pixman` | 0.46.4 | `d09c44ebc3bd5bee7021c79f922fe8fb2fb57f7320f55e97ff9914d2346a591c` | SHA-512 equals upstream `pixman-0.46.4.tar.gz.sha512` | libpixman-1, generic C paths only |
| `libxkbcommon` | 1.7.0 | `65782f0a10a4b455af9c6baab7040e2f537520caa2ec2092805cdfd36863b247` | SHA-512 equals Alpine aports 3.21 `main/libxkbcommon` | libxkbcommon (keymap compiler and state; no X11, registry or tools) |
| `xkeyboard-config` | 2.43 | `460cd2fd1e880a6f223951a6cbafb67a99569f7556360151e49b43e4e60601e9` | SHA-512 equals Alpine aports 3.21 `main/xkeyboard-config` (same GitLab archive) | data: the 27 files the keymap includes, staged at `share/X11/xkb` |
| `freetype` | 2.14.3 | the pin in `ports/freetype/port.json` | see [DESKTOP_APPS](DESKTOP_APPS.md) | libfreetype for window titles (`tools/freetype_sources.py`, as the toolkit builds it) |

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
libxkbcommon's xkbcomp grammar is generated with the host bison (its version
is recorded in the manifest), as wayland-scanner generates the protocol C;
the build stages the xkeyboard-config files the keymap includes and the
fixture packages them at `/usr/share/X11/xkb` (the boot archive holds 128
nodes, so the subset is exactly what libxkbcommon opened compiling the
keymap against the whole tree).

One libwayland patch remains (`ports/wayland/patches`): `connection.c`
invokes listeners without libffi -- every Wayland argument is a 32-bit
integer or a pointer, passed as sign-extended `intptr_t` words, which is the
calling convention of all ten profiles for such arguments. One libxkbcommon
patch (`ports/libxkbcommon/patches`) accepts an include directory whose
`stat()` the kernel reports unsupported but which opens as a directory
(ObfuscationKernel refuses Linux stat of boot-archive nodes, which carry no
timestamps); libxkbcommon is built without `HAVE_MMAP`, so it reads keymap
files with stdio and never `fstat`s them. pixman's
configuration omits `TOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR`: the
freestanding `*-elf` GCCs put constructors in `.ctors`, which musl's startup
never runs, and pixman then chooses its implementation lazily.

## Kernel interfaces used

The compositor needs, from the Linux personality: the seat0 ioctls, display
`mmap` and `read`, input `read` and `poll` of those nodes; `epoll_create1`,
`epoll_ctl`, `epoll_pwait`/`epoll_wait` (libwayland-server's event loop),
`eventfd2` (`wl_display`), `timerfd_create`/`timerfd_settime` (libwayland's
timer sources: the present watchdog, the reap timeout), `signalfd4` (its
SIGCHLD source), `flock` (the socket lock file), `mremap` (wl_shm pool
growth), AF_UNIX `bind`/`connect` with the address length excluding the NUL,
`sendmsg`/`recvmsg` with `SCM_RIGHTS`, `getsockopt(SO_PEERCRED)`, memfds
that are created without sealing, resized and mapped unsealed, and
`faccessat2` with `AT_EACCESS` (libxkbcommon's include check). Clients add
`timerfd` (key repeat), `poll`, and `MAP_PRIVATE` mappings of the keymap
memfd (a snapshot in the kernel). These are kernel `feat/linux-desktop-abi`
and `feat/linux-desktop-abi-2` (module ABI 90, UAPI 0.17.0; validated at
88 before the restack); against a kernel without them the compositor stops at
`OK_COMPOSITOR fail=acquire` (no seat0 for the Linux personality). No
fallback is kept: the OS branches merge with the kernel branches.

Kernel limits the stack lives with (`desktop-abi.md`, "Not implemented"):
Linux `stat`/`fstat` of boot-archive nodes is `EOPNOTSUPP` (hence the
libxkbcommon patch and configuration), signalfd readiness is re-checked
every 10 ms, a memfd shrink that would drop a mapped page is refused, and
flagged `sendto`/`recvfrom` move at most a pipe's capacity per call.

## Tests

- Model (scope=model, no guest): `tests/tools/test_compositor_tools.py`
  (artifact-test discovery: build configuration, admission of programs and
  staged keymap files, port pins, the harness's digest, frame and screendump
  checks) and `tests/compositor/run_host_tests.py`
  (`xmake compositor-host-test`): the compositor with the in-memory seat,
  wlprobe and wlgrow built with the host compiler from the same pinned
  sources -- scripted input, frame dumps, the feature sequence below, the
  growing unsealed pool with two refused presents, a revocation -- and,
  given `--musl-x86_64`, the
  cross-built static musl x86_64 clients against it; once more with ASan,
  UBSan and LeakSanitizer (any report but pixman's known signed shift fails
  the run). The session mode runs there against a fake `sessiond`
  (`scripts/compositor_session.py`: greeter, peers of a wrong uid, forbidden
  layers, task list, overlay, lock, a lost control connection, two sessions,
  END's grace, idle time) and a scripted `seatd` (late start, a key held at
  DISABLE, a busy seat, the rescue chord, a new `seatd`, malformed input),
  and with no descriptors left.
- Guest (scope=hardware, QEMU devices): `scripts/test_compositor.py` boots the
  compositor fixture (`xmake compositor-fixture-image`, the distribution image
  whose boot archive also carries `/bin/compositor`, `/bin/wlprobe`,
  `/bin/wlgrow`, `/usr/share/X11/xkb` and its own `/etc/gui-reports`) with a virtio-gpu and a seat
  keyboard and mouse bound to its console and runs two sessions on the
  serial shell: wlprobe (patterns A, B, C with KEY_A, pointer motion and
  BTN_LEFT, then the features) and wlgrow (patterns D, E, F in a pool grown
  twice). For every pattern the client's digest equals the pattern's and the
  compositor's content digest of the window in a presented frame, and the QMP
  screendump shows it with its title bar. The features
  (`scripts/compositor_features.py`, shared with the hosted test): the keymap
  the compositor sent is the one wlprobe compiled (size and digest; KEY_A is
  XKB_KEY_a, Shift+A XKB_KEY_A), a held KEY_W repeats at least five times on
  wlprobe's timerfd, the cursor image is wlprobe's cursor surface, the
  decoration is server-side, KEY_D's frame recomposes exactly the 40x24
  rectangle with the client's digest, the popup lands where its positioner
  puts it with its content, the subsurface lands at its position with its
  content, a title-bar drag moves the window by the drag and a corner drag
  resizes it through a configure round trip to the client's redraw. Both
  sessions end with exit status 0, the client reaped through the signalfd
  SIGCHLD source, and the lease released.

- Guest, session mode (scope=hardware): `scripts/test_compositor_session.py`
  puts the programs and a service manifest into the ext4 root: PID1 starts
  `seatd` and the compositor (user 71, no arguments, notify readiness), then
  the same scenario runs with real uids (greeter 72, users 1000 and 1001) and
  QMP input and screendumps, and the seat is revoked, switched, taken by the
  rescue chord and lost with a restarted `seatd`, under a locked session.
  `sessiond` is played by `wlshell --driver` here.

```sh
python3 tools/ports.py fetch --name wayland --dir ARCHIVES  # also wayland-protocols, pixman, libxkbcommon, xkeyboard-config, freetype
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
xmake -y -b rootfs-ext4
python3 scripts/test_compositor_session.py --arch A --qemu QEMU \
    --kernel build/A/debug/fixtures/compositor/distro/kernel.bin \
    --rootfs build/A/debug/rootfs.ext4.img \
    --package build/A/debug/fixtures/compositor/package/root --out OUT3
xmake compositor-host-test --archives=ARCHIVES --output=OUT2 [--sanitize]
```

## Clipboard

`apps/compositor/data_device.c`. All state of one clipboard is a
`struct comp_selection`; each session owns one, chosen for a client by
`selection_of()` alone.

- Setting it needs the serial of a key, button or enter event the compositor
  sent to that client (its last 64 input serials) that is not older than the
  one that set the current selection. Otherwise the source is cancelled and
  the selection stays. A source is used once.
- It is offered to the client with the keyboard focus only: before
  `wl_keyboard.enter`, and when it changes. An offer dies when its source is
  replaced or gone, or its client loses the focus; receiving from a dead
  offer, or a type the source did not offer, gives end of file.
- While the owner lives, `receive` passes the client's descriptor to it.
  The compositor also requests the first supported plain text or PNG type
  on copy. It keeps up to 1 MiB for the session and offers that type again
  when the owner exits. The compositor accepts EOF only while the owner's
  Wayland connection is open, so a disconnect during copying discards the
  partial item. Empty, timed-out and oversized copies also have no fallback.
  Up to eight pastes share the saved bytes. Each has its own offset and
  a further request at the limit receives EOF. The snapshot and each paste
  use nonblocking pipes with independent five-second deadlines. Replacing
  or clearing the selection ends all transfers and drops the old bytes.
- `comp_selection_withhold()` hides it while the session is locked: existing
  offers die, none is made, and a client cannot set a new one.
- `start_drag` cancels its source at once: an aborted drag for the client.

An input region change updates focus under a stationary pointer. An
ungrabbed press checks focus again. A transparent interior passes through
even when the window has server decorations.

The pointer has an implicit grab: from a press to the last release the
surface that got the press keeps the pointer, so a text selection may leave
its window.

## Text input and the input method

`apps/compositor/text_input.c` (applications) and `input_method.c` (the
engine); the contract is in `docs/plans/DESKTOP_CONTRACT.md`. The engine's
XML comes from wlroots 0.18.2 (MIT), unmodified, in `protocols/`;
`tools/build_compositor.py` checks each file against `protocols/pins.json`.

- The text-input focus is the keyboard focus. The active text input is the
  enabled one of the focused surface, unless its purpose is `password` or
  `pin` or its hints hold `hidden_text` or `sensitive_data`: then the engine
  is not told and the keys go to the application.
- One engine per session. While a text input is active its keyboard grab gets
  the keys; the release of a key goes where its press went, to the engine
  first when it gave the press back. The grab hears of modifiers only while a
  text input is active, and no key, release or modifier of the lock screen
  ever: `tests/compositor/hosted_lock_input.py` and
  `scripts/test_input_method_lock.py` lock a session with a composition in
  the grab, then with a hostile engine. When the focus moves while the engine
  still has keys to give back, later keys wait for its acknowledgement (an
  empty commit), at most a second (`input_method=late`). The keys it does
  not use come back through its virtual keyboard; no other client may create
  one. When the engine exits, its preedit is withdrawn and the keys go to the
  application again. The hold keeps device identity until ownership and XKB
  advance together. Loss cancels outstanding replies and only the affected
  keyboard's held transitions. Handover cancels the entire hold.
  While waiting for the deactivation acknowledgement the compositor routes
  fresh keys directly and ignores virtual keys, modifiers and edits.
  The acknowledgement refreshes the modifiers of a reactivated grab.
  An engine that hangs without exiting keeps the keys of
  active text fields until it is killed.
- An edit is dropped when its serial is older than the current activation, so
  text composed for one field never lands in the next.
- The candidate popup is drawn above the session's windows and shell surfaces
  and below the lock layer, under the caret or, at the lower edge, above it.
  Clicking it does not move the focus. A new activation discards the
  previous picture. Only a fresh buffer can map the popup again.
- Markers carry sizes and positions, never text.

## Next increments

1. Shared libraries once WT3.1 merges: libwayland-client, libwayland-server,
   pixman and libxkbcommon as shared objects.
2. The measured session used an SDK with 64 descriptors per process and
   64 process slots. Both limits depend on the SDK. The
   compositor uses 22 itself on a machine with 6 input devices (one per
   device), keeps eight free for what clients pass, and a client takes one
   (`ports/wayland` patch 0002; upstream takes two), so 34 clients fit there;
   one more is refused. With real programs the kernel's eight PTYs (one per
   terminal), the process limit and the memory of the buffers bound it sooner:
   thirty editors, file managers and terminals with 768 MiB gave 28 windows,
   the last two terminals had no PTY. The kernel queues up to 16 connections,
   and a client that connects meanwhile waits for its turn in `connect`, as on
   Linux. The `closed` event is not used: there is one output and it does not
   go away.
3. Compositor breadth: input regions, drag and drop, touch, `wl_output` hot plug and several
   displays, mode selection, cursor themes, and `zwp_linux_dmabuf` only if a
   GPU path appears.
4. Kernel follow-ups: Linux stat of boot-archive nodes, a signal-enqueue wake
   for signalfd, and a memfd shrink while mapped (with a file-fault path).
