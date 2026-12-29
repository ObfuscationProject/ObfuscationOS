# Native windows

Accepted by the project owner on 2026-12-22. The native desktop is the default.
Step 6 awaits guest qualification. See decision [0011](../decisions/0011-native-window-protocol.md).

The [Screenshot handoff](../WINDOW_COMPOSITOR.md#screenshots) uses the
existing native compositor and session manager. Interface v3 lacks a
global Print press with modifiers delivered to a trusted desktop role.
Focused okgui and bridge clients can request a shell prompt. Only the
shell and chooser act directly on their own Print events.

## Goal

```text
Kernel      window service: windows, stacking, focus, input routing,
            shared buffers, clipboard, lock             (cf. win32k.sys)
               |  /dev/windows: ioctl, read, poll, mmap
User space  compositor: composes, draws frames          (cf. dwm.exe)
            desktop, greeter, input method, programs    (through lib/gui)
            bridge: Wayland programs, XWayland          (optional package)
```

It gives four things the Wayland desktop does not have:

- The lock and the input routing do not depend on the compositor. A fault in the
  compositor cannot show or type into a locked session, and the compositor
  never sees a key.
- Windows survive a restart of the compositor.
- A program that hangs can still be moved, minimized and closed.
- The base system carries no foreign protocol.

It costs kernel code that ordinary programs can reach. `win32k.sys` is a
frequent source of privilege escalations, so the service is kept small: it
parses no fonts, images or markup, never reads a pixel, takes fixed-size records
only, and bounds everything a program can allocate.

## Who does what

| Task | Kernel | Compositor | lib/gui |
| --- | --- | --- | --- |
| Window identity, owner, stacking, position | yes | reads | asks |
| Focus, input routing, modifiers, pointer position | yes | | receives |
| Hit testing, interactive move and resize | yes | | |
| Which session is shown, lock | yes | obeys | |
| Window buffers | allocates, tracks owner | maps read-only | draws |
| Frames, titles, shadows, cursor image, wallpaper order | | draws | |
| Damage | records | composes only this | reports |
| Clipboard | holds the current item | | sets, reads |
| Keymap (key code to text), key repeat | | | yes |
| Text and input method content | routes keys only | | yes |

## Interface

One node, `/dev/windows`, with ioctl, read, poll and mmap, like the display and
input nodes. It is not a set of new system calls: our graphical programs are
musl programs of the Linux personality, which cannot call this project's
numbers, and a node works from both personalities. Every connection is one open
file description. The records go into `ok/uapi/window.h`, with the rules of
`display.h`: fixed width, a size field first, no pointers, the same layout on
all ten profiles.

A connection takes one role. The kernel checks the caller, not a claim in a
message:

| Role | Who | May |
| --- | --- | --- |
| manager | root, one (`sessiond`) | create and end desktops, show, lock and unlock them |
| compositor | the seat lease holder, one | read the shown desktop's scene, map its buffers read-only, present |
| shell | the desktop's user, one per desktop | layer windows, the task list, minimize and close others |
| input method | the desktop's user, one per desktop | receive offered keys, check peers and present candidates |
| program | the desktop's user | its own windows |

A *desktop* is one session's set of windows. It has a number and a uid. A
program connects to the desktop in `OK_DESKTOP`, and only with that uid. Nothing
crosses desktops: no window, focus, clipboard or list entry. The greeter's
desktop is the only one with a lock layer.

### Requests

| Group | Requests |
| --- | --- |
| manager | `CREATE_DESKTOP`, `END_DESKTOP`, `SHOW_DESKTOP`, `LOCK`, `UNLOCK` |
| program | `CONNECT`, `CREATE_WINDOW`, `DESTROY_WINDOW`, `SET_WINDOW` (title, limits, state, cursor shape), `CREATE_BUFFER`, `DESTROY_BUFFER`, `PRESENT`, `ACT` (activate, move, resize) |
| shell | `SET_LAYER`, `ACTIVATE`, `MINIMIZE`, `CLOSE`; list changes arrive as events |
| clipboard | `SET_CLIPBOARD`, `GET_CLIPBOARD` |
| input method | `DESIGNATE_INPUT_METHOD` (manager), `SET_TEXT_FIELD` (begin, update, end, check), `RETURN_KEY` |
| compositor | `SET_SCREEN` (its size and the frame metrics), `GET_SCENE`, `GET_TITLE`, `FRAME_DONE`; pictures are mapped at the scene's offsets |

The toolkit, engine and bridge query GET_BUDGET. Fit drawable
extents to max_pixels, the ceiling for equal replacement pictures.
EOVERFLOW requires a smaller extent and full repaint. ENOSPC and ENOMEM
can clear after buffer release. The bridge accounts for the other
surfaces of the same process before accepting a resize. The snapshot
reserves no memory. Use pair_pixels for first admission and
available_pixels for replacements. The shell and engine can claim
one protected picture each within service_pixels.

A program creates a `toplevel` or a `popup` bound to its parent and
draws its own controls. A popup waits for resolved parent-relative
coordinates before drawing or repositioning again. Toplevels and layers interpret
the third value as state. A click outside dismisses the popup. A `layer`
can provide the background, panel, overlay or lock screen. Only the
engine creates a `candidate` window.

### Events

All roles use CONNECT version 3 and 56-byte events. TEXT_FIELD,
KEY_CONSUMED and REPEAT_STOP coordinate the two endpoints.

`read()` returns whole records: `CONFIGURE`, `CLOSE`, `FOCUS`, `KEY`,
`POINTER`, `BUTTON`, `WHEEL`, `FRAME`, `BUFFER_RELEASED`, `CLIPBOARD`,
`LIST_CHANGED`, `DISMISSED`, `SYNC_LOST`; `SCENE` for the compositor and
`LOCKED` for the manager.

- `CONFIGURE`, `FRAME`, `BUFFER_RELEASED` and pointer motion are kept
  as state in the window they concern. An ordinary `CLOSE` preserves
  its first input boundary. Process earlier decisions and pending paste
  before asking the application to close. An outside overlay close
  identifies the press that dismissed it.
- Keys and buttons need a bounded queue per connection, which comes with step 2.
- They are never merged. When the queue is full they are dropped,
  and the program gets `SYNC_LOST` with the current modifiers, so no key stays
  pressed for it.
- The kernel never waits for a program. One that leaves its queue unread for
  5 s is listed as not responding; the compositor can dim it and the user can
  end it.

### Buffers

The kernel allocates window buffers, as it does the display's: `XRGB8888` or
premultiplied `ARGB8888`, mapped with `mmap(MAP_SHARED)`. Compared with memory
files passed between processes, nobody can truncate a buffer under the
compositor, and no descriptor changes hands.

A buffer is the program's, then queued by `PRESENT` (with up to 16 damage
rectangles), then on the screen, then released with an event. The compositor
composes from the buffer itself; the copy that every Wayland commit makes today
goes away. A program that writes into a buffer it has presented can only spoil
its own picture.

