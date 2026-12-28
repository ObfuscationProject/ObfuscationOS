# Native text input

The window service routes physical keys. The native pinyin engine translates
them and owns its candidate window. Text, preedit and context travel on a
private Unix stream. Wayland remains the default desktop backend. The bridge
delivers keys to its Wayland clients and does not enroll their fields here.

## Interface and session startup

The SDK must export module ABI 103, UAPI 0.23.0, window interface version 3
and scene-aware display presentation. Every connection uses CONNECT version 3
and the same 56-byte event, including the full 64-bit field. A version
mismatch fails startup. Native desktop and window compositor build manifests
record `kernel_sdk_abi` and `window_version`. Admission requires the two
integer values 103 and 3. Direct input remains available without a running engine.

The native desktop build stages the musl session service from
`apps/sessiond/native.c` as `/bin/native-session`. After authentication
a root launcher runs `native-session UID GID USER HOME [DESKTOP]`.
The manager looks up the desktop by role and user with GET_DESKTOPS.
Specify a number when there are multiple matches. An explicit number
must match. Only an unambiguous absence without a number permits creation.
The manager shows a new desktop after observing its designated shell
and READY. Adoption preserves visibility, lock, pending cover and the
connected engine. It never unlocks. A successor replaces an inherited
shell using its generation. A manager exit leaves the desktop intact.

The optional `--greeter` prefix selects the isolated greeter role with
its own non-root account and no engine. This launcher supervises one
selected desktop. It does not implement authentication, switch the
default Wayland image or provide concurrent login sessions.

The root parent owns applications and forks a separate manager. That
worker opens the manager connection itself. On worker loss the parent
keeps its application children and restarts the manager with the bound
desktop number. Until the first SHOW_DESKTOP succeeds the parent
remembers the startup request. An observed show, lock, pending lock or
blank cancels that request. A newly started owner never shows a hidden
desktop it discovers. A new service after parent loss can recover windows
but cannot adopt unrelated PIDs as children. The process job check
remains unavailable.

The manager reads whole v3 records, drains through EAGAIN and refreshes
GET_DESKTOPS after changes and on a supervision timer. It uses the observed
64-bit generation for RETIRE_SHELL when a shell is unresponsive. A stale
retirement triggers a fresh query. It reaps exited children before replacement
and revokes failed grants. A child that ignores SIGTERM receives SIGKILL
after a two-second grace period. Both children drop supplementary groups,
GID and UID before exec. Shell programs inherit the desktop number and
`/run/ok-desktop-UID-DESKTOP` as their private runtime directory.

1. Make a private nonblocking close-on-exec Unix stream socket pair.
   Fork a child, close the unused ends and keep just the child's end
   across exec as descriptor N, N >= 3. Keep the manager connection out
   of the child. Run `pinyin [--dict PATH]` as the desktop user with
   `OK_IME_START_FD=N` and `OK_DESKTOP` set to the positive decimal desktop
   number. Set `HOME` and an absolute, per-desktop, user-owned mode 0700
   `XDG_RUNTIME_DIR` shared with its programs. The dictionary defaults
   to `/usr/share/okgui/pinyin.dat`.
2. After exec the child takes an exclusive nonblocking flock on
   `$XDG_RUNTIME_DIR/ime.lock` before asking for designation. It keeps
   the open through process exit, so a suspended opener cannot resume
   publication over a newer listener. Before opening the window device
   the child sends one ASCII `R`. Wait for
   this byte on the private channel. Use the live child PID from fork.
   On the root manager's own connected `OK_WINDOW_ROLE_MANAGER` fd call

```c
struct ok_window_designate method = {
    .size = sizeof(method),
    .desktop = desktop,
    .flags = OK_WINDOW_DESIGNATE_NEXT_OPEN,
    .pid = (uint32_t)child
};
int result = ioctl(manager, OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD, &method);
```

3. Only on success send one ASCII `G`. Keep the channel open for readiness. Close without
   granting on error, EOF or startup timeout. The child opens `/dev/windows`
   with `O_RDWR | O_NONBLOCK | O_CLOEXEC` and immediately calls
   `OK_WINDOW_IOC_CONNECT` for `OK_WINDOW_ROLE_INPUT_METHOD`. Only then does it load files and listen.
   It sends `S` and closes the channel after the listener is ready. The
   grant wait is bounded by a monotonic deadline of ten seconds.
   Exit 3 means busy. A denied or unavailable engine exits 1.
4. To clear the designation use the same manager ioctl with both `pid` and `flags` zero.
   Replacement uses a new child and the complete handshake. Stop and reap
   old children. SIGTERM requests an orderly final save. Revocation, hangup
   or desktop end ends service on that open. Lock or hiding a desktop
   retires its field. Never designate an engine on the greeter desktop.

