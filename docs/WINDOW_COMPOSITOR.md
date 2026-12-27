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
lease is taken away. It keeps nothing that a window needs: another one that is
started later finds every window where it was.

## A frame

1. `SCENE` on `/dev/windows` says that something changed. The compositor
   services the display first and reads at most one scene event per poll. While
   a present waits for vblank, it watches only for display events and the end of
   the lease. Scene changes gather into one notification.
2. `GET_SCENE` gives the visible windows from the bottom up, the pointer and what
   changed in each picture. The compositor immediately unmaps pictures absent
   from this scene, even when the same window has another of the same size.
3. Each new picture is mapped read only at the offset supplied by the service.
   If mapping fails, the compositor draws the empty frame, including its ink
   interior on partial redraws. It retries that picture after 25 ms, doubling
   the delay up to 1 s. The earliest retry wakes an idle compositor to take a
   fresh scene. New scenes, including a lock, never wait for a retry. A picture
   leaving the scene loses its retry along with its place in the cache.
4. `difference()` compares the scene with the one before. It accounts for
   windows that came, went, moved, changed size, order or focus, new titles,
   the pointer and the programs' own damage. A recovered picture redraws its
   whole window. The result is at most 24 rectangles.
5. `compose()` draws only those, from the topmost picture that covers the
   rectangle upwards.
6. The compositor presents the buffer and answers its vblank with `FRAME_DONE`,
   even for an unchanged scene or a missing picture. This completes the whole
   scene, releases buffers and lets a lock finish. A program can receive
   `FRAME` while its picture still awaits a mapping.

The kernel copies a presented buffer, so one buffer is enough and nothing tears.

## Drawing

Frames, shadows and colours come from `lib/gui/theme.h`. The frame's parts are
told to the kernel with `SET_SCREEN`, because it finds the title bar, the three
buttons (minimize, maximize, close) and the edges when the pointer is over them.
Titles use the toolkit's two fonts through FreeType, one glyph after another.
Without the fonts there are no titles. Invalid UTF-8 becomes U+FFFD. A failed
`GET_TITLE` is tried again in the next scene. When its mask becomes available,
the title bar is redrawn even if the title serial stayed the same. The pointer's
ten shapes are drawn in `cursors.hpp`.

The code is C++23 with the freestanding library headers, without exceptions,
without a heap of its own for frames, and without pixman: opaque and premultiplied
pictures, solid rectangles and rounded corners are all it draws.

## Build and tests

`xmake window-compositor-build` (`tools/build_window_compositor.py`) makes the
static musl programs for one profile. Before compiling, it uses
`tools/kernel_sdk.py` to check the SDK's architecture, mode, ABI, compiler and
artifact hashes. The display, input and window headers must all be in that
manifest. The build records the manifest's SHA-256. The fixture packager takes
the image's `--kernel-sdk`, validates it and requires the same manifest digest
before staging the programs for `window-compositor-fixture-image`.

- `scripts/test_window_compositor_model.py` runs 25 random sequences of 400
  steps that move, stack, resize, retitle and redraw windows with and without
  pictures. Composing only the damage must give the same pixels as drawing the
  whole scene anew. A scripted clock and devices exercise vblank, scene
  notifications, title recovery, mapping retries, replacement and a switch to
  the greeter.
- `tests/tools/test_window_compositor_tools.py` checks SDK and build admission,
  fixture packaging, traces and screenshot comparisons.
- `scripts/test_window_compositor.py` runs the guest checks listed at its top.
  Every pixel of the background and of the windows' pictures is compared with a
  screenshot; frames and titles are checked at a few places only.

## Limits

- One display; the mode is the one that is active at the start.
- The kernel maps at most 256 module file areas in the whole system. A window
  typically takes two or three for its program and one here while visible.
  Other devices share that limit (ObfuscationKernel, `ModuleMappings`).
- Composition is done by the CPU.
- No wallpaper, panel or lock layer: these come with step 4.
