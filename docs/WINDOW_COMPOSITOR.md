# The window compositor

`/bin/window-compositor` puts the kernel's windows on the screen. It is step 3 of
[NATIVE_WINDOWS](plans/NATIVE_WINDOWS.md). The kernel's window service holds the
windows, their order, the focus, the input and the lock (ObfuscationKernel
`docs/modules/window-service.md`); this program draws what the service names and
owns the screen size. Native images use this compositor. Wayland images
use the [Wayland compositor](COMPOSITOR.md).

```
window-compositor [--display NAME] [--fonts DIRECTORY] [--user-desktop ID UID] [--trace]
```

It needs the seat lease, so it runs as the display user or root. It ends when the
lease is taken away, including during startup. A refused compositor role
(`EPERM` at `CONNECT` after acquisition) or an ended connection (`ENXIO` at
`CONNECT`, `SET_SCREEN` or `GET_SCENE`) takes the same successful exit path.
A later compositor finds every window where it was.

## Screenshots

The native compositor alone has the composed canvas. While a registered
user desktop is shown, it listens on `/run/wayland/screenshot` with a
private socket. It accepts only uid 0 with the PID of the connected
`display-users` manager. Sessiond checks the display peer, the shown
desktop, its owner, shell and lock state. Only the designated shell's
private launch stream can ask it to start the exact installed `/bin/wlshot`
without arguments. Sessiond writes the desktop and uid, then passes the
connected descriptor to that child as the user. There is no general
screen-reading operation for applications.

The shell can select a mode on a Print press. Otherwise the chooser
requires a press in its focused, presented window. One mode byte requests
a fresh scene. After a successful PRESENT the compositor copies the canvas
or the visible focused window rectangle, including any overlaps and pointer.
It sends the dimensions and packed XRGB pixels once, nonblocking. A new
grant replaces the old one. An unused grant expires after two minutes.
A desktop change or lost registration closes the listener and drops
outstanding transfers, including requests waiting through a delay.

Window interface v3 sends key events to the focused connection. Neither
the manager nor the compositor receives a global Print event. The shell
and Screenshot can act directly on their own key events. A request from
a focused application opens a shell prompt for the selected mode. It
takes a fresh press after presentation to launch Screenshot. A client
claim alone cannot authorise a capture.

## Window previews and sizing

A shell overlay requests a preview with the layer title
`okgui-preview-ID-ZONE`. Only a 301 by 215 shell layer with a matching
title serial participates. The compositor samples the current toplevel
picture with that ID from the same scene. It fits the picture inside
the frame without stretching it and updates the preview when its source
changes. No pixels are returned to the shell or kept from an old desktop.

Super+Left and Right request half the work area. Add Shift for the upper
quarters or Alt for the lower quarters. Super+Up maximises and Super+Down
restores. Native clients temporarily set equal size limits, respecting
their minimum and buffer budget, then release the limits. The compositor
outlines the requested zone. During a framed move, the outer six pixels
of the left, right and top edges and the four corners select a guide.
Window v3 keeps toplevel origins in the service. `REPOSITION` is for
popups. A scene contains the move cursor and pointer position but no
authoritative drop event. Edge dragging shows a guide only. The size
shortcuts cannot guarantee the requested origin. Drawing a window at a
different origin would leave input and frame hit testing behind.

## Outputs

Without `--display`, the compositor tries the remaining display devices
at lease acquisition. Each mapped output mirrors the primary scene at
its own active mode, with aspect-preserving nearest-neighbour scaling.
A new mapping redraws the whole mirror and bars. Later updates resample
damaged spans. Mode changes replace the mapping. The primary vblank
alone completes a window frame. A failed secondary present keeps full
damage for retry. The poll loop consumes the mirror deadline when it
requests a repaint. If a missing picture prevents presentation, its
mapping backoff determines when to try again. The mirror still needs a
full redraw. A mode change clears the previous mapping's retry state.
An explicit display selects only that device.

The display interface exposes up to four devices. The window interface
exposes one logical work area and reserves the layer output and scale
fields. Independent monitor placement, per-monitor scaling and moving a
window between logical outputs need service support. Settings changes
the primary size using the existing trial and rollback protocol.

## Mode changes

The lease holder first checks for an interrupted trial in
`/run/wayland/display-previous`, then for a confirmed machine choice in
`/var/display/size`. Both use the same listed dimensions as the Wayland
compositor. A failed startup mapping tries the boot mode and smaller modes.
On virtio-gpu0 the compositor refreshes a stale host suggestion when
Settings connects and checks once a second while a display client is
connected. This never overrides the chosen size. On a switch or a `MODE_CHANGED`
event, it checks the actual active mode, maps a replacement before dropping
the old buffer, and calls `SET_SCREEN` again. This lets the window service
clamp the pointer, scale tablets, move windows back into reach and resize
maximized windows across desktops. If mapping fails it requests the old
mode again. A late GPU answer delays this request and the next frame.
If the old mode is unavailable, it walks down the list of smaller modes
just as at startup. The next scene repaints the entire new canvas. An
interrupted present gets no frame acknowledgement from a stale vblank.

