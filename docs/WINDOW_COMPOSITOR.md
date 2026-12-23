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

1. `SCENE` on `/dev/windows` says that something changed. While a frame waits for
   its vblank, nothing is read: changes gather until then.
2. `GET_SCENE` gives the visible windows from the bottom up, the pointer and what
   changed in each picture.
3. The pictures are mapped read only. A mapping is kept as long as its window is
   in the scene with that size, at most three for a window. Its picture's number
   names no other one meanwhile. When a mapping fails, those that the scene does
   not use are given up and it is tried again; a window that still has none is
   drawn as an empty frame.
4. `difference()` compares the scene with the one before: windows that came, went,
   moved, changed their size, order or focus, new titles, the pointer, and the
   programs' own damage. The result is at most 24 rectangles.
5. `compose()` draws only those, from the topmost picture that covers the
   rectangle upwards.
6. The buffer is presented, and its vblank event answered with `FRAME_DONE`. That
   tells the programs to draw the next picture, so it happens also when nothing
   visible changed.

The kernel copies a presented buffer, so one buffer is enough and nothing tears.

## Drawing

Frames, shadows and colours come from `lib/gui/theme.h`. The frame's parts are
told to the kernel with `SET_SCREEN`, because it finds the title bar, the three
buttons (minimize, maximize, close) and the edges when the pointer is over them.
Titles use the toolkit's two fonts through FreeType, one glyph after another;
without the fonts there are no titles. A title is any bytes a program likes: what
is not UTF-8 becomes U+FFFD. The pointer's ten shapes are drawn in `cursors.hpp`.

The code is C++23 with the freestanding library headers, without exceptions,
without a heap of its own for frames, and without pixman: opaque and premultiplied
pictures, solid rectangles and rounded corners are all it draws.

## Build and tests

`xmake window-compositor-build` (`tools/build_window_compositor.py`) makes the
static musl programs for one profile; `window-compositor-fixture-image` puts them
into a test image.

- Model: `scripts/test_window_compositor_model.py`. 25 random sequences of 400
  steps move, stack, resize, retitle and redraw windows; composing only the damage
  must give the same pixels as drawing the whole scene anew.
- Guest: `scripts/test_window_compositor.py`. Its checks are listed at its top.
  Every pixel of the background and of the windows' pictures is compared with a
  screenshot; frames and titles are checked at a few places only.

## Limits

- One display; the mode is the one that is active at the start.
- The kernel maps at most 256 module file areas in the whole system. A window
  takes two or three for its program and as many here, so about 40 to 60 windows
  fit. Step 5 needs more (ObfuscationKernel, `ModuleMappings`).
- Composition is done by the CPU.
- No wallpaper, panel or lock layer: these come with step 4.
