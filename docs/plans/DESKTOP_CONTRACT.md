# Desktop session contract

Status: agreed interfaces for the parallel desktop branches; it replaces the
interface table and socket names of [DESKTOP_SESSION](DESKTOP_SESSION.md)
where they differ. A branch that needs a change edits this file in the same
commit and tells the integration branch (`feat/desktop-session`). Refused or
malformed input is always an error, never ignored.

## Processes and identities

This contract describes the Wayland desktop. On the default
[native desktop](../SEAT_SESSION.md#native-windows), sessiond starts
applications in the user's job. It supplies `OK_DESKTOP` and, only with
the optional bridge listening, a relative `WAYLAND_DISPLAY` under
`XDG_RUNTIME_DIR`. Native programs keep using the window service.

| Process | Personality | User | Started by |
| --- | --- | --- | --- |
| `seatd`, `sessiond` | native | root | PID1 |
| `compositor` | Linux musl | `display` (uid/gid 71) | PID1, notify service after `seatd` |
| `wlgreeter` | Linux musl | `greeter` (uid/gid 72) | `sessiond` |
| `wldesktop` (session leader: panel, launcher, wallpaper) | Linux musl | the user | `sessiond` |
| applications | Linux musl | the user | `wldesktop` |

The compositor never runs as root and never starts clients in this mode; only
`sessiond` changes credentials. (`--exit-with-client -- CLIENT` stays for the
gates.) Service manifests carry no arguments, so the compositor's no-argument
defaults are the session mode.

## Wayland sockets

Directory `/run/wayland`, owned by `display`, mode 0711, created before the
compositor starts by whoever has the right to (`sessiond` or PID1's setup).

- `/run/wayland/greeter`: accepts only peers with the greeter's uid.
- `/run/wayland/session-N`: accepts only peers with session N's uid.

The compositor checks `SO_PEERCRED` on accept and closes any other peer.
Clients get `WAYLAND_DISPLAY` as the absolute path and
`XDG_RUNTIME_DIR=/run/user/UID`. A client belongs to the session of its
socket: surfaces, focus, selection and the task list never cross sessions.

## Compositor control: `OKCOMP1`

`/run/wayland/control`, root peers only (`sessiond`), one persistent
connection; a new connection replaces the old one. One LF-terminated ASCII
line of at most 160 bytes, canonical decimals, answered in order.

| Request | Reply | Meaning |
| --- | --- | --- |
| `OKCOMP1 GREETER uid=U` | `OKCOMP1 OK display=PATH` | open the greeter socket; its lock layer is shown while no session is active |
| `OKCOMP1 START id=N uid=U` | `OKCOMP1 OK display=PATH` | open session N's socket and make it active; the greeter is hidden once the session maps its first surface |
| `OKCOMP1 LOCK id=N` | `OKCOMP1 OK` | reply only after a frame without session content was presented |
| `OKCOMP1 UNLOCK id=N` | `OKCOMP1 OK` | show the session again |
| `OKCOMP1 END id=N` | `OKCOMP1 OK` | close toplevels, 5 s grace, then destroy the clients and the socket |
| `OKCOMP1 STATUS` | `OKCOMP1 STATUS active=N locked=0\|1 greeter=0\|1 sessions=N ready=0\|1` | active session and its first surface |

Errors: `OKCOMP1 ERROR code=NAME` with `invalid` (not a request), `unknown`
(no such session, or a lock or unlock while it is ending), `exists` (a session id in use, a greeter
of another uid), `busy` (eight sessions) or `failed` (a system call; the
compositor logs its errno). A line over 160 bytes also ends the connection.
A repeated `END` waits for destruction without restarting the grace period.
Unsolicited: `OKCOMP1 EVENT ready id=N` (the session mapped its first surface)
and `OKCOMP1 EVENT idle seconds=N`, at every whole minute without input while
a session is shown: the compositor only reports, `sessiond` decides when to
lock. Loss of the control connection changes nothing on screen: a locked
session stays locked. While locked, no input reaches the session and no
session pixel is composed.

Details both sides rely on:

- `GREETER` with the same uid again, `LOCK` of a locked and `UNLOCK` of an
  unlocked session answer `OK`. `UNLOCK` makes its session the active one.
- `LOCK` hides the session at once and answers after a frame composed later
  was presented; a lost vblank does not count, the frame is presented again.
  While the compositor does not hold the seat (`seatd` gave it to another
  client, or the rescue chord took it) nothing of the session is on the
  screen, and the first frame after the seat returns is composed without it,
  so `LOCK` answers at once then.
- `STATUS locked=` is the active session's; `greeter=1` means its socket is
  open. `active=0` after the active session ended: the greeter is shown.
- A session whose last toplevel closed before the 5 s are over ends then.

## Sessions: `OKSESS1` additions

`/run/sessiond.sock`, the existing line protocol; lines with a secret may be
up to 512 bytes. Secrets are lowercase hex, never logged, cleared after use.
Verification (PBKDF2, 600000 rounds, slow under emulation) runs in a child so
`sessiond` keeps serving.

| Request | Peer | Reply |
| --- | --- | --- |
| `STATE` | any | `OKSESS1 STATE accounts=unconfigured\|ready greeter=0\|1 active=N` |
| `USERS` | greeter | `USER uid=U name=NAME` lines, `END` (empty means unconfigured, errors never imply an empty list) |
| `ENROLL user=NAME secret=HEX [locale=en\|zh]` | greeter, only while unconfigured | `OK` |
| `ENROLL_LOGIN user=NAME secret=HEX [locale=en\|zh]` | greeter, while unconfigured or completing root-only setup | `CREATED id=N` after account publication and desktop exec |
| `AUTHENTICATE user=NAME secret=HEX` | greeter | `CREATED id=N`, `ERROR code=denied` after a fixed delay |
| `APPEARANCE id=N look=LSW` | running graphical leader with matching uid and pid | `OK` |
| `LOCK id=N` | the session's uid or root | `OK` |
| `UNLOCK id=N secret=HEX` | greeter | `OK` or `ERROR code=denied` |
| `LOGOUT id=N` | the graphical session leader or root | `OK` |
| `FAULT app=ID signal=N` | Wayland graphical leader with the session uid | `OK` on submission to logd, or an error |
| `SHUTDOWN`, `REBOOT` | root, the greeter without a graphical session, or the graphical session leader | `OK`, then the orderly PID1 path |
| `WATCH` | any (own sessions; root and greeter see all) | `OK`, then `OKSESS1 EVENT created\|locked\|unlocked\|ended id=N` and `OKSESS1 EVENT shutdown` lines until close |

For graphical login, `CREATED` requires an acknowledgment from the new
desktop executable. Only the leader inherits `OK_DESKTOP_START_FD`. It
writes `R`, removes the variable and waits for `G`, which sessiond sends after
the complete `CREATED` line. EOF alone or a late reply fails the launch, and a
desktop that reads EOF instead of `G` exits. Setup or exec failure
returns `ERROR code=failed`. The first surface is a separate compositor event.
The server must send the complete `CREATED` line before publishing the session.
Losing the requester cancels password work before write permission and
prevents launch. Committed accounts remain. If setup stopped after publishing
`root` and before staging the first ordinary user, `ENROLL_LOGIN` requires
the current root password and creates only the ordinary account. Both
accounts start with the same password.

One request per connection; `sessiond` closes it after the answer. `LOCK` is
answered when the compositor confirmed the lock and `LOGOUT` at once. Error
codes: `denied`, `unconfigured`, `configured`, `name` (an account name that is
not available), `busy` (another check or a session is running), `display` (the
compositor is gone or refused), `not-locked`, `no-session`, `permission`,
`invalid`, `shutdown`, `accounts`, `failed`. Whatever is not `OK` or `CREATED`
granted nothing.

One graphical session exists at a time. `sessiond` runs one greeter: in login
mode while there is no session, in lock mode while one is locked. It ends the
greeter with SIGTERM once the first surface is shown or the session is
unlocked. After five minutes without a first surface, sessiond checks
`STATUS`. A matching active session with `ready=0` gets another five minutes.
A missing session or no reply within 30 s ends the launch and restores the
login greeter. If the compositor fails to confirm
removal within 30 s, sessiond kills it and PID1 restarts it. Reconnecting
does not extend the launch, confirmation or removal deadlines.

The greeter learns its mode from its environment and events:
`OK_GREETER_MODE=login|lock` and, for lock, `OK_SESSION_ID=N` and
`OK_GREETER_USER=NAME`, the account that locked it. Only the lock greeter
receives the session's optional `OK_GREETER_LOOK=LSW`, also sent as
`look=LSW` on the greeter's `locked` event. The three digits encode language,
name style and wallpaper [as defined by OKSESS1](../SEAT_SESSION.md).
Login and locks without a valid triple use the system settings.
Every graphical session process gets `OK_SESSION_ID`, `HOME`, `USER`,
`LOGNAME`, `PATH`, `SHELL`, `LANG`, `WAYLAND_DISPLAY`, `XDG_RUNTIME_DIR` and
`XDG_SESSION_TYPE=wayland`, its own kernel session (`setsid`) and process
group. A dead greeter is restarted (with back-off); a dead session leader ends
the session. A dead compositor ends every graphical session, then PID1
restarts it and `sessiond` starts the greeter: fail closed, never unlocked.

## Shell protocol

[`protocols/ok-shell-v1.xml`](../../protocols/ok-shell-v1.xml). The global is
advertised on the greeter's socket and on session sockets. One uid is one trust
domain: any client of a session may bind it, so it is not a boundary between a
user's own programs. The lock layer is the greeter's alone, and the greeter
gets neither another layer nor the task list (error `permission`).

The same XML defines `ok_display_v1`, a separate global. Mode changes
require the visible unlocked user session. A trial belongs to its requesting
object and expires in 15 seconds. The compositor saves confirmed dimensions
for the machine in `/var/display/size`. Sessiond prepares the directory for
the display user (0700), when writable.

What the XML leaves open, as the compositor does it: a layer surface's state
applies with `wl_surface.commit`; a zone counts only for a surface anchored to
one edge (with or without the two beside it); layer surfaces are placed on the
whole output, not inside other zones, and toplevels inside the zones. A
surface unmapped with a null buffer keeps its acknowledged size and may map
again without a new configure. An `exclusive` surface has the keyboard while
it is mapped, the topmost one first; afterwards it returns to the window that
had it. A click outside an overlay sends `dismissed` and still reaches what it
hit, so the panel's launcher button gets the click that dismisses the
launcher. Ids of windows that just closed are ignored, ids never given out are
an error.

## Other protocols

- Clipboard: `wl_data_device_manager` 3. `text/plain;charset=utf-8` is the
  required type. Selections are per session and are not offered while locked.
- Input methods: `zwp_text_input_v3` for applications, `zwp_input_method_v2`
  for the engine; see [Input method](#input-method). Never active for the
  greeter or a password field.
- Pointers: absolute devices reach clients as ordinary `wl_pointer` motion.

## Input method

This section describes the optional Wayland desktop. The native backend
uses [the field and socket protocol](../NATIVE_IME.md).

Applications use `zwp_text_input_manager_v3` version 1 (wayland-protocols).
The engine uses `zwp_input_method_manager_v2` and
`zwp_virtual_keyboard_manager_v1`, upstream XML from wlroots 0.18.2 (MIT),
in `protocols/` with their SHA-256 in `protocols/pins.json`; wayland-protocols
has no input-method protocol that carries a keyboard grab, preedit and a
popup without a panel of its own.

- One engine per session: a second `get_input_method` gets `unavailable`. The
  engine's keyboard grab takes keys only while a text input is active; keys it
  does not use go back through its virtual keyboard, which only the session's
  engine may create. An engine that exits releases the grab.
- The grab gets the release of exactly the keys whose press it got, and the
  modifiers only while a text input is active, the current ones at each
  activation. When its session leaves the screen (a lock, another session)
  the keys down in the grab are forgotten: the engine gets no release for
  them, and none for keys pressed at the lock screen and released after the
  unlock. Nothing the engine or an application sends while the session is
  locked reaches the greeter or a text input.
- After the `done` of a `deactivate` the engine first gives back the keys it
  still has, then sends an empty `commit` with that `done`'s serial. Until it
  arrives the compositor keeps later keys, at most a second, and an inactive
  engine may give back each press its grab got once: it goes to the surface
  with the focus by then. So a key pressed while a menu opens reaches exactly
  one surface, in order. A key the engine used for a composition ends with
  that composition.
- The compositor activates the engine for the focused surface's enabled text
  input, except when its purpose is `password` or `pin` or its hints hold
  `hidden_text` or `sensitive_data`, and never on the greeter's socket or
  while the session is locked. An application never enables a text input for
  a password field either.
- The candidate popup is composed above the session's windows, panel and
  overlays and below the lock layer, at the caret: under it, or above it
  where the output ends. A click in it does not move the keyboard focus.
- The engine is `/bin/wlime` (pinyin, native to this project). `wldesktop`
  starts it once per session, in the session's environment and process group,
  before other clients or after them; it exits with the compositor's
  connection, and with status 3 when the session already has an engine.
- State: Chinese (`中`) or English (`英`). A session starts in English.
  Shift pressed and released alone, Ctrl+Space, and the panel's `TOGGLE`
  switch it. The engine sends the label to the panel's indicator (`OKPANEL1
  IM label=...`, the indicator section) at every change and after connecting;
  without a panel it works the same.
- Learned words: `$HOME/.config/okgui/pinyin-learned`, replaced atomically; a
  file that fails its checksum is set aside as `pinyin-learned.bad` and
  learning starts again. Dictionary: `/usr/share/okgui/pinyin.dat`.

## Desktop entries

`/usr/share/applications/ID.desktop`, one per application, `KEY=VALUE` lines
and `#` comments: `ID=` (the file's stem, `[a-z0-9-]`), `EXEC=` (an absolute
path, optionally followed by arguments separated by single spaces; no shell,
no quoting), `NAME_KEY=` (display-name registry key), `ORDER=` (0 to 999), and
the optional `ICON=` (an icon of `lib/gui/icons.c`; the key by default) and
`APP_ID=` (the toplevel's xdg app_id; `org.obfuscationos.NAME_KEY` by
default). Image entries follow the registry's plain and fun names. The shell
skips and reports a missing or malformed key in an image entry.
[Store entries](../PACKAGES.md#store-launcher-entries) supply their own
English and Chinese labels and start an active export of their package.
`wldesktop` starts a program in the home directory with the session's
environment, inside the session's process group.

## Input-method indicator: `OKPANEL1`

The panel keeps a slot for the input method. `wldesktop` listens on
`$XDG_RUNTIME_DIR/panel.sock` (stream, mode 0600, the user's own). The engine
connects once and sends LF-terminated ASCII lines of at most 96 bytes:

| Direction | Line | Meaning |
| --- | --- | --- |
| engine to panel | `OKPANEL1 IM label=HEX` | show the label (UTF-8 as lowercase hex, at most two characters, for example `中` or `英`); `label=-` hides the slot |
| panel to engine | `OKPANEL1 TOGGLE` | the slot was clicked: switch the mode and send the new label |

A new engine replaces the old connection; EOF hides the slot. The engine tries
again when the socket does not exist yet.

## Desktop settings

`key = value` lines, read in this order, later files winning key by key:
`/etc/okgui/settings.conf` (the system's), then, for a user other than root,
`$HOME/.config/okgui/settings.conf` (the one written). Keys: `names`,
`locale`, `wallpaper` (`mountains`, `paper` or `plain`). A program that saves
one key keeps the lines it does not know. `wldesktop` watches the files and
follows a change at once.
