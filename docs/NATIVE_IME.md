# Native text input

Step 4 of [Native windows](plans/NATIVE_WINDOWS.md) uses a private Unix
stream between the focused program and the desktop's pinyin engine. The
window service authorizes the two endpoints. No surrounding text, composition,
candidate, commit or key translation enters the window protocol. As with any
socket the kernel transports opaque bytes.

The program already receives the physical keys in order. It offers a press
to the engine and retains the original until it has an answer. This avoids a
second key queue, a grab, key injection and a return-key race on focus change.
The program owns the popup on its existing window connection. An engine
cannot create a popup on someone else's toplevel.

## Request to the Kernel worktree

The supplied ABI 102 SDK ends at GET_TITLE. It has neither a field number
nor an engine role. Native clients type directly and the native engine
reports ENOTSUP before opening a listener with this SDK. Do not assign
private ioctl numbers, use an application field counter as authority or
infer focus from the clipboard. The following additions are requested in
`ok/uapi/window.h` and the window service, on all ten profiles.

* Add manager-only `OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD`. Its 16-byte
  `struct ok_window_input_method` has uint32_t size, desktop, pid and
  reserved (zero). The manager names the session engine before letting
  it connect. Pin the live process instance with the desktop's effective
  uid. Reject a greeter desktop or uid mismatch. A zero pid clears the
  designation. Replacement, clearing, process exit and desktop end revoke
  the old role and field, waking the old role fd with POLLHUP.
* Add `OK_WINDOW_ROLE_INPUT_METHOD` to CONNECT. Require a nonzero ordinary
  desktop number, its effective uid and the designated process. One live
  engine (EBUSY for a second). No window, clipboard, key or scene access
  for this role. The fd has no readable events other than desktop end.
* Add `OK_WINDOW_IOC_SET_TEXT_FIELD` with a 24-byte
  `struct ok_window_text_field` consisting, in order, of uint32_t size and
  window, uint64_t field, uint32_t action and peer_pid. Unused inputs are
  zero. Check the caller against the connection owner even after fd passing.
  Under the window lock perform one of these actions.

| Action | Admission and effect |
| --- | --- |
| OK_WINDOW_FIELD_BEGIN | Program only, its own focused toplevel on the shown unlocked non-greeter desktop with an engine. Replace the previous activation. Return a fresh nonzero generation in field, never reuse it. Cancel on copyout failure. |
| OK_WINDOW_FIELD_END | Owner only, revoke exactly this window and generation. A stale end cannot cancel a newer field. |
| OK_WINDOW_FIELD_CHECK | Either endpoint. Check that the desktop is still eligible, this window still focused and this exact generation live on the same program and engine connections. On the program fd require peer_pid to identify the engine, on the engine fd the program owning this window. Use live process identity, revoke on exit before pid reuse. No change to the field. |

Malformed requests fail with EINVAL, unauthorized requests with EPERM and
stale generations or absent endpoints with ENXIO. Revoke on focus loss,
SYNC_LOST, window destruction, desktop hide, lock or end, or either
connection ending. Returning to the same window never revives a generation.
Only the program knows when it changes widgets or a field is secret. A
program can disclose its own secrets by lying about their purpose. It cannot
claim another program's active field by guessing a number.

## Local protocol v1

The role holder listens on `$XDG_RUNTIME_DIR/ime.sock` (private session
directory owned by the effective uid, umask 077). Both ends require that
uid and a positive pid from SO_PEERCRED. No pid or uid asserted by a packet
is trusted. CHECK uses that pid before the client discloses anything, before
the engine acts and before either end accepts a result. Only one outstanding
request per stream. An activation always starts on a fresh stream.

`lib/gui/textinput_protocol.h` defines the fixed records in host byte order.
No pointers or native word sizes. Both start with version 1, window, the
kernel's 64-bit field, a sequence increasing from 1 and the record's byte
size. Reserved bits and fields are zero. A bad size, tag, sequence, text or
range, EOF or timeout ends the stream. Never resubmit a key.

* A 1592-byte request gives the evdev code, GUI_MOD_* mask, press (1) or
  repeat (2), terminal flag, byte length, caret and mark. The UTF-8 slice
  has at most 256 bytes on either side of a selection up to 1024 bytes.
  Omit longer selections and center on the caret. Trim inwards to character
  boundaries. Omit invalid text, embedded NULs and terminal contents.
