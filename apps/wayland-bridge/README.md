# Wayland bridge

This is the optional package in step 6 of
[NATIVE_WINDOWS](../../docs/plans/NATIVE_WINDOWS.md). It runs as a
program on the native desktop. The existing desktop and images stay
unchanged. The package does not start a native session or provide X11.

## Package

Use the same six pinned archives and host scanner as the compositor.
Build the scanner with this revision of tools/build_compositor.py.
The target checks the supplied SDK, profile, compiler and hashed UAPI
with tools/kernel_sdk.py. The normal musl, ppc frontend and mips64
runtime checks apply to all ten profiles.

```sh
xmake wayland-bridge-build --arch="$ARCH" --mode=debug --musl-build="$MUSL" \
    --toolchain="$TC" --kernel-sdk="$SDK" --scanner="$TMPDIR/scanner" \
    --archives="$ARCHIVES" --out="$BUILD"
```

Add the compositor build's --ppc-clang or --softfp-build and
--softfp-manifest-sha256 as appropriate. BUILD must be new. The result
is wayland-bridge-1.0.okpkg and its hash in manifest.json. Use the
[repository signing and installation procedure](../../docs/PACKAGES.md)
for the target architecture. Only bin/wayland-bridge is exported. Its
keymap data lives under the package's cur/files/share/X11/xkb. The
binary links the static server, pixman and xkbcommon. No additional
client library or drawing daemon is installed.

## Pictures

One native picture contains the committed tree of a toplevel or popup.
Coordinates are relative to the root surface. A picture can start to the
left of it or above it. The painter visits mapped children below their
parent first, then the parent, then the children above it. It clears and
rebuilds just the changed parts in premultiplied ARGB, including exposed
pixels when something moves or disappears. Child positions and stacking
changes wait for the parent's commit. Switching to desynchronized mode
can release cached content in that branch only. The hosted client tests
overlapping siblings, a change of mode and destruction during restacking.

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
xmake wayland-bridge-host-test --kernel-sdk "$SDK" --host "$TMPDIR/host" --out "$TMPDIR/check" --sanitize
```

The test validates the SDK, rejects the wrong profile, builds the
entry point and checks a disposable host package and a missing keymap
file. It expects two protocol errors from the negative clients.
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
and slide adjustment is unavailable. Native frames are mandatory. Title and
focus changes need no picture damage. The test requests client decoration
and checks server decoration and a title change without PRESENT. Clients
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
Unmapping that child cancels its grab. Its release cannot click the
parent. A release outside the native picture or a release flagged
`OK_WINDOW_RELEASE_CANCELLED` on SDKs that provide it ends the grab with
a pointer leave. ABI 102 cannot flag an unplug. Presses without a bound
input device grant no Wayland serial.
The hosted test covers both cases and stale and bitmap cursor requests.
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

## Session and limits

Run one process as the logged-in user with matching nonzero real and
effective uid. OK_DESKTOP is a nonzero decimal desktop number and
XDG_RUNTIME_DIR is the session's private absolute directory. Set clients'
WAYLAND_DISPLAY to wayland-N, replacing N with the decimal desktop number.
The standalone invocation binds that socket under the runtime directory.
For on-demand startup the session launcher can listen there and exec
`wayland-bridge --listen-fd FD` on the first connection. The launcher
owns the pathname in this mode. Both modes hold the same per-desktop
file lock. The launcher must not use that lock for its own socket.

The service checks the desktop uid at CONNECT. Libwayland reads
SO_PEERCRED and a different uid is disconnected before request dispatch.
A separate windowless program connection detects desktop end even with
no peers. DESKTOP_ENDED, loss of that connection and SIGTERM end the
bridge. Shutdown stops accepting, destroys clients and windows, unmaps
all pictures and closes all descriptors. The standalone socket goes away.
Suspension or locking leaves the process running. The service controls
visibility and input and checks clipboard access.

One dispatch reads at most 64 native events per ready connection and
uses the pinned libwayland's default 4096-byte connection buffers.
Requests cannot queue an unbounded history of paints. Each window has
one picture in flight and accumulates damage for the next. A stalled
client waits on its own socket. Output errors, more than 64 outstanding
configures per role, more than 1024 live protocol resources or 128
surfaces, excessive damage fragmentation or over 128 MiB copied per
dispatch can disconnect that client. A stall without outstanding work
has no deadline. There is no per-process CPU isolation within the bridge.

At most 20 clients are admitted, subject to the process's descriptor
limit. Each peer costs two descriptors before temporary files and pipes.
All native windows, including hidden ones and popups, count towards 64
per connection and 128 across this bridge's PID. The service counts 256
across the whole desktop including independent native programs, and
enforces memory quotas. A rejected creation or permanent present failure
ends only the offending connection and releases its share. Subsurfaces
and cursor images use no window slots.

Tests fill both bridge limits and model 192 unrelated native windows,
reuse the freed slots, reject another uid, duplicate acknowledgements
and floods of callbacks or configures, and end a desktop with live
windows. An unmodified wlgrow runs as a separate process on WAYLAND_SOCKET
beside a stalled client. All pixels of patterns D, E and F are checked
as its unsealed pool grows.
