# Desktop shell (WT3.5)

`wlgreeter`, the login and lock screen, and `wldesktop`, the desktop: the
wallpaper, the panel with the launcher and the task list, the power menu and
notices. They are static musl programs on okgui (docs/DESKTOP_APPS.md), built for native
windows by default or as Wayland clients,
in the look of docs/design/ART_DIRECTION.md. See [the native session](SEAT_SESSION.md#native-windows)
and the [Wayland contract](plans/DESKTOP_CONTRACT.md) for their interfaces.
In a fresh install the
names are plain and the desktop is 桌面 / Desktop (docs/NAMING.md).

## Native windows

The [native build](DESKTOP_APPS.md#native-programs) uses a manager-selected
desktop. The greeter runs only on its dedicated desktop. The manager selects one shell connection for each, with shared watches and timer.
The client subscribes to output changes and waits for a nonzero extent
before laying out the first form. Each surface waits for its own configure.

The background anchors to all four edges. The background or greeter lock
can take the shell's protected picture for full output coverage.
Further pictures use ordinary space while that picture is held.
Full output coverage needs a suitable manager mode.
The greeter still requires a separate isolated desktop. The top panel reserves 34 pixels after
its first accepted picture. Updating the clock repaints only the panel.
Menus and confirmations use exclusive overlays. Notices leave focus alone.
An outside press closes the overlay and its serial prevents reopening it
on the same panel button. The greeter takes the exclusive lock layer.
Only the manager can isolate, show or lock desktops. READY means a root
picture was presented. It cannot prove scanout, completed lock coverage
or successful startup of other programs.

The shell follows the service cursor up to 256 toplevels, refreshing on
list changes. A reused slot removes the previous full ID. Activation,
minimization and close use the geometry, full ID and state of the last
completed panel frame. Clicks on vanished tasks do nothing. Focus, minimized state and
unresponsive status come from the service. Process inspection in
`wltasks` is separate.

The native build stages Pinyin. Session management owns its startup and
authorization. The greeter suppresses password frame digests. Passwords
stay out of [native text input](NATIVE_IME.md). The manager is
[sessiond](SEAT_SESSION.md#native-windows).

## Closing windows and leaving a session

The desktop and greeter ignore an ordinary frame close. A task close
asks just that program. The editor keeps dirty text until a fresh Ctrl+Q
confirms a completed warning frame, even after several close requests.
Terminal uses the same warning and confirmation before signaling a live
program. Cancelling or repeating Close leaves the PTY alone.

Log out, Restart and Shut down start on Cancel. The affirmative action
asks each listed window to close once. Desktop keeps dispatching input
but blocks launches while asking, waiting and requesting teardown.
Until enumeration completes, or after overflow, the window count is
unknown. The panel and direct children cannot establish session membership.
The shell has no count of all processes in the session. When the last
window closes, or after five seconds, a separate warning offers Force exit with Cancel selected.
Only explicit force consent can end a session with an unknown count.
Force exit requires fresh input after the warning frame completes.
On native connections, the toolkit defers presentation callbacks and the
next draw until reads reach EAGAIN, even across a full dispatch quota.
This keeps older Ctrl+Q and Ctrl+W presses from confirming an editor
warning and older Ctrl+Shift+Q presses from closing a busy terminal tab.
A frame callback cannot establish physical scanout. Only an explicit
force decision accepts loss of unsaved work.
On native desktops the root session service owns the programs. A shell
requests launches, lock, logout, restart and shutdown on its private stream.
The manager checks the observed desktop, shell PID and generation
before forwarding a launch or accepting a session action. Programs
start with the account's credentials and environment. Retiring the
shell or losing its stream leaves them running. After explicit logout
the manager retries END_DESKTOP while display retirement is pending,
then the owner stops and reaps its application children. A failed lock
leaves the session alive. For Restart and Shut down, `sessiond` checks
the shell request and starts the power sequence through PID 1.

On Wayland sessiond accepts ordinary logout and power requests for a graphical
session only from its leader. A lock greeter must unlock first.
An administrator ending a session, service loss or a fatal signal can
still terminate programs without this exchange.

## Wayland processes

```
 sessiond (root) --- OKCOMP1 --- compositor (ok_shell_v1)
   |  OKSESS1                       |            |
   +-- /bin/wlgreeter (greeter) ----+ lock layer |
   +-- /bin/wldesktop (the user) ----------------+ background, panel, overlay
          +-- the user's programs, in the session's process group
```

Neither program decides anything about accounts or sessions: they show state
and send requests. A greeter that dies never unlocks anything, and a desktop
that dies ends its session; `sessiond` sees to both.

## okgui's shell part (lib/gui)

| File | Content |
| --- | --- |
| `shell.h`, `shell.c` | `gui_shell`: layer surfaces of `ok_shell_v1` with keyboard, pointer, damage and frame callbacks; the toplevel list with activate, minimise and close; watched descriptors and a timer in one `poll` loop. `GUI_TRANSPARENT` is the colour that becomes a transparent pixel (rounded corners and shadows over the desktop) |
| `shape.c`, `icons.c` | antialiased shapes by 4x4 subsamples in integer arithmetic; the icon set, generated by `tools/desktop/icons.py` (a tools test compares) |
| `wallpaper.c` | the wallpapers `mountains` (default), `paper` and `plain`, drawn for any output size; the seal |
| `secret.c` | the password buffer: fixed storage, wiped with writes the compiler keeps on clear, on submit and on exit |
| `repeat.c` | key repeat, from the compositor's `wl_keyboard.repeat_info`, for windows and layers; a repeat waits for two round trips to the compositor (`pace.c`), so a tap acts once while the client or the compositor is late |
| `names.c` | settings of the system and of the user (below); `gui_text(en, zh)` picks a string by the locale |

A password field (`GUI_SECRET`) draws dots, takes no input method, and offers
nothing to the clipboard. The keyboard defaults to US. First start after installation
also offers UK ASCII punctuation. A password takes 1–128 printable ASCII
bytes. Extra keystrokes count as overflow and prevent enrolment,
login and unlocking. Backspace removes excess characters first. Ctrl+U
clears the field. A first account name takes 1–31 characters, starting with
`a-z` or `_`, followed by `a-z`, `0-9`, `_` or `-`.

## wlgreeter (apps/gui/greeter)

`wlgreeter [--sessiond PATH] [--font-dir DIR]`, on the lock layer of the
greeter's own socket, with exclusive keyboard focus.

| Mode | Screen |
| --- | --- |
| starting | "waiting for the login service"; one greeter-only `USERS` snapshot, retry on the next tick after failure |
| enroll | no account yet: name, password, password again; one `ENROLL_LOGIN` makes the user and the administrator `root`, opens the user's session, and both fields are wiped at send |
| login | the accounts (more than one: a list, on the first ordinary user), the password field |
| lock | the account that locked the session and its password field |
| opening | after a success, until the compositor shows the session |
| power | shutting down or restarting |

On [installation media](INSTALLING.md), sessiond admits a temporary
`live` user only with the boot-created RAM marker. It starts the installer
as that user when the session is first shown. On the installed image the
greeter collects language, keyboard, time zone and background before the
first account. It offers networking before sending `ENROLL_LOGIN`.
A root-only snapshot opens the first-user form directly during setup.

The greeter waits for `END` before showing an account form. An empty snapshot selects
enrollment. Otherwise the list starts with the administrator. When only
`root` is listed, **Create account** opens the first-user form alongside the
option to return to login. Enter the existing root password twice. Sessiond
checks it and allows creation only before the first ordinary account exists
and with no pending change, except for [resumption of the original
setup addition](native-users.md#login-and-session-entry). An interrupted
reply is discarded and never enables enrollment. Escape can dismiss a
discovery error without cancelling the next retry. Idle enrollment and login
refresh every ten seconds, on `created` and when `WATCH` reconnects. This
also covers a console registration or late enrollment with no event.
A refresh uses a separate list until `END`, preserves the selected name
and waits while someone is typing, confirming power or awaiting a reply.
Only a complete `OKSESS1 CREATED id=N` line with one nonzero decimal
session ID opens the desktop. Extra fields and embedded NULs are invalid.
If the enrollment reply is lost or malformed, the greeter clears both
passwords and asks for the accounts again before offering either form.
An enrollment error survives discovery retries. An empty list restores the
error on the form. If an account exists, the login screen says so and asks
the user to try opening the desktop again. Sessiond cancels the launch
if the enrolling connection closes before it can send the whole reply.
A successful send cannot prove that the greeter read the reply.

A check may take many seconds under emulation: the button says what is
running with the seconds since it started, and the fields are closed. A wrong
password says so, empties the field and keeps the focus there. Caps Lock is
shown at the field. Restart and Shut down ask first; the lock screen does not
offer them, a session is ended by its own user. The button at the
bottom left switches between Chinese and English for this greeter only.
Resizing or switching languages restores the active form field, including
either password field during enrollment. A held key cannot repeat into
another field after a focus change or a layout rebuild.

A rebuild needs every field, button and account row. A failed language
change keeps the old form. A failed resize returns an error to the client,
which exits. If a mode change cannot build its form, the greeter wipes
the secrets, stops issuing requests and exits with an error. The supervisor
can restart it while the session remains locked.

`OK_GREETER_MODE=lock`, `OK_SESSION_ID` and `OK_GREETER_USER` start it as the
lock screen of a session. The optional `OK_GREETER_LOOK` supplies the session's
appearance. A running greeter gets the same choices with the `locked` event
on `WATCH`. Login starts in the last desktop's language. Selecting an
account immediately applies its language. The session leader's validated
appearance update lets sessiond publish only `en` or `zh` in two
root-owned 0644 files under `/etc/okgui`, `login-UID` and `login-last`.
The latter contains no user identifier. Missing or malformed hints fall
back to the system language. The greeter never reads home directories.
The core (`greeter.c`) is pure: calls go out through `gr_take`, replies
come in through `gr_reply` and `gr_event`.

Passwords: the bytes live in `gui_secret` buffers, go to `sessiond` as the
contract's lowercase hex and are wiped with the request buffer after the send.
Markers never carry them. A frame that shows dots reports `secret=filled
digest=-`, because its digest would tell the length. The compositor skips
surface, damage and scene digests for the entire greeter session, including
frames presented after a session switch.

## wldesktop (apps/gui/desktop)

`wldesktop [--sessiond PATH] [--font-dir DIR] [--entries DIR] [--net-state PATH] [--input-method PATH]`

When launched by sessiond, the shell acknowledges startup with `R` on
`OK_DESKTOP_START_FD`, an inherited socket that can be any valid descriptor
above standard error, and clears the variable. It waits there for `G` before it
opens a window or starts an application, and closes the descriptor. End of file
means that the login was given up; the shell then exits (failure code `start`).

On Wayland the session ends with its shell leader. On native windows
sessiond replaces the shell and retains the programs it launched.

### Native desktop controls

Tap Super to open the launcher. A chord using Super cancels the tap.
Super+P opens a keyboard menu for the panel, including window actions,
pin menus, the input method, sound, network, clock, power and actions
on a fault notice. Tab and Shift+Tab or the arrows move the visible
selection. Home, End and Page Up/Down also work in lists. Enter chooses
and Escape cancels. In the volume popup, Tab moves the focus ring between
mute and the slider. Type the first letters of a label to select a panel
action, a power option or a notification title. D is reserved for Do not
disturb in Notifications. Tab and Shift+Tab cycle through notifications.
Home and End jump to the boundaries and the page keys move by five.

Terminal, Files and Settings start pinned. Right-click a program in the
launcher or press Shift+F10 to open its menu. Use the menu to pin or
unpin it or to move a pin left or right. The shell edits the saved order under the settings
lock and closes an open program list when its pin order changes.
Up to nine launcher IDs are stored as
`pin1` through `pin9` in the user's settings. Super+1 through Super+9
activate or start pins in order, then activate tasks on the current
desktop. Narrow panels leave room for the task list. Super+P still lists
all pins. Hover over a task for 350 ms to see its picture. The clock opens
a calendar. The arrows browse months and the highlighted day is today.
Tab to Open Clock and press Enter, or click it to run the Clock entry.

Files, Text Editor and Picture Viewer each remember three recent paths in
the user's runtime directory. The list drops duplicate paths and stays out
of the settings file. A `NATIVE_DOCUMENT` message on the private shell
stream selects one of those readers by ID. Sessiond passes an absolute
path as a single argument, preserving spaces. Other IDs are refused.

Use the desktop number on the panel, the wheel over it, or Super+Ctrl+Left
and Right to change desktops. Add Shift to send the active window there.
Super+Ctrl+A toggles visibility on every desktop. The same controls are
in the window menu. **Settings → Desktop keys** selects two to eight
desktops. Reducing the count moves displaced windows to the last desktop.
Removing the current desktop also ends Show Desktop.
The shell minimises windows that are away and records which ones it hid.
Super+D shows the desktop and restores only windows hidden by the shell.
Restoring a window from the panel releases that claim. A later manual
minimise survives Super+D. Changing desktops dismisses the old menus and
previews. A click on a task from an older panel frame is ignored if the
window now belongs elsewhere.
The session still counts all windows for logout. Membership belongs to
one running shell and resets on shell replacement.

Super+E opens Files and Super+L requests a lock. While a program or document
is starting, the shell remembers a lock request from the shortcut or the
power menu. It sends one lock after the launch reply, even on failure.
Other desktop controls stay usable. The shell asks the user to retry a
second launch or logout after the first reply.

Hold Alt and tap Tab to cycle through local windows, including windows on
all desktops. Shift reverses direction. When the local switch preview
has keyboard focus, the arrows also cycle through windows. The preview stays up while Alt is
held. Release Alt to activate the selection or press Escape to cancel.
A focus change or input cancellation ends the switch without activation. Alt+F4 uses the application's normal close request, including
its unsaved changes prompt. Hover and switch previews use the native
[scene](WINDOW_COMPOSITOR.md#window-previews-and-sizing). A minimised
window without a picture still has a title.

Native okgui and the optional bridge interpret the same saved
[shortcut table](../lib/gui/shortcuts.h). Only physical codes that fit in
eight bits can form a chord. Native clients suppress the release paired
with a handled press by code and serial. A modifier delivered to the
program also reaches it on release, even when it accepts a switch.
A keyboard action for the
shell is one byte on `$XDG_RUNTIME_DIR/keys.sock`. The shell checks the
peer UID and compares its PID with the active task in a fresh enumeration.
It drops incomplete requests after 250 ms. The panel requests keyboard
focus while no program window is visible. Modal confirmations take
precedence. Window v3 supplies no global key subscription. Clients using
the protocol directly must participate to get these shortcuts. The
standalone Wayland backend keeps its own keyboard handling.

### Common shell controls

- **Panel** (34 px, along the top): the menu button; one button per window
  (click: activate, or minimise the active one; the x or the middle button
  closes; `+N` pages when they do not fit); the input method's label
  (`OKPANEL1`, hidden without an engine), the speaker, the network (`/run/netd/state`,
  with an interface lookup if unavailable), date and time and the power button.
  Click Network for the first address and router of each family. Settings
  lists additional addresses and routers. A down or unplugged link
  shows the offline icon even if addresses remain configured.
- **Speaker** shows a disabled icon without an active mixer. Click to
  open the volume slider, middle-click to toggle mute or scroll over it
  for five-point steps. In the popup use Left/Right, Enter for mute
  and Escape to close. The native toolkit also handles volume down,
  volume up and mute keys in the focused window. Window v3 sends these
  keys to the focused client, so other toolkits may handle them differently.
  The panel subscribes to master changes. If a subscription fails it
  checks every five seconds, or every second with Settings open.
  Opening the volume slider also requests current levels.
- **Launcher** merges the image's `/usr/share/applications` with
  [store launcher entries](PACKAGES.md#store-launcher-entries) in numeric
  order, then by ID. Each page holds up to nine programs at 640×480 and
  above. Click Previous or Next, scroll, or press Page Up or Page Down.
  Arrows, Home, End and Tab move the selection across pages. Type the
  beginning of a displayed program name to select it. Click a
  program or press Enter to start it. Escape closes the launcher.
  **Help** opens the [quick guide](RUNNING_THE_DESKTOP.md#quick-guide)
  in English or Chinese.
  The normal image has 15 entries, including Clock, Music, Help, About and Disks. The live
  installer adds its own entry.
  The shell grows its image entry list as it reads the launchers at startup.
  The first menu, surviving task or program fault triggers a package scan.
  A saved native panel pin missing from the image also triggers a scan so
  it appears before the first menu opens. The shell checks again at each menu opening and on subsequent
  inotify changes to `/var/pkg/txn`. The package manager clears this transaction
  after switching the active generation and updating exports.
  Install, removal, update and rollback
  take effect without a new session or another timer. For a new generation
  it reads the manifest, checks the declaration and picture hashes and
  decodes the bounded PNG as the desktop user. It reuses the entry and
  picture while the owner, version and device and inode of `info` match.
  Refresh still checks that the exact public export link resolves to the
  declared executable. The shell checks the generation, manifest identity,
  link and executable identity again before launch. A bad declaration,
  picture or inactive command drops only that entry. The combined list
  holds up to 512 entries. Image entries take precedence on duplicate IDs.
  A custom `--entries` directory is a self-contained image fixture.
  With a native menu focused, Print, Alt+Print and Shift+Print close the
  menu and start [Screenshot](DESKTOP_APPS.md#wlshot-appsguiscreenshot)
  for the screen, active window or rectangle. Confirmation dialogs ignore
  these shortcuts.
- **Power menu**: Lock acts at once. Log out, Restart and Shut down ask, say
  how many windows are open when known, and keep the focus on Cancel, so a bare Enter
  never ends the session. Confirmation requires a fresh key press or a
  completed click. Losing the pointer or keyboard focus cancels a held
  button without activating it.
- **Notices** appear at the top right without taking focus. Their short
  sound can be switched off in **Settings → Sound**. A failed
  launch or refused request stays for six seconds. A fault stays until
  the user chooses Open again or Close. If the launcher entry has gone
  stale, Open again refreshes once and retries with the same package owner
  and ID. If no active match remains, the shell reports the change.
  Close dismisses just that message. Each program has at most
  one place in the queue. The lock screen shows none of them.
- **Programs** start in the home directory with the session's environment
  and a clean descriptor table and signal state. On Wayland the leader reaps every
  child, its orphans too. On SIGTERM it sends SIGTERM to its programs, waits
  two seconds, sends SIGKILL, reaps without waiting and exits with 0.
  Sessiond reports processes that outlive the KILL once and keeps the
  session's resources until the last one is gone. The greeter does not show
  that yet. After a granted log out,
  restart or shut down the compositor closes the session before that signal
  comes: the lost connection then ends the leader the same way. The input method's engine
  (`/bin/wlime`, when the image has it) is started once, as the first of them.

The shell watches the system and user settings in their parent directories
on both backends. A replacement or write triggers a settings read and an
appearance report if needed. Queue overflow also triggers a fresh read.
The shell also watches the network report and the
[system time zone](time-service.md#system-time-zone). The panel and
calendar use the same libc conversion as the greeter and lock screen.
The clock checks the zone file once per minute even without a watch.
The shell retries missing watches every five seconds, or every second
while Settings is open. If the package watch fails, the open menu uses
that interval too.
It reads a changed network report even if the size stayed the same.
The shell stops at a complete set of interface, method, address and
gateway lines. A report without all four is read to the end within 4 KiB.
The shell and greeter load language, name style and wallpaper from the
same settings snapshot on each refresh.
The next clock minute, countdown deadline, notice expiry and close deadline can wake the
shell sooner. See the [hosted idle measurements](qualification/IDLE_WAKEUPS.md).

### Notifications

Right-click the panel clock for notifications on either backend.
Ctrl+Alt+N opens notifications from an okgui window. F8 works
from a shell menu. Up and Down browse the 16 most recent messages.
Enter reopens the sender when offered, Delete dismisses one and Esc closes
the list. D toggles Do not disturb. It suppresses popups while retaining
history. Gold beside the clock marks unread messages and grey marks quiet
mode. Both history and quiet mode belong to the current session.

Programs call GUI helper gui_notify in lib/gui/notify.h. The per-user
stream socket at $XDG_RUNTIME_DIR/notify.sock accepts one line per connection.
Send OKNOTE1, a space, O to offer reopening or - for no action, a space,
1–159 bytes of UTF-8 message and LF. The shell drops controls, invalid
UTF-8, unmatched peers and incomplete requests after 500 ms. It takes the
UID and PID from SO_PEERCRED and resolves the launcher from its child table
on Wayland or the private sessiond channel on native windows. The client
supplies neither a display name nor a command. Each launcher gets four
messages per ten-second window and the desktop admits sixteen overall.
Delivery is best effort. OKNOTE1 PANEL opens the history from the toolkit.

[Clock](DESKTOP_APPS.md#wlclock-appsguiclock) uses the same endpoint and
peer lookup. Only the built-in Clock launcher can read or change reminders.
The request is `OKCLOCK1 OP VALUE` followed by LF. G 0 reads the list,
A adds a local minute of day, T starts a duration in seconds and X removes
an ID. The private reply is a fixed `clock_snapshot` of native unsigned
64-bit fields. A lost reply leaves the outcome unknown. Read the list again
before retrying. The shell creates each due notification with a Clock
reopen action. Closing a window has no effect on this state. Ending the
desktop discards it.

Package changes and screenshot saves post results. Program faults use
the same history. The shell checks free space on / once a minute. It warns
at 5% available or below and rearms above 10%.

### Program faults

A launcher child that dies from SIGILL, SIGTRAP, SIGABRT, SIGBUS, SIGFPE
or SIGSEGV gets a notice with its current display name. Language and
name changes reach an open fault notice. Ordinary exits, including nonzero
statuses, and termination by HUP, INT, TERM or KILL stay quiet. The wait
status cannot distinguish a deliberately sent fault signal from a trap.
The service records the launcher ID and signal in the
[system log](SEAT_SESSION.md#native-windows). No file name, command line,
window title or account name is part of the report.

## Settings

`/etc/okgui/settings.conf` is the system's; every user but root also has
`$HOME/.config/okgui/settings.conf`, which wins key by key and is the file
written. A program that saves one key keeps the lines it does not know.
`wlsettings` chooses names, language and wallpaper.

Login keeps the system name style and wallpaper. The lock screen uses the desktop's current
language, name style and wallpaper, including on an idle lock or a greeter
restart. On both window backends the shell reports these choices at startup
and when they change, over [OKSESS1](SEAT_SESSION.md). Only the session's
leader can set them. The greeter reads the public language hints for
login and accepts only the three enumerated choices for lock. Missing or invalid choices leave the
system appearance in place. A lock never waits for a settings report.

The Network page edits system-wide policy through admind. It reads live
addresses and gateways from netd, separately from saved preferences.
See [network controls](qualification/astra-net6os.md) for activation and
kernel support.

The Password page changes the current account through [admind](ADMIN.md).
The Display page uses the compositor's `ok_display_v1` global.
The compositor keeps the confirmed screen size in `/var/display/size` for
all accounts. The greeter and panel resize with the output, including
during a trial and its 15-second rollback.

## Markers and tests

Only [replay runs](DESKTOP_APPS.md#markers-and-the-reference-renderer)
request frame markers. Password frames skip the digest even then.
A button activates only when the left press and release hit the same button.
Releasing elsewhere cancels the press and repaints it.
A minute change repaints the panel clock when its bounds stay fixed.
If the date moves neighbouring controls the whole panel is repainted.
Resizing the greeter keeps the focused field and clears pending gestures
and preedit. It builds the replacement form before releasing the old one.
The greeter draws the wallpaper directly into each damaged area of the
layer. The native shell releases spare wallpaper storage after the window
service returns the picture. A failed form
ends the greeter without submitting the incomplete native picture.

The greeter updates both old and new clock bounds and clips field edits
to the card. Resizing resets both buffers. Layers with a transparency
key still repaint in full.

Each frame's marker carries the state that determines its pixels, so a test
redraws any frame on its own, without a replay of events. `OK_GREETER` and
`OK_DESKTOP` lines are listed at the top of the two `main.c`.

- `tests/desktop/shell_tests.c`: unit tests of the greeter's core, `OKSESS1`,
  entries, the panel's layout and hit ranges, popups, wallpapers, secrets,
  settings and program supervision.
- `tests/desktop/run_shell_tests.py` (scope=model): both programs on the
  hosted compositor in its session mode, with a small `sessiond` in the test;
  every frame compared with `tests/desktop/shell_reference.c`, the
  compositor's screen compared at checkpoints, passwords searched for in every
  output. Its two scenarios are described in the file.
- `tests/desktop/repaint_programs.py` (scope=model), run by the former: random
  events, tasks, settings and replies of `sessiond`; each partial frame of both
  programs equals a complete one.
- `tests/tools/test_desktop_shell_tools.py`: entries, icons, glyph coverage of the
  Chinese strings, marker parsing.
- `scripts/test_desktop_shell.py` (scope=hardware): the shipped image from
  power on in QEMU, with the real sessiond: the first account, login, the
  launcher, the terminal, Settings (names, language and wallpaper), Files in the
  chosen language, lock, a refused and a right password, log out, login, shut
  down. The native x86_64 CI job runs this gate separately. It also checks
  `stty`, `reset`, user and group names and a paste after closing Help.
  The frames are replayed by the hosted reference and the file system is
  checked at the end. It waits for a menu's first frame before it sends keys:
  a key that comes before the menu has the keyboard does not reach the menu.

- `scripts/test_desktop_workflow.py` (scope=hardware): the whole day of a new
  user in the same image, with a network, Chinese input, the clipboard, a
  runaway program, a Files fault and reopen, a second account and a second
  boot. The first disk check looks for the fault in the system log. Both guest tests
  enable [private reports](DESKTOP_APPS.md#markers-and-the-reference-renderer)
  on a disposable disk copy
  ([results](qualification/DESKTOP_SESSION.md)).

```sh
python3 tools/build_desktop.py host --scanner SCANNER --archives ARCHIVES --fonts FONTS --out DESKTOP [--sanitize]
python3 tools/build_compositor.py host --scanner SCANNER --archives ARCHIVES --out COMPOSITOR [--sanitize]
python3 tests/desktop/run_shell_tests.py --desktop DESKTOP --compositor COMPOSITOR \
    --fonts FONTS/share/fonts/okgui --output OUT [--mode 1024x768] [--locale zh] [--shots DIR]
```

## Known gaps

- A window keeps the language it opened with; only the shell follows a change
  at once.
- A key pressed after a click on the launcher or the power button, but before
  the menu is shown, does not reach the menu.
- Where the kernel cannot read a hardware clock (ppc and loongarch64) the panel and the greeter
  show the time the kernel starts from, the root file system's last write,
  until the clock is set. With networking, `admin sntp SERVER` sets it from a
  reachable NTP host; `admin sntp` is enough if DHCP supplied one.
- First enrollment sets the system language. The greeter's language
  button is temporary. `admin desktop-settings locale zh|en` changes
  the fallback for accounts without a published language.
- A further account is made on the serial console (`:useradd`).
- One logical output and one graphical session. Native secondary displays
  mirror the first. User switching and extended layouts are unavailable.
- No desktop icons or search in the launcher. The calendar is native only.