A GPU buffer (dma-buf) becomes a second way to create one, in a later version.
The record reserves the field; nothing else depends on it.

### Input

While a compositor is attached, the window service takes the seat's input
devices. `/dev/input` then delivers nothing, so the compositor cannot read keys
although it holds the lease. Without a compositor everything is as today: the
rescue console and Ctrl+Alt+Backspace stay in the kernel.

- The kernel offers eligible presses to the designated engine first.
  Forwarded and direct keys reach the focused program. The service
  routes releases by press serial.
- The kernel tracks modifiers and delivers evdev key codes. Turning them into
  text stays in `lib/gui`.
- The kernel tests hits against the window rectangle plus the frame metrics the
  compositor set (title height, border, button places). It moves and resizes by
  itself and sends `CONFIGURE`.
- A program can raise itself, take the focus or set the clipboard only with the
  serial of the newest press, which only its receiver knows.
- Secrets: a password field is never offered to the input method, and the
  service writes no key, title or clipboard content to any log.

### Lock

`LOCK` hides the desktop in the kernel at once: its windows leave the scene, its
buffers can no longer be mapped by the compositor, and input goes to the
greeter. The manager reads a `LOCKED` event once the desktop's last picture has
left the screen: when a frame composed later is on it, or at once when nobody
holds the screen. The call itself does not wait, because a request that waits in
place holds its CPU, and a machine with one CPU needs that for the compositor. A
compositor that keeps an older mapping could still show old pixels until then;
the kernel therefore blanks the scanout when no such frame arrives within 1 s,
and the event says so.