## Settings

The compositor uses the shown desktop number and a separate owner
registration from the session manager.
It opens the control sockets even at the greeter. Without a registered
owner it applies the machine preference but refuses Settings connections.
The fixture can still supply `--user-desktop ID UID` at startup.

### Session service contract

Before starting the compositor, prepare `/run/wayland` (71:71, mode 0711)
and `/var/display` (71:71, mode 0700). Preserve `display-previous` across
restarts. The native session service must keep one Unix stream connection
to `/run/wayland/display-users`. The compositor checks `SO_PEERCRED` at
accept and admits only uid 0. Keep this descriptor private and close it
on exec. The first connection replaces any command-line assignments.

Send one 12-byte record at a time, three native-endian `uint32_t` values
in the order **operation, desktop number, owner uid**. The compositor
returns one binary byte per complete record, 1 for success or 0 for refusal.

| Operation | When to send |
| --- | --- |
| 1 | After `CREATE_DESKTOP` for a user, send the returned number and that user's uid. Wait for success before starting user programs with `OK_DESKTOP` set to the decimal number. |
| 2 | When ending the desktop, send the same number and uid. Wait for success before discarding the assignment. |

Never register the greeter. A zero desktop number, uid `UINT32_MAX`,
unknown operation or conflicting owner is refused. Repeating a registration
with the same uid succeeds. Revocation requires both fields to match.
It closes that desktop's Settings connections and cancels its trial,
including a queued Keep. A lost manager connection revokes all assignments.
The native manager closes this connection on lock and registers the
shown user again after unlock or a restart. Hiding a desktop ends its
trial. The Wayland session has its own control protocol.

### Settings clients

Native Settings watches `/run/wayland/display`, a Unix stream socket.
The compositor binds the connection to the shown desktop and the
`SO_PEERCRED` uid, then checks both against a fresh scene before changing
or keeping a size. Up to eight clients can
subscribe. Each request is one byte (index 0–7, Keep 8, Revert 9). Each
reply is a full `gui_display_reply` snapshot in native byte order
(`lib/gui/display_client.h`). A client that stops reading loses its
connection. The same `gui_display` callbacks drive the Settings page on
both desktops.

Only the requesting connection may confirm a trial, within 15 seconds.
Disconnect, timeout or a different desktop (including lock) restores the
previous dimensions. Lease loss leaves the record for the next compositor.
The countdown runs even when a frame is waiting. A busy device delays
restoration by one second. Other refusals of `SET_MODE` delay the retry
by 10 seconds, doubling up to 60 seconds. The seat keeps the recovery
record through mapping failures and refuses a second trial until the
return is complete. Both compositors use the trial in
`apps/seat/display_size.h`. Keep reports a failed durable save separately.

## A frame

1. `SCENE` on `/dev/windows` says that something changed. The compositor
   services the display first and reads at most one scene event per poll. While
   a present waits for vblank, it still handles display events, trial deadlines
   and disconnects. Scene changes gather into one notification.
2. `GET_SCENE` gives the visible windows from the bottom up, the pointer and what
   changed in each picture. The compositor asks for eight entries at first and
   grows its scratch array on `ENOSPC`, doubling up to the desktop limit.
   On allocation failure or kernel `ENOMEM` it releases the larger array,
   keeps the last composed image and retries from eight entries after 25 ms,
   doubling the delay up to 1 s. Scene changes coalesce during the wait.
   Lease loss still ends the compositor. After a successful request it
   immediately unmaps pictures absent from the new scene, even when the same
   window has another of the same size.
3. Each new picture is mapped read only at the offset supplied by the service.
   If mapping fails, no display or frame completion is submitted. The
   compositor keeps full damage and retries after 25 ms, doubling
   the delay up to 1 s. The earliest retry wakes an idle compositor to take a
   fresh scene. New scenes, including a lock, never wait for a mapping retry. A picture
   leaving the scene loses its retry along with its place in the cache.
4. `difference()` compares the scene with the last accepted one. It accounts for
   windows that came, went, moved, changed size, order or focus, new titles,
   the pointer and the programs' own damage. Changes to a missing picture
   wait for recovery, which redraws the whole window. Opaque pictures above
   a changed region hide the covered parts until exposure. The result is
   bounded to 24 rectangles, with extra painting allowed on overflow.
   For moves, the old and new extents are clipped against their own
   occluders. Overlapping damage can split into exposed strips instead of
   painting the bounding box. Hard shadows reuse cached corner coverage
   masks at the theme radii.
