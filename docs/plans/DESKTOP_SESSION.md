# Desktop session: greeter, panel and session handoff (WT3.2 with WT3.5)

The interfaces the implementation branches use are in
[DESKTOP_CONTRACT](DESKTOP_CONTRACT.md); it wins where the two differ.

Status: done on `feat/desktop-session` (kernel module ABI 97, UAPI 0.19.0).
The distribution's image boots into the greeter by itself, and the workflow
gate (`scripts/test_desktop_workflow.py`) runs login, work, lock, log out and
shut down on ten profiles; results in
[qualification/DESKTOP_SESSION](../qualification/DESKTOP_SESSION.md), how to
start it in [RUNNING_THE_DESKTOP](../RUNNING_THE_DESKTOP.md). What was built is
described in [SEAT_SESSION](../SEAT_SESSION.md), [COMPOSITOR](../COMPOSITOR.md),
[DESKTOP_SHELL](../DESKTOP_SHELL.md) and [DESKTOP_APPS](../DESKTOP_APPS.md); the
text below is the plan as it was, kept for its reasons. One thing differs from
what a finished product may want: the first account is the administrator (uid
0), so its desktop runs as root.

## What the kernel gives

- seat0's lease is per process (kernel `docs/modules/display-input.md`):
  `OK_SEAT_IOC_ACQUIRE` succeeds for one live process, `EBUSY` otherwise; a
  dead holder's lease is reclaimed; `OK_SEAT_IOC_RELEASE` hands the display
  back to the rescue console. A descriptor passed to another process carries
  no lease, so a lease cannot be handed over with `SCM_RIGHTS`.
- The rescue chord revokes the lease (`LEASE_REVOKED`, then `EACCES`); the
  compositor exits with status 3 and the rescue console has the screen.
- Linux-personality programs have the desktop ABI (kernel
  `docs/modules/desktop-abi.md`): epoll, eventfd, timerfd, signalfd, flock,
  AF_UNIX with credentials (`SO_PEERCRED`) and descriptor passing.

So one compositor process holds seat0 for the whole graphical session, and
users change by changing what that compositor shows, not by passing the
seat between processes. A kernel lease-transfer ioctl (holder names a
successor) would allow per-user compositors later; it is listed under
"Kernel requests" below and nothing here depends on it.

## Processes

```
 init (WT2.x managed init)
  └─ seatd            (WT3.5)  seat policy: who may hold seat0, VT/rescue switch
       └─ compositor  (WT3.2)  holds seat0; runs as the `display` system user
            ├─ greeter (WT3.2) a Wayland client; authenticates via sessiond
            └─ session (WT3.2) the user's clients: panel, apps (WT3.3)
  sessiond            (WT3.5)  logind-like sessions: login, lock, logout, seat assignment
```

- `seatd` starts the compositor on seat0 when the system reaches its
  graphical target and restarts it if it dies; it is the only process init
  lets start one. The compositor acquires the lease itself (as now) and
  reports `OK_COMPOSITOR seat lease=pass` to `seatd` through its control
  socket (below).