### Clipboard

An item is a copy the kernel keeps, with its type, at most 1 MiB. It outlives the
program that set it. Only the focused window may read it. Drag and drop waits.

### Limits

First values, each with its own error, checked before anything is allocated:

| | |
| --- | --- |
| Desktops | 8, plus the greeter's |
| Connections | 64 per opening PID, 212 programs per desktop, 212 per non-root opening uid, 256 in the system |
| Windows | 64 per connection, 128 per opening PID, 247 ordinary slots plus eight layers and one candidate per desktop |
| Buffers | 3 per window |
| Buffer memory | half of RAM together, a quarter for one desktop, an eighth kept for the greeter |
| Unread keys and buttons | 256 per connection (step 2) |
| Title, application id | 255 bytes of UTF-8 |

## Kernel structure

- `src/window/`, separate from the rescue GUI in `src/gui`. State, routing and
  hit testing are plain C++ without hardware, so the hosted model tests run the
  same code as the kernel.
- `/dev/windows` is a module file that belongs to the kernel itself, so poll,
  fork, descriptor passing and process exit follow the paths that drivers'
  files already use.
- One lock for the whole service. A lock per desktop, below one for the seat,
  follows only if a measurement asks for it. Input arrives through the existing
  input path, not in an interrupt handler.
- Buffers use the kernel's own account of the module memory, apart from every
  driver's.
- A connection ends when its last descriptor is closed and its buffers are
  unmapped, which process exit does: windows, buffers, roles.

## Wayland and X11

[The optional bridge](../../apps/wayland-bridge/README.md) is one process per session. It runs as the session's user, not as the
display user, and is started when the first Wayland program connects.

- It speaks Wayland to its programs and the native interface to the kernel. A
  toplevel becomes a native window, a popup a native popup.
- Subsurfaces are composed into their window's buffer by the bridge.
- XKB keymaps, `wl_data_device`, text input and `xdg-shell` live here. Most of
  the code exists: `xdg.c`, `surface.c`, `data_device.c`, `text_input.c` and the
  protocol half of `seat.c` from today's compositor.
- X11 programs run on XWayland, itself a Wayland program. That needs a port of
  the X server and a small window manager in the bridge; it comes last.
- Fault or compromise of the bridge reaches one user's session only.

GTK, Qt, SDL and Mesa programs need no changes: they use the bridge. A native
backend for any of them can follow if the extra step costs too much.

## What happens to today's code

| Today | Lines | Becomes |
| --- | --- | --- |
| `apps/compositor` window, session, shell, seat | 2,149 | policy moves to the kernel, rewritten in C++; protocol parts to the bridge |
| `apps/compositor` render, title, output, backend | 914 | `apps/window-compositor`, rewritten in C++ without pixman |
| `apps/compositor` surface, xdg, data_device, text_input, input_method | 3,115 | the bridge; the input method's rules are rewritten |
| `lib/gui` window, shell, clipboard, textinput, shm, pace | 2,202 | new backend, same functions |
| `lib/gui` drawing, text, widgets | | unchanged |
| `apps/gui/*` programs | | unchanged, except the input method |
| seatd, sessiond | | sessiond calls the manager role instead of `OKCOMP1` |