5. `compose()` divides each rectangle into visible parts. Each starts at
   the highest opaque picture covering it or at the background. Alpha
   pictures leave what is below them visible. With more than 24 pieces to
   track, the remaining work can fall back to bottom-up drawing.
6. The compositor presents the buffer and answers its vblank with `FRAME_DONE`,
   even for an unchanged scene. Only the exact vblank sequence completes
   the accepted scene. A failed scene copy forces a full repaint. A window
   FRAME paces drawing and does not prove visibility or physical scanout.


With `--trace`, each accepted frame emits `OK_WINDOW_PIXELS`.
`composed` counts the destination pixels visited by the visible pieces.
`copied` counts opaque picture copies, preview samples and mirror samples.
`scanout` counts full output extents submitted successfully. The display
present interface has no damage argument. Alpha blending and decorations
are part of composition. See the [hosted pixel counts](qualification/NATIVE_DESKTOP.md#hosted-pixel-model) for the workloads and limits.

On the version 3 connection every display `PRESENT` carries the serial returned
by the corresponding `GET_SCENE`.

If `PRESENT` returns `EAGAIN` or `EBUSY`, the compositor waits 25 ms, doubling up to
1 s, then gets a fresh scene. Each `GET_SCENE` consumes its picture damage.
The compositor keeps every rectangle it overwrote and repaints their union
with the new damage. The first frame and desktop switches cover the entire
display. A refusal advances no frame or trace, waits for no vblank and sends
no `FRAME_DONE`. Acceptance clears the accumulated damage and the delay.
Activation `EBUSY` uses the same damage tracking and backoff. The first
busy response starts a one-second deadline. Acceptance clears it. On
expiry the compositor releases its direct seat lease and ends.
Revocation ends the wait, and `EACCES` on display present ends the lease
immediately.

One second of continuous busy activation returns the lease. A pending GPU
completion (`EAGAIN`) has no such deadline.

The kernel copies the buffer synchronously during `PRESENT`, so the compositor
can reuse its one buffer as soon as the call returns. Tear-free scanout depends
on the display backend. A software vblank alone cannot prevent tearing.

The [Wayland bridge](../apps/wayland-bridge/README.md) submits ordinary
program pictures to the same service. It combines subsurfaces before
presentation. The scene requires no Wayland-specific drawing.

## Native client

The probe and the [native toolkit](DESKTOP_APPS.md#native-programs) use
`lib/gui/native.h` for each window, including popups. The client waits
for both a free buffer and the previous frame's completion. Changes accumulate
while either is missing. Each of the three buffers starts with a full paint
and keeps the regions it missed until reuse. A resize resets all three ages.
Only damage since the last accepted picture goes into `PRESENT`, up to 16
rectangles. An empty change list sends nothing. A refused client present
(`EAGAIN`, `EBUSY`, `ENOSPC` or `ENOMEM`) retains damage and retries after
25 ms, doubling to 1 s. Six consecutive memory refusals suspend
timed retries until a new configure, release or application redraw.
After `EAGAIN` the client reuses the painted buffer without drawing
unchanged pixels again. An `EBUSY` buffer waits for `BUFFER_RELEASED`.

The kernel routes input and handles device loss. The client cancels a held
left button on `SYNC_LOST` across the connection, loss of focus or pointer
leave. A matching release outside the content also cancels immediately,
since the queued edge can precede the coalesced leave. Only an inside
release matching the press serial changes the probe's mark. The probe
requests a minimum content size of 51 × 35 so the whole 40 × 24 mark
fits at (10, 10) inside the border and every animation step has damage.
An unmatched release or cancellation schedules no drawing in the probe.
Toolkit widgets repaint a cancelled visible press without activating it.
The service releases held codes when a device disappears. A final key
release stops repeat even when marked cancelled. A button release flagged
`OK_WINDOW_RELEASE_CANCELLED` cancels the press in queue order.

## Drawing

The compositor omits the frame and title for a toplevel marked
`OK_WINDOW_SCENE_UNDECORATED`. Layers and popups have no frame.

Frames, shadows and colours come from `lib/gui/theme.h`. The frame's parts are
told to the kernel with `SET_SCREEN`, because it finds the title bar, the three
buttons (minimize, maximize, close) and the edges when the pointer is over them.
Titles use the toolkit's two fonts through FreeType, one glyph after another.
The first framed window with title space opens them. The display-ready
line reports the mode. A later `OK_WINDOW_COMPOSITOR fonts=N` records
the number of faces opened. A session showing only layers skips both files.
Without the fonts there are no titles. Invalid UTF-8 becomes U+FFFD. A failed
`GET_TITLE` is tried again in the next scene. Masks cover the space for text
in the window's title bar, including any part beyond the screen. Resizing
changes that space. A bar with no room for text needs no mask. A failed
allocation or glyph render is retried in the next scene. On an idle desktop
the compositor requests another scene after 25 ms, doubling up to 1 s on
repeated failures. When the mask becomes available, the title bar is redrawn
even if the title serial stayed the same. The pointer's ten shapes are drawn
in `cursors.hpp`.

The code is C++23 with the freestanding library headers, without exceptions,
without a heap of its own for frames, and without pixman: opaque and premultiplied
pictures, solid rectangles and rounded corners are all it draws.

## Build and tests

`xmake window-compositor-build` (`tools/build_window_compositor.py`) makes the
static musl programs for one profile. Before compiling, it uses
`tools/kernel_sdk.py` to check the SDK's architecture, mode, ABI, compiler and
artifact hashes. The display, input and window headers must all be in that
manifest. The build records the manifest's SHA-256 and binds the source,
build tools, compiler driver and linker script to the package. The compiler
maps build and SDK paths to stable names in the binaries. The fixture packager takes
the image's `--kernel-sdk`, validates it and requires the same manifest digest
before staging the programs for `window-compositor-fixture-image`. The output
must be separate from the inputs. The packager builds alongside the previous
package and replaces it only after the archive and manifest are complete.

The [application SDK runner](APP_SDK.md#run-test-and-debug) can use the
matching `stage/bin/window-probe` as part of a disposable development
image. Its `--app COMMAND [ARGS...]` mode starts a compositor and runs
the command on a fresh desktop as uid 1000, returning the program's exit
status. This fixture stays out of product images and application headers.

### Checks

- `scripts/test_window_compositor_model.py` runs 25 random sequences of 400
  steps that move, stack, resize, retitle and redraw windows with and without
  pictures. Composing only the damage must give the same pixels as drawing the
  whole scene anew. A scripted clock and devices exercise vblank, scene
  notifications, scene growth and allocation failures, startup lease loss,
  refused presents, title recovery, mapping retries, replacement and a switch
  to the greeter. Fifty mode switches interrupt pending presents, including
  a mapping failure that must restore the previous mode and a refused
  restore that steps down. The model exercises startup choices, timeout,
  lock, confirmation, client loss and delayed restoration. Scripted peer
  credentials cover manager admission, a split registration, a wrong uid,
  revocation racing Keep and loss of the manager. Another switch
  must repaint even when the simultaneous scene notification goes stale.
- `tests/tools/test_window_compositor_tools.py` checks SDK and build admission,
  fixture packaging, traces and screenshot comparisons. With
  `OK_TEST_KERNEL_SDK` it also exercises buffer reuse, retries, cancellation
  and the order of the programs' first presents under ASan and UBSan.
- `scripts/test_window_compositor.py` runs the guest checks listed at its top.
  The probe waits for A's first successful present before starting B. The
  click must damage just the 40 × 24 mark, allowing unchanged frames before
  or after that redraw. The quiet period counts against the gate's deadline.
  Every pixel of the background and of the windows' pictures is compared with a
  screenshot; frames and titles are checked at a few places only.
  Then `window-probe limits` (`tests/window_compositor/limits.h`) fills a
  desktop: 300 windows one after the other, a descriptor per window up to the
  process's last, 64 windows on a connection, 128 in a process and 247 ordinary slots on the
  desktop, and all the picture memory a process may have. Each refusal must be
  `ENOSPC` and take nothing. While one program has its full share, another
  still draws and gets its `FRAME` with 247 ordinary windows in the scene. After the
  first one ends or is killed, a new program must get the same share again.

## Limits

- One logical desktop with up to four displays and up to eight modes per
  display. Additional outputs mirror the primary unless `--display` selects
  just one device. A mode change cancels the pending flip,
  replaces the scanout buffer, updates SET_SCREEN and repaints. If the new
  size cannot be admitted, a smaller one is tried.
- A process may have 128 windows and half of its desktop's picture memory. A
  desktop holds 256 windows including eight protected layers and a
  candidate. The compositor can map all of them at once. A window
  takes two or three mappings of its program's 1,024 (ObfuscationKernel
  `docs/modules/window-service.md`, "Limits and memory"). A program with one
  descriptor per window also needs room within the SDK's per-process file limit.
- Composition is done by the CPU.
- The [native shell](DESKTOP_SHELL.md#native-windows) draws wallpaper and
  panel on separate layers. An amber title bar marks an unresponsive window.
