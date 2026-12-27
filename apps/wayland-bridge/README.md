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

## Protocol and policy

The two servers compile the same compositor surface, xdg, seat, output and
text-input handlers. OK_WAYLAND_BRIDGE selects the program side. Each
Wayland connection has a separate program descriptor and protocol state.
This keeps focus, pointer grabs and serials local even when different
descriptors become readable in the opposite order. Only the keymap and
display are common. The bridge never takes a seat lease.

The initial empty commit gets an xdg configure. Only the acknowledged
first picture maps a window. Up to 64 outstanding configures per role pair
Wayland serials with the native configure they describe. An acknowledgement
consumes the named entry and all earlier entries. Unknown, repeated and
previous-mapping serials are errors. A commit takes the last acknowledgement
into PRESENT. Initial pictures carry zero. CONFIGURE requests a new size,
without stretching the old pixels. CLOSE asks the client to exit.
DISMISSED sends popup_done and retires the popup and its descendants.
A null buffer unmaps the role. A new mapping starts with a fresh handshake.

The default extent is the bounding box of the mapped tree. Committed
set_window_geometry crops that box, removing client shadow margins.
An empty intersection or a picture over 8192 on either axis ends the
connection. Pointer coordinates include the crop origin. Popup offsets
are relative to parent geometry, with anchor, gravity and offset. The
service limits each offset to ±8192. Program connections cannot see the
screen or absolute positions, so output is nominal 1024 × 768 at 60 Hz
and slide adjustment is unavailable. Native frames are mandatory. Clients
without xdg-decoration can draw another frame inside. Maximization and
limits go to the service. Fullscreen is declined as on today's desktop.

The bridge snapshots only damaged shm pixels before releasing the buffer,
including for synchronized children. Size and format changes take a fresh
snapshot. Images have a per-client 128 MiB budget including cached deltas.
Aligned four-byte ARGB and XRGB pixels, scale one and normal transform
are required. A callback moves to the in-flight list only on acceptance.
A callback-only commit requests a one-pixel present. Hidden pictures
can wait indefinitely for FRAME. Releasing a buffer never answers a
callback. Closing a window discards its in-flight callbacks.

The shared seat sends the staged US XKB map and repeat settings.
The service supplies modifiers and focus. Only a press on the target
can request a native move or resize. Loss cancels presses and re-enters
the reported focus with the recovered masks. The pointer hits the top
child at the local point and stays there through the last button.
A null cursor with the latest enter serial hides it. A custom bitmap
uses the native arrow because v1 accepts only shapes. Cursor callbacks
finish locally. Text-input v3 follows keyboard focus. ABI 102 has no
native input-method transport, so applications get the keys directly.
No shell, input-method grab or virtual keyboard is exported.

The in-process client uses socket pairs, real protocol dispatch and
descriptor passing. Its test supplies peer credentials because some
sandboxes deny SO_PEERCRED. It checks two outstanding configures, delayed
callbacks, popup placement and dismissal, XKB, input, cursor and loss.
Another 1,000 randomized parent and synchronized child commits poison
undamaged shm pixels and compare the cropped native picture with the
client's own committed pixels.

## Clipboard

The shared data-device handlers own sources, serial checks and offer
lifetimes. The native item is the common clipboard, including between
two Wayland clients. A focused client can set it with the Wayland serial
of its newest key or button press. The service checks the corresponding
native serial again at publication. The bridge requests the first offered
type fitting the service's 63 non-space printable ASCII bytes. It reads
through EOF before SET. A null source or zero bytes clears the clipboard.
The kernel copy survives the source. Failed, stale and oversized transfers
leave the old item intact.

On focus or CLIPBOARD the bridge reads metadata. A receive rechecks focus
in the kernel, item number and media type before writing any data.
A stale offer gives EOF. Each client gets one transfer each way, in
nonblocking pieces of at most 4096 bytes, with a five-second deadline
and the native 1 MiB limit. A second receive while busy gives EOF.
Replacement, lost focus, client exit and shutdown close outstanding pipes.
Drag and drop is cancelled. The hosted client exercises both directions,
an expired offer, an invalid serial, owner exit, timeout and one byte
over the limit.
