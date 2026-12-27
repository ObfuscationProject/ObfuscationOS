# Wayland bridge

## Pictures

One native picture contains the committed tree of a toplevel or popup.
Coordinates are relative to the root surface. A picture can start to the
left of it or above it. The painter visits mapped children below their
parent first, then the parent, then the children above it. It clears and
rebuilds just the changed parts in premultiplied ARGB, including exposed
pixels when something moves or disappears.

As in [the native probe](../../docs/WINDOW_COMPOSITOR.md), each of at most
three buffers remembers its missed damage. The first use or a size change
needs a full paint. Moving the origin also invalidates the whole picture.
Only the changes since the last acceptance go to PRESENT. More than 16
disjoint rectangles can cost a full redraw. FRAME paces the window and
BUFFER_RELEASED independently permits reuse. A temporary refusal keeps
the damage and retries after 25 ms, doubling up to one second.

## Hosted checks

Use a pinned host build from [COMPOSITOR](../../docs/COMPOSITOR.md) in
this worktree. All output directories below are under the caller's TMPDIR.

```sh
python3 tools/build_compositor.py scanner --archives "$ARCHIVES" --out "$TMPDIR/scanner"
python3 tools/build_compositor.py host --scanner "$TMPDIR/scanner" --archives "$ARCHIVES" --out "$TMPDIR/host"
python3 apps/wayland-bridge/test.py --kernel-sdk "$SDK" --host "$TMPDIR/host" --out "$TMPDIR/check" --sanitize
```

The picture model applies only the submitted rectangles to a separate
screen. It compares that screen and the full mapped buffer with an
independent per-pixel calculation over 5,000 changes of content, order,
visibility, geometry and position, with refused presents and clock wrap.
