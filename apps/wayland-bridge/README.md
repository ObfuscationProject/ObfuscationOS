# Wayland bridge

This is the optional package in step 6 of
[NATIVE_WINDOWS](../../docs/plans/NATIVE_WINDOWS.md). It runs as a
program on the native desktop. The base desktop needs no Wayland
libraries. The package does not start a native session or provide X11.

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
is wayland-bridge-1.0.okpkg and its hash in manifest.json. Keep the manifest
private. Its `package.producer` record supplies the signing catalogue with
all six port pins, musl, notice hashes and local build paths. Use the
[repository signing and installation procedure](../../docs/PACKAGES.md)
for the target architecture. Only bin/wayland-bridge is exported. Its
keymap data lives under the package's cur/files/share/X11/xkb. The
binary links the static server, pixman and xkbcommon. No additional
client library or drawing daemon is installed.

The store also holds `share/licenses` with the OS licence, musl copyright,
the Wayland, pixman, libxkbcommon and keyboard data licences and notices,
the copyrights of the four generated protocols and, on mips64, the
soft-fp runtime licences. For a signed product seed, merge the build
manifest's `package.producer` record under the file's name into the catalogue's `packages` object.
After `admin pkg install wayland-bridge`, log out and back in. Package
selection happens at login.

## Guest gate

For a full test image, build the disposable pkg repositories with the
same profile as the bridge. Supply the profile's frontend and runtime
options as above.

```sh
xmake packages-build --arch="$ARCH" --mode=debug --musl-build="$MUSL" \
    --toolchain="$TC" --out="$PKG" --bridge-build="$BUILD" \
    --bridge-manifest-sha256="$(sha256sum "$BUILD/manifest.json" | cut -d' ' -f1)"
```

Use that `--packages_build` and its `--packages_manifest_sha256` with
the [native desktop image](../../docs/RUNNING_THE_DESKTOP.md). Build
`xmake compositor-build` separately with the same arguments as
`wayland-bridge-build` and a different output directory, WL, for the
test client. Keep the window compositor in the native image.

```sh
python3 scripts/test_wayland_bridge.py --arch "$ARCH" --qemu "$QEMU" \
    --kernel "$KERNEL" --rootfs "$IMAGE" --reference "$DESKTOP_HOST" \
    --client "$WL/stage/bin/wlgrow" --out "$RESULTS"
```

Use `--seed` for a product disk with the package in its signed seed.
The gate uses a disposable disk copy and the desktop workflow's host
reference. It checks absence before installation, installs and verifies
the package in the terminal, logs in again and runs unmodified wlgrow
by name. It kills the active bridge as the user, checks the terminal's
window ID and runs the client again after the crash and after idle exit.
Space grows the client's pool. The gate checks the D, E and F pictures
on the screen and waits for a clean shutdown.

## Pictures

A dispatch reads up to 64 native events per peer in batches of 16.
It keeps the previous hit map and defers painting and final dismissal
until the read reaches EAGAIN. A press racing PRESENT still has no
picture identifier.

One native picture contains the committed tree of a toplevel or popup.
Coordinates are relative to the root surface. A picture can start to the
left of it or above it. The painter visits mapped children below their
parent first, then the parent, then the children above it. It clears and
rebuilds just the changed parts in premultiplied ARGB, including exposed
pixels when something moves or disappears. Child positions and stacking
changes wait for the parent's commit. Switching to desynchronized mode
can release cached content in that branch only. The hosted client tests
overlapping siblings, a change of mode and destruction during restacking.

As in [the native probe](../../docs/WINDOW_COMPOSITOR.md), each
buffer remembers its missed damage. The first use or a size change
needs a full paint. Moving the origin also invalidates the whole picture.
Only the changes since the last acceptance go to PRESENT. Too many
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
entry point and checks a disposable host package, including rejection
of a missing keymap or licence. A silent client delays idle exit.
The negative clients deliberately provoke protocol errors.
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

For a toplevel the initial empty commit gets an xdg configure. A popup
waits for the service to constrain its extent and
resolve its parent-relative coordinates. It gets one xdg-shell v1 offer.
A later incompatible placement dismisses it. The opening Wayland serial
maps to the native press on a grabbed popup. An unavailable or invalid
grab gets popup_done. A grab takes keyboard focus on the first accepted
native picture. Older keys keep their recipient up to the matching outside
press, which is consumed. Without a serial, ambiguous presses are dropped
until the connection drains. Nested grabs follow the popup parent chain. Ordinary
popups are passive.

Outstanding configures pair Wayland serials with native offers.
An acknowledgement consumes the entry and all earlier entries. Unknown
or repeated serials are errors. An acknowledgement crossing an unmap
or popup dismissal consumes its old offer without authorizing a new
mapping or changing the new native serial. A null buffer, dismissal or destruction
retires descendants first, including children still waiting for configure.
A racing popup refusal ends that popup. CLOSE asks the toplevel to exit.

The default extent follows the mapped tree. Explicit window geometry is
clamped on commit and retained until replaced. Input uses the last accepted
crop and child layout. Input regions are copied at request time and
applied on commit. A synchronized ancestor captures only the descendant
commits already included by its direct children. Size hints take effect
at commit. Each maximization request gets a configure even if unchanged.

With the shell SDK, the monitor connection subscribes to the real output
extent. Bound outputs receive mode changes, with the initial mode deferred
until there is a nonzero size. Client decorations suppress the native
frame. Frame choice lasts for the mapping. Outputs report 60 Hz.