## Steps

Each step ends with tests on ten profiles. The Wayland desktop stays the default
until step 5 passes; an image has one or the other, never both stacking orders.

1. **Records and core.** `ok/uapi/window.h`; desktops, windows, buffers, events;
   hosted model tests and a guest probe.
2. **Input and lock.** Routing, focus, move and resize, clipboard, lock.
   Randomized request sequences run in the hosted tests with sanitizers. (Built:
   module ABI 101, UAPI 0.21.0.)
3. **Compositor.** The native scene, frames and damage; restart without losing
   windows. See [WINDOW_COMPOSITOR](../WINDOW_COMPOSITOR.md).
4. **lib/gui.** The [native program backend](../DESKTOP_APPS.md#native-programs)
   builds the terminal, files, editor, settings, tasks, logs, desktop,
   greeter, settings helper and pinyin engine with
   `xmake desktop-build --backend=native --kernel-sdk=SDK`.
   With the paired ABI 103 shell
   contract the [native shell](../DESKTOP_SHELL.md#native-windows) uses
   layers, task controls and the version 3 event stream.
   [Native text input](../NATIVE_IME.md) exchanges text over a socket bound to
   a kernel field number. The kernel orders decisions, dispatch and recovery.
5. **Switch.** `--desktop_backend=native` builds the whole image on this
   interface: [sessiond](../SEAT_SESSION.md#native-windows) is the window
   manager, and the image has no libwayland. `scripts/test_desktop_workflow.py`
   (account, login, network, Chinese input, task manager, lock, log out, shut
   down, second boot) reads the records of either backend. It passes on ten
   profiles, and this is the default. `--desktop_backend=wayland` still builds
   the other image.
6. **Wayland bridge** as an [optional pkg package](../../apps/wayland-bridge/README.md).
   At login sessiond listens for the installed bridge and publishes
   `WAYLAND_DISPLAY`. The first connection starts it in the user's job.
   After an idle exit or crash the listener serves the next connection
   through a new bridge. Hosted tests cover activation, idle exit and
   unmodified wlgrow. Run `scripts/test_wayland_bridge.py` on all ten
   profiles. Guest qualification and an external toolkit test remain open.
7. **X11** through XWayland.

Steps 1 to 3 raise the module ABI and the public UAPI version.

## Integration points for the next service

The current desktop uses only validated SDK records. The following are
the consumers to qualify against the final shell SDK export.

| Service feature | Consumer |
| --- | --- |
| Shell role, panel, background, lock, exclusive zones, output and work area | `lib/gui/native/shell.c` opens layers and reports the output. `native/window.c` connects the role and dispatches events. |
| Window list, activation, minimization and close | `native/shell.c` enumerates and controls tasks for `apps/gui/desktop/main.c`. Task activation restores minimized windows. |
| Popup bounds, final placement, grabs and repositioning | `native/popup.c` for menus, `lib/gui/textinput_popup.c` for candidates and `apps/wayland-bridge/surfaces.c` for xdg popups and geometry. |
| Engine role, generation, caret and ordered key return | `lib/gui/textinput_field.c` owns service calls. `textinput_native.c` stages authenticated edits. The engine loop in `apps/gui/ime/native_main.c` reads offered keys and returns decisions. |
| Bridged fields | Wayland clients receive direct keyboard events on both SDKs. The bridge has no engine exchange. |
| Session policy | `apps/sessiond/desktop.c` manages desktops, starts the shell, engine and programs and owns the optional Wayland listener. |

See [the shared hosted session](../NATIVE_IME.md#shared-hosted-session)
for program, engine and bridge coverage before that switch.

## Open points

- More than one display, scale factors, touch and drag and drop are not in the
  first version. The records leave room for an output number and a scale.
- What the kernel gains in code must be measured after step 2, together with the
  time from input to screen, against today's desktop.