The shell uses the same serialized exchange on `OK_SHELL_START_FD` with
DESIGNATE_SHELL, including the greeter. The shell sends S after CONNECT
and retains the close-on-exec stream. READY is separate and concerns
presentation of its root picture.

## Recipients and stream

Only a focused, enabled ordinary entry or editable document in a program
toplevel is eligible. Keep the local widget and its field counter for the
entire activation. A menu, password or change of recipient ends it.
Reset the local text field when replacing a document. Never activate on a
password, including during enrollment. The kernel denies greeter fields.

The terminal has no widget. Its text belongs to the program that reads the
PTY, and only the kernel knows when that changes. `apps/gui/terminal` binds
a field with `BEGIN_PTY_FIELD` and sends each conversion with
`WRITE_PTY_TEXT` and the field it was made for. The rules are in the
kernel's `docs/modules/window-service.md`, "PTY fields".

- While a program reads a hidden line the kernel refuses (ENXIO) and keys
  go to the program directly. The terminal asks again when the program
  prints something and once a second.
- A conversion is at most 256 bytes without control characters. One can
  wait at its place among typed bytes until the program reads. Its room is
  tried again after 10 ms, then at doubling intervals up to 640 ms, since
  POLLOUT only tells of a single byte.
- A conversion whose program is gone is dropped. It never becomes plain
  input and never goes to the next program.
- Scrolling back ends the field.
- Ctrl+Shift+P switches private input on and off, shown in the title bar.
  The kernel cannot recognize a password on a remote host or one drawn as
  stars. `OK_TERMINAL_PRIVATE` in the environment starts in this mode.

On the Wayland backend the terminal has no text field: the compositor's
text input knows nothing of hidden lines. Keys are always the program's.

Use a fresh nonblocking `$XDG_RUNTIME_DIR/ime.sock` stream per activation.
Both sides read `SO_PEERCRED`, require a matching effective UID and
positive PID, and pass the opposite PID to `FIELD_CHECK` on their own
window connection. After accept and credential checks the engine sends
one ASCII `R` on this stream. This byte carries no identity or text.
While waiting for it the program types directly, even if a stopped
engine still has a listening socket. After readiness the program
obtains a fresh 64-bit field from
`FIELD_BEGIN`. Check the live pair before sending context, acting on
requests or accepting proposals. Update the content-relative caret with
`FIELD_UPDATE` after activation and on geometry changes. A failed BEGIN
publishes nothing. Failed checks disclose no context. A new activation
always requires a new stream. The engine accepts at most eight and
expires incomplete bindings. A focused eligible field wakes the poll loop
to retry a failed connection after one second, even with no application timer.

Protocol version 3 uses fixed, native-endian records defined in
`textinput_protocol.h`. Client packets are 1584 bytes, replies 1832.
Each names the window, field, version, kind, size, sequence and serial.
Client sequence starts at one and increases per packet. A proposal
echoes the current context sequence. Reject stale, malformed or duplicate
packets. Read fragments without blocking and retire a short write.
Context contains up to 256 bytes on either side of a selection up to
1024 bytes, cut on UTF-8 boundaries. For longer selections use the
replacement start. Punctuation examines the digit before that edge.

## Ordered input

1. Drain window events in order. A new TEXT_FIELD pair replaces the engine
   binding. An update to the same pair moves the caret. A zero pair
   resets it. The program sends CONTEXT_READY with serial zero on binding.
2. On a kernel KEY press the engine uses the keymap and the current
   context. It sends a PROPOSAL for that serial. The program validates
   strings and reserves the complete replacement before answering STAGED
   or REJECTED. Activation waits for selection drags to finish. A prepared
   edit holds its range, revision and undo storage until application or
   explicit cancellation. Adjacent typed insertions reserve the joined undo entry.
   Preedit alone never removes a selection or changes undo.
3. The engine calls RETURN_KEY once for the press. A rejected replacement consumes
   the choice key and keeps the previous spelling and selection. Only a matching KEY_CONSUMED marker or
   KEY_FORWARD confirms an edit. Apply it once to the original widget
   before any forwarded key. A plain forward needs no proposal.
4. Finish any requested paste on its original target before acknowledging
   a forwarded shortcut. After dispatch, send fresh context for that serial and acknowledge
   KEY_DISPATCHED if still in the field. Otherwise END the old field.
   Never acknowledge a direct key, recovery or release. Track releases
   by press serial. REPEAT_STOP cancels that timer without delivering a
   release. Drain queued releases before firing repeat. Suppress repeats
   during composition and staging. Each local repeat sends REFRESH with
   serial zero. If it crosses an unacknowledged proposal the client ignores
   the old sequence and the engine recomputes the held key.
5. Tab, owner buttons and wheels retire interception in service order.
   Process the entire input batch before the next BEGIN. Focus loss,
   replacement, sync loss and lock cancel composition. Discard stale
   events even if copied into the same batch. Reset never commits letters.