The bridge snapshots only damaged shm pixels before releasing the buffer,
including for synchronized children. Size and format changes take a fresh
snapshot. Images, cached deltas, clipboard transfers, accepted hit records,
region objects, their allocated capacity and saved commits with child arrays
share the storage budget. A synchronized leaf folds input and frame
requests into its last commit until a parent captures it. Application,
detachment and destruction return storage as each owner releases it.

Under native buffer pressure the bridge retires idle slots across peers
before retrying. Size changes and late releases retire obsolete slots
immediately, including on minimized windows. Busy pictures stay mapped.
Native picture admission checks GET_BUDGET for a pair at first use
and one more picture on replacement. After six allocation failures it
dismisses a popup, reoffers the displayed size or fails an unstarted client.
Fresh damage, a new acknowledged configure or a buffer release lets a
paused toplevel try again at the same size. The budget includes page tables
and space to replace the largest picture.
For an existing toplevel the bridge checks both snapshot overlap and
native picture space before offering a size and again on attachment.
A refused resize releases the incoming buffer, keeps the committed image
and input region, and offers the displayed size. Frame callbacks wait for
another accepted picture.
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
Unmapping that child cancels its grab. Its accepted region remains
inert until replacement, even if the child is destroyed. Its release cannot click the
parent. Outside motion and the last real release precede pointer
leave. A release flagged `OK_WINDOW_RELEASE_CANCELLED` cancels the grab
without a click. Presses without a bound
input device grant no Wayland serial. The seat still tracks physical
releases between keyboard bindings.
The hosted test covers both cases and stale and bitmap cursor requests.
A null cursor with the latest enter serial hides it. A custom bitmap
uses the native arrow because native cursors use shapes. Cursor callbacks
finish at most once per 17 ms while active. Text-input v3 follows keyboard focus. The bridge delivers
keys directly, including while a client has enabled text-input v3. The
bridge never opens an engine socket or requests a native text field.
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
type that fits the service and contains only non-space printable ASCII. It reads
through EOF before SET. A null source or zero bytes clears the clipboard.
The kernel copy survives the source. Failed, stale and oversized transfers
leave the old item intact.

On focus or CLIPBOARD the bridge reads metadata. A receive rechecks focus
in the kernel, item number and media type before writing any data.
A stale offer gives EOF. Transfers use nonblocking reads and writes.
A second receive while busy gives EOF.
Replacement, lost focus, client exit and shutdown close outstanding pipes.
Drag and drop is cancelled. The hosted client exercises both directions,
an expired offer, an invalid serial, owner exit, timeout and one byte
over the limit.

## Session and limits

[Sessiond](../../docs/SEAT_SESSION.md#native-windows) listens on
`$XDG_RUNTIME_DIR/wayland-N` for a non-root user with the package installed.
N is the decimal value of `OK_DESKTOP`. The session's programs inherit
`WAYLAND_DISPLAY=wayland-N`. On the first connection sessiond starts
`wayland-bridge --listen-fd FD` as that user in the session job. The bridge
alone accepts clients. Ten seconds with no peers ends the activated
process. Sessiond keeps the socket open for the next connection even
across a crash. Already connected clients must reconnect. The standalone
invocation binds its own socket and waits indefinitely. Both modes hold
the same per-desktop file lock.

The service checks the desktop uid at CONNECT. Libwayland reads
SO_PEERCRED and a different uid is disconnected before request dispatch.
A separate windowless program connection detects desktop end even with
no peers. DESKTOP_ENDED, loss of that connection and SIGTERM end the
bridge. Shutdown stops accepting, destroys clients and windows, unmaps
all pictures and closes all descriptors. The standalone socket goes away.
Suspension or locking leaves the process running. The service controls
visibility and input and checks clipboard access.

| Resource | Scope | Limit |
| --- | --- | --- |
| Retained storage | Client / bridge process | 8 MiB / 12 MiB |
| Pixel work | Client per dispatch | 32 MiB |
| Native pictures including replacement space | Bridge process | GET_BUDGET, including all peers |
| Native windows including hidden windows and popups | Client / bridge process / desktop | 64 / 128 / 247 ordinary |
| Clients | Bridge process | 20, subject to available descriptors |
| Live resources / surfaces | Client | 1,024 / 128 |
| Outstanding configures including retired offers | Role | 64 |
| Saved commits | Synchronized surface | 64 |
| Rectangles | Input or damage region | 512 |
| Buffer edge | Surface | 8,192 pixels |
| Native slots / submitted damage rectangles | Window | 3 / 16 |
| Native events | Ready connection per dispatch | 64 |
| Libwayland connection buffer | Connection | 4,096 bytes |
| Clipboard transfers | Client | One each way, 1 MiB each, 4,096 bytes per operation, five seconds |
| Clipboard media type | Item | 63 bytes |

Pixel work counts four bytes per pixel allocated in a snapshot, copied
from shm, merged from a synchronized delta, cleared in a slot or composited
from each intersecting layer. Only damage missed by the chosen slot needs
painting. A picture that fits a fresh dispatch waits for one if necessary.
Excessive request work or a single picture over budget is a protocol error.
Exceeding the storage, window or outstanding configure limits also sends
an error to the offending client unless a resize can be refused.

Each window has one picture in flight. A stalled client waits on its own
socket, with no deadline while idle. Each peer costs two descriptors before
temporary files and pipes. A rejected creation or permanent present failure
ends only the offending connection and releases its share. Subsurfaces
and cursor images use no window slots. The bridge has no CPU isolation
between clients.

Tests fill both bridge limits and model 183 unrelated native windows,
reuse the freed slots, reject another uid, duplicate acknowledgements
and floods of callbacks or configures, and end a desktop with live
windows. An unmodified wlgrow runs as a separate process on WAYLAND_SOCKET
beside a stalled client. All pixels of patterns D, E and F are checked
as its unsealed pool grows.
