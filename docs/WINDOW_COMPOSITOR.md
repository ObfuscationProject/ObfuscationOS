# The window compositor

`/bin/window-compositor` puts the kernel's windows on the screen. It is step 3 of
[NATIVE_WINDOWS](plans/NATIVE_WINDOWS.md). The kernel's window service holds the
windows, their order, the focus, the input and the lock (ObfuscationKernel
`docs/modules/window-service.md`); this program draws what the service names and
decides nothing. No image starts it yet: the Wayland compositor
([COMPOSITOR](COMPOSITOR.md)) stays the desktop's until step 5.

```
window-compositor [--display NAME] [--fonts DIRECTORY] [--trace]
```

It needs the seat lease, so it runs as the display user or root. It ends when the
lease is taken away, including during startup. A refused compositor role
(`EPERM` at `CONNECT` after acquisition) or an ended connection (`ENXIO` at
`CONNECT`, `SET_SCREEN` or `GET_SCENE`) takes the same successful exit path.
A later compositor finds every window where it was.

## A frame

1. `SCENE` on `/dev/windows` says that something changed. The compositor
   services the display first and reads at most one scene event per poll. While
   a present waits for vblank, it watches only for display events and the end of
   the lease. Scene changes gather into one notification.
2. `GET_SCENE` gives the visible windows from the bottom up, the pointer and what
   changed in each picture. The compositor asks for eight entries at first and
   doubles the capacity on `ENOSPC` up to the desktop limit. On `ENOMEM` it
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
5. `compose()` divides each rectangle into visible parts. Each starts at
   the highest opaque picture covering it or at the background. Alpha
   pictures leave what is below them visible. With more than 24 pieces to
   track, the remaining work can fall back to bottom-up drawing.
6. The compositor presents the buffer and answers its vblank with `FRAME_DONE`,
   even for an unchanged scene. Only the exact vblank sequence completes
   the accepted scene. A failed scene copy forces a full repaint. A window
   FRAME paces drawing and does not prove visibility or physical scanout.


On the version 3 connection every display `PRESENT` carries the serial returned
by the corresponding `GET_SCENE`.

If `PRESENT` returns `EAGAIN`, the compositor waits 25 ms, doubling up to
1 s, then gets a fresh scene. Each `GET_SCENE` consumes its picture damage.
The compositor keeps every rectangle it overwrote and repaints their union
with the new damage. The first frame and desktop switches cover the entire
display. A refusal advances no frame or trace, waits for no vblank and sends
no `FRAME_DONE`. Acceptance clears the accumulated damage and the delay.
Revocation ends the wait, and `EACCES` on display present ends the lease
immediately.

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

### First native desktop picture

For a small interactive fixture, build the [native desktop](DESKTOP_APPS.md#native-programs)
and this compositor with the same SDK, musl, architecture, mode and fonts.
Along with the usual `--window_compositor_build` and
`--window_compositor_manifest_sha256` options, give `xmake f`
`--window_desktop_build=DIR` and `--window_desktop_manifest_sha256=HEX`
for the native desktop and the SHA-256 of its manifest. Build
`xmake build -j1 window-compositor-fixture-image rootfs-simplefs`. The archive adds the session
service, Desktop, Editor, graphical pinyin, one launcher, names, dictionary
and licences. The programs share the compositor's fonts. Without those
two optional inputs the fixture stays probe-only.

Boot with the GPU, keyboard and mouse from
`scripts/test_window_compositor.py`'s `guest_command`. Leave the probe
stopped so the manager role and seat are free. At the root rescue prompt run

```sh
/bin/window-compositor --trace &
/bin/native-session 1000 1000 demo /home
```

Wait for the panel. Open Editor, focus the document, press Ctrl+Space,
type `nihao` and select 你好. Check the candidate picture and the committed
text with QMP `screendump` on `gpu0`. The fixture uses a test identity and
a root-owned home for this display check. Saving and learning need a
writable user home on the full guest.

### Checks

- `scripts/test_window_compositor_model.py` runs 25 random sequences of 400
  steps that move, stack, resize, retitle and redraw windows with and without
  pictures. Composing only the damage must give the same pixels as drawing the
  whole scene anew. A scripted clock and devices exercise vblank, scene
  notifications, scene growth and allocation failures, startup lease loss,
  refused presents, title recovery, mapping retries, replacement and a switch
  to the greeter.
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

- One display. A mode change cancels the pending flip, replaces the
  scanout buffer, updates SET_SCREEN and repaints. If the new size cannot
  be admitted, the compositor reports set-screen failure and exits.
  Select an affordable mode before restarting it.
- A process may have 128 windows and half of its desktop's picture memory. A
  desktop holds 256 windows including eight protected layers and a
  candidate. The compositor can map all of them at once. A window
  takes two or three mappings of its program's 1,024 (ObfuscationKernel
  `docs/modules/window-service.md`, "Limits and memory"). A program with one
  descriptor per window ends at the 64 files of a process.
- Composition is done by the CPU.
- The [native shell](DESKTOP_SHELL.md#native-windows) draws wallpaper and
  panel on separate layers. An amber title bar marks an unresponsive window.