6. The kernel resolves unanswered input on engine death, queue pressure
   or a one-second stall. On stream failure stop taking proposals and
   retain a staged edit through its ordered decision, recovery or reset.
   A recovered key has its old field and zero decision. Drop the edit and
   type the original key once. There is no local key timer or replay.
   Keep the old binding through its ordered reset even if the engine
   observes retirement first. Ordinary focus transfer needs the paired
   service to recover unanswered presses to the old live owner before
   focus-out. The original ABI 103 implementation cancels them. Lock,
   desktop withdrawal and owner destruction must still cancel offers.

## Engine and candidates

Ctrl+Space switches modes. An application command finishes outstanding
letters before passing the shortcut. New fields keep the session mode
and learned words. Spelling, selection and quote state belong to a field.
A key proposal uses a private copy of mode, spelling, candidates and
learning. The engine publishes its changes only on the matching context
after dispatch. Rejection or retirement discards the pending effects.

Only the desktop engine opens candidate fonts. It creates KIND_CANDIDATE
for the current field and waits for CONFIGURE. Use the resolved width
and height for the picture and full-row hit testing. Ignore obsolete
windows. Clicks and wheel pages return POINTER edits on the current
stream. The program replies with POINTER_ACCEPTED or POINTER_REJECTED
and current context. Acceptance publishes pending effects. Rejection keeps
the old spelling and page. Pointer actions generate no key decision. Dismissal commits nothing.
Actions received while waiting for context run in order before the next key.
An unchanged page retains its window. Replaced pages invalidate old clicks.
Each action names the activation, window and page generation. Recheck all
three after every context reply, including between actions in one batch.
The candidate can use the engine's protected picture. FRAME paces redraws.
Transient drawing failures retry after 16 to 256 ms. After six pressure
failures wait for configure or release.
A retained picture keeps its hit geometry until a replacement is accepted.
Only BUFFER_RELEASED frees a live buffer for reuse. Destroy a dismissed
or replaced window immediately, even with a frame outstanding.

The engine uses the same dictionary and learned word formats as
[wlime](DESKTOP_APPS.md#wlime-appsguiime). A single child saves a snapshot
to `$HOME/.config/okgui/pinyin-learned` while the parent continues to
serve. The child closes service descriptors. A later edit stays dirty.
The engine takes the exclusive `pinyin-learned.lock` before loading.
A snapshot inherits that open, so a replacement encountering a surviving
writer must retry startup. Each save owns a separate temporary file.
On exit wait for the writer and flush before releasing ownership and
the window role. Damaged or oversized data moves to `pinyin-learned.bad`.
Load failures disable persistence for that run. Failed snapshots mark
the words dirty for another attempt.

## Hosted checks

```sh
xmake native-ime-host-test --kernel-sdk=SDK --sanitize
xmake native-ime-host-test --kernel-sdk=SDK --sanitize --model-sockets
```

Use an exported debug x86_64 SDK and writable TMPDIR. The second command
models restricted socket operations. The admission and manager
tests exercise real fork and exec, withheld grants, interrupted ioctls,
startup failure, reaping, replacement and stale shell retirement. The model substitutes restricted
socket operations and tests both peer checks, stale bindings, partial
records, recovery, ordered dispatch, candidate pictures and persistence.

## Shared hosted session

Build the native desktop with `desktop-host-test` and the compositor with
`tools/build_compositor.py host`. Use the SDK that built the native desktop.

```sh
xmake native-session-host-test --desktop=NATIVE_HOST_OUTPUT/build \
    --host=COMPOSITOR_HOST_BUILD --kernel-sdk=SDK
```

The model runs eight application entry points, a bridge with unmodified
`wlgrow` and a separate engine. It models the seat,
admission, credentials and delivery with real streams and mapped pictures.
It exercises editor and Files conversion, terminal fields and password
input, focus changes, suspension, recovery, engine exit and program closure.

## Build and guest gate

The [native desktop build](DESKTOP_APPS.md#native-programs) links the
client into libokgui and stages graphical `pinyin`, dictionary and licences.
The standalone transport build supplies the client archive and a keyboard-only
engine without the desktop font libraries.

```sh
xmake native-ime-build --arch=ARCH --mode=debug --kernel-sdk=SDK \
    --musl-build=MUSL --toolchain=TOOLS --out=NEW_DIR
```

Match SDK, musl, compiler, architecture and mode across all ten profiles.
Supply `--ppc-clang` for ppc and `--softfp-build` with
`--softfp-manifest-sha256` for mips64. Validate the new SDK export before
enabling distribution builds. Check image linkage, rootfs staging and
direct typing without an engine. Check the real designation,
wrong peers, greeter denial, lock and restart. Convert `nihao` in the
editor, click and resize candidates, change focus while holding keys and
exercise both passwords and a PTY with echo off. Stop and kill the engine
mid-word. Verify ordered direct recovery, no duplicate text, no stale
picture or preedit and no private input on the stream.