* An 1824-byte reply echoes the identity and sequence. It gives a consumed
  bit, Chinese mode, row count and zero-based highlight, NUL-terminated
  UTF-8 commit, preedit and up to seven candidate strings. An edit replaces
  the previous preedit, commits once and shows the new preedit with the
  cursor at the end. A passed key follows any commit. Pinyin needs no
  remote deletion, arbitrary caret movement or synthetic keystrokes.

The client uses nonblocking I/O with one monotonic 50 ms deadline covering
both directions, including fragments. No other application callback runs
during this exchange.

## Hosted checks

Run `xmake native-ime-host-test --kernel-sdk=DIR [--sanitize]` with the
debug x86_64 SDK and a writable TMPDIR. The protocol test checks real local
streams, peer credentials (also injected mismatches), bounded UTF-8,
framing, timeout and ABI 102 refusal. In restricted sandboxes add
`--model-sockets` to omit pathname binding and model SO_PEERCRED and send
over a socket pair. Run without it to qualify those system calls.

## Engine

Start `pinyin [--dict PATH]` in the session with OK_DESKTOP (decimal),
XDG_RUNTIME_DIR and HOME. It takes the exclusive role before opening user
files or touching the socket. Exit 3 means the role is taken. The default
dictionary and learned words use the same paths and formats as
[wlime](DESKTOP_APPS.md#wlime-appsguiime). No text or key tracing.
The session starts in English. Ctrl+Space switches the engine, committing
the current spelling as letters. A new field keeps the mode and learned
words but resets the spelling, selection and punctuation state. The
preceding digit in surrounding text keeps periods and colons literal.
Native v1 uses press and repeat requests only. The Wayland panel and
Shift-release shortcut are separate.

At most eight nonblocking streams are open. The engine buffers one fixed
request per stream, checks its credentials and generation before changing
composition, and closes on a short response write. An incomplete first
request expires. A second stream cannot resume an existing composition.
A client that loses a completed reply may still have taught the dictionary
a choice or toggled the session mode. Only the client applies edits.

The hosted engine test drives the production ranker with a two-word
dictionary, fragmented requests, replay, a second stream, a lying peer,
a locked desktop and a change of field. It also builds and starts the
native executable without an authorized role. The session test runs the
engine poll loop in a child with simulated admission, a stalled peer, a
false field claim and a real request stream. It checks desktop shutdown,
0600 learned words, reload and recovery of a damaged file.

## lib/gui integration

The native desktop build sets `OK_GUI_NATIVE`. The window loop connects
the existing text callbacks when creating the toplevel. The terminal
supplies only the cursor position. Settings uses the widget callbacks
but currently has no text entry. The lock layer forwards the enrollment
name alone, subject to service authorization. The proposed role excludes
the greeter desktop, so even this field types locally under that policy.
Both password controls always stay local. No callback pair, or a false text_state
result (including GUI_SECRET), means no activation or disclosure. The
application's field counter can start at zero. Never send it over the wire.

1. Call `gui_text_input_attach` with the borrowed program fd, toplevel
   number and size before dispatching events. Feed each window record to
   `gui_text_input_event` first. Skip normal dispatch if it returns true.
2. Translate KEY as usual. Give `gui_text_input_key` each translated press,
   release and repeat before the application's key handler. Pass a key to
   the application exactly when the return is zero. Match releases locally
   to their presses, including across focus changes. Stop repeat on focus
   loss, a change of widget and SYNC_LOST.
3. The event hook finishes pending letters before focus loss, a parent
   button press or wheel, Tab, close or loss of sync. Tab and Shift+Tab go on to the
   application to move focus. Call `gui_text_input_finish` **before**
   other operations that can replace a field or move the caret (e.g.
   paste). A callback can edit only the currently named widget. If an
   application has already reset the field, the old preedit is cancelled
   and no edit is sent to its successor.
4. Poll `gui_text_input_fd` for POLLIN and hangup, rebuilding the poll set
   each turn. Call `gui_text_input_sync` on wake and after application
   changes. Finish before closing the document, then `gui_text_input_free`
   before closing the window fd.

For each accepted preedit the client keeps the literal letters locally,
including apostrophes and accounting for Backspace. On failure it closes
the stream, commits those letters once to their original field and passes
the unanswered key once. A late answer has no recipient. After a failed
exchange the next second of keys bypasses the engine, except Ctrl+Space
which can retry immediately. At the spelling limit finish the 48 letters
before starting the next. A digit outside the displayed choices finishes
the spelling and passes through.

The hosted client and production engine run against a modeled field
authority and paired streams. The random oracle compares every document
and visible spelling with an independent sequence of literal keys and
explicit conversions after each of 32,000 actions, including focus changes,
passwords, lock, engine restarts and missing requests and replies. This
checks keys delivered to lib/gui. The kernel can drop input before delivery
on queue overflow. SYNC_LOST ends the composition and press history.
A separate test drives Tab from a composing GUI_ENTRY to GUI_SECRET,
types keys there including Ctrl+Space, and checks that no new connection
or request reaches the engine until focus returns.

## Candidate popup

The program draws the numbered page received with an edit, using its own
fonts. It creates an ordinary OK_WINDOW_KIND_POPUP on the parent's fd,
positions it below the caret or above near the parent's bottom, and limits
its origin to the content area. Placement uses parent coordinates. ABI 102
does not give programs global screen bounds. Each new page or position gets
a new window number, one mapped XRGB picture and one PRESENT. Destroying
the popup retires its picture. Failure leaves keyboard selection usable.

Feed events for the popup to the text input too. A left press selects a
numbered row and the wheel changes page. Ignore events for old window
numbers. No key is sent to the application for a popup click. Dismissal
finishes the spelling. No popup survives the activation in lib/gui.

The hosted test supplies fixed font metrics and a window service model
with a padded pitch and a real shared mapping. It checks placement,
presentation, obsolete clicks, selection, dismissal and allocation failure.
Verify actual focus, stacking, clipping, pixels and lock in the guest.

## Shared hosted session

Build the native desktop with `desktop-host-test` and the compositor
with `tools/build_compositor.py host`. Use the same exported SDK that
built the native desktop. Run with a writable TMPDIR.

```sh
xmake native-session-host-test --desktop=NATIVE_HOST_OUTPUT/build \
    --host=COMPOSITOR_HOST_BUILD --kernel-sdk=SDK
```

The test runs all eight application entry points and the pinyin main
loop in separate processes. The bridge serves the compositor host build's
unmodified `wlgrow` over a socket pair. A shared model controls focus,
generation and frame delivery. It uses memfd pictures, paired streams,
modeled credentials and admission, a simulated enrollment response and
a check on bytes destined for the PTY. It allows the enrollment name
to exercise password exclusion independently of manager policy.

The script selects a candidate, moves focus mid-word, types into Files
and the terminal, visits both passwords and Settings, suspends the engine
during composition, then stops it while a field is idle. It checks the
resulting edits, the bridge client's three pictures and program closure,
including the editor's unsaved-change prompt. Device access, actual peer
credentials, lock isolation and scanout still require a guest.

## Build and guest gate

Wayland remains the default in `desktop-build`. The [native build](DESKTOP_APPS.md#native-programs)
includes the client in libokgui, plus `stage/bin/pinyin`, the dictionary and
licences. The standalone build below also works without a scanner.

```sh
xmake native-ime-build --arch=ARCH --mode=debug --kernel-sdk=SDK \
    --musl-build=MUSL --toolchain=TOOLS --out=NEW_DIR
```

Use the same profile, compiler and mode for all inputs. The command accepts
all ten profiles and both modes. Supply the desktop build's `--ppc-clang`
for ppc and `--softfp-build` and `--softfp-manifest-sha256` for mips64.
The manifest records the sources, SDK, musl, compiler, commands and outputs.

For standalone client builds use `-DOK_GUI_NATIVE` and link
`lib/libtextinput-native.a` with the toolkit's common objects (canvas,
text, keymap and UTF-8). Omit the Wayland textinput.c. Use
`stage/bin/pinyin` with the desktop's existing fonts and pinyin.dat.
This build does not change image selection or session startup. The hosted
gate builds the same components, links the client tests against the archive,
checks for Wayland references and rejects a mismatched SDK profile.

On each guest check direct typing on ABI 102. With the field-capable SDK
and window loop, check the engine's designation, another user's denial,
a second engine, Ctrl+Space and `nihao` + Space in an editor and terminal.
Click choices, change focus mid-word, type a password, lock and unlock,
kill or suspend the engine mid-word, then resume or restart it. Check that
late answers do nothing, typing continues and the original window alone
receives the spelling. Confirm that learned words survive a clean restart.