- The compositor runs as an unprivileged system user (`display`), not as
  root: it needs seat0 access (a devfs group on `/dev/seat0`,
  `/dev/display*`, `/dev/input/event*`, granted by WT3.5's `devd` rules) and
  nothing else.
- The greeter and each user session are ordinary Wayland clients the
  compositor launches with distinct credentials, each on its own socket
  (`wayland-greeter`, `wayland-<uid>`), so a session's clients never reach
  the greeter and a logged-out user's clients lose their socket.

## Interfaces and owners

| Interface | Owner | Users | Form |
| --- | --- | --- | --- |
| `/run/seatd.sock` | WT3.5 `seatd` | compositor | AF_UNIX stream, length-prefixed records: `HELLO pid`, `LEASE_HELD`, `LEASE_LOST reason`, `SWITCH_TO_RESCUE`, `RESUME` |
| `/run/sessiond.sock` | WT3.5 `sessiond` | greeter, compositor, panel | AF_UNIX stream: `AUTHENTICATE user secret` -> `SESSION id uid gid home shell` or `DENIED`; `LOCK id`, `UNLOCK id secret`, `LOGOUT id`, `SHUTDOWN`, `REBOOT`; events `SESSION_LOCKED id`, `SESSION_ENDED id` |
| compositor control socket `/run/compositor.sock` | WT3.2 compositor | `seatd`, `sessiond` | `START_GREETER`, `START_SESSION id uid gid argv`, `LOCK id`, `END_SESSION id` |
| Wayland globals for the shell | WT3.2 compositor | greeter, panel | a private `ok_shell_v1` protocol (below) offered only to the greeter's and the panel's clients |

The records are fixed-layout and versioned like the kernel UAPI (size
prefix, version, refusal of a mismatch). `SO_PEERCRED` authenticates every
peer: the compositor accepts its control socket from `seatd` and `sessiond`
only (their uids), `sessiond` accepts `AUTHENTICATE` only from the greeter's
uid. Secrets never cross the compositor: the greeter sends them to
`sessiond`, which checks them against WT2.2's account store
(`docs/native-users.md`).

WT3.5 owns the daemons, their sockets and the authentication policy. WT3.2
owns the compositor's control socket, the shell protocol, the greeter and
the panel. When WT3.5's record layouts are written down on its branch they
win; this table is the starting proposal.

## Flows

Boot to greeter: init -> `seatd` -> compositor (acquires seat0, sends
`LEASE_HELD`) -> `seatd` sends `START_GREETER` -> the compositor creates
`wayland-greeter` and spawns `/usr/libexec/greeter` as the `greeter` user
with `WAYLAND_DISPLAY` set -> the greeter maps a fullscreen surface with a
user list and a password field.

Login: greeter -> `sessiond AUTHENTICATE` -> `SESSION id uid ...` ->
`sessiond` sends `START_SESSION id uid gid argv` to the compositor ->
the compositor creates `wayland-<uid>` (directory `/run/user/<uid>`, mode
0700, owned by the user), spawns the session leader (the user's
`$XDG_CONFIG_HOME/session` or `/usr/libexec/desktop-session`) with the
user's credentials, environment and `XDG_RUNTIME_DIR`, and unmaps the greeter
once the session's first toplevel or the panel maps. The greeter exits.

Lock: the panel's lock button or an idle timer (compositor, timerfd) ->
`sessiond LOCK id` -> `SESSION_LOCKED` -> the compositor stops presenting
the session's surfaces, takes keyboard and pointer focus away from them and
starts the greeter in lock mode on top; `UNLOCK id secret` through
`sessiond` ends it.

Logout: `sessiond LOGOUT id` -> `END_SESSION id` -> the compositor sends
`xdg_toplevel.close` to the session's toplevels, waits (timerfd, 5 s), then
destroys the clients, signals the session's process group and removes its
socket, and starts the greeter again.

Rescue and VT: the rescue chord (kernel) revokes the lease; the compositor
tells `seatd` `LEASE_LOST revoked` and exits 3; `seatd` restarts it when the
operator leaves the rescue console (`RESUME`), and the compositor starts the
greeter in lock mode for the sessions that were running (their clients
survive only if WT3.5 keeps them; first version: sessions end).

Shutdown: the panel -> `sessiond SHUTDOWN` -> WT3.5's shutdown path; the
compositor gets `END_SESSION` for every session, then releases the lease.

## ok_shell_v1 (compositor-private)

Offered to the greeter and the panel only (by client credentials):

- `get_panel(surface, edge)` — a strip anchored to an output edge, with an
  exclusive zone the compositor keeps toplevels out of (layer-shell's
  `top` layer and exclusive zone, reduced to what the panel needs).
- `get_fullscreen(surface)` — the greeter's and lock screen's surface above
  everything, with keyboard focus.
- `toplevel_list` events (`added id title app_id`, `changed`, `removed`) and
  `activate(id)`, `close(id)` for the panel's task list.
- `session_state` events (locked, idle) for the panel.

Using the upstream `wlr-layer-shell` and `ext-foreign-toplevel-list`
protocols instead is preferred once their XML is pinned (they are not in
wayland-protocols 1.50's stable or staging sets with the needed parts); the
private protocol keeps the first version small.

## Greeter

`apps/greeter` (C, libwayland-client, libxkbcommon for key text, the same
static musl stack): a fullscreen surface with the user list from `sessiond`
(names only), a password field drawn with the WT3.3 text stack once it
exists (first version: a fixed bitmap font from the kernel's GUI font,
ASCII), messages for `DENIED`, lock mode, and shutdown/reboot buttons. It
never stores the secret beyond the request and clears its buffer after use.

## Panel

`apps/panel`: a 28-pixel strip on the top edge (`get_panel`), with a
launcher menu (a popup listing `/usr/share/applications` entries of WT3.3),
the task list (`toplevel_list`), a clock (timerfd, `time-service`), network
state (WT3.5 `netd`), and lock/logout/shutdown entries (`sessiond`). It
redraws only what changed (damage), so the clock costs one small rectangle
per minute.

## Disabling modules/system-gui

Done. The greeter reaches its marker (`OK_GREETER ready`) on all ten profiles
in the guest gate, so no distribution image links or stages the prelinked
desktop (its renderer tests stay, `docs/GUI.md`). `rootfs-desktop` boots
`config/services-desktop.conf`: devd, seatd, sessiond, then the compositor,
which gets the greeter from sessiond. Until the compositor takes the display,
and again whenever the seat is revoked, the kernel's text console is on it.
A configuration without the compositor, desktop and userland builds stages
`config/services-login.conf` instead: the login is on the serial console and
both the console (`/etc/issue`) and the display say that there is no desktop.

## Tests

- Hosted (scope=model): the compositor with the fake backend runs the
  greeter and a session with fake `seatd`/`sessiond` peers (Python, on the
  same sockets): login, lock, unlock, logout, the panel's task list, a
  denied secret, a session client that cannot see the greeter's socket.
- Guest (scope=hardware): the gate boots to the greeter through init and
  `seatd`, types a user's password with QMP keys, checks the session's first
  frame and the panel's clock, locks and unlocks, logs out, and checks the
  greeter is back; the screendumps are digest-checked as today.

## Kernel requests

- Linux `stat` of boot-archive nodes (today `EOPNOTSUPP`): needed by
  ordinary programs that stat their data files (`docs/COMPOSITOR.md`).
- Optional lease transfer to a named successor process, if per-user
  compositors are ever wanted.
- A signal-enqueue wake channel for signalfd (today a 10 ms re-check).

## Order

1. Compositor control socket and per-client sockets; credentials on spawn.
2. `ok_shell_v1`; the panel with the task list and clock (fake `sessiond`).
3. The greeter with a fixed font and fake `sessiond`; login and logout flows.
4. Against WT3.5's real `seatd` and `sessiond` once merged; lock and rescue.
5. Boot to the greeter; disable `modules/system-gui` in the distribution.
