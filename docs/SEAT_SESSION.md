# Seat and session services (WT3.5)

`seatd` brokers the kernel's seat0 lease and `sessiond` keeps the login
sessions: the console's, and the graphical one it starts itself. Both are
native (okcrt) root services supervised by PID1. Their protocols are plain
UNIX-socket line protocols, spoken by programs of both personalities. The
agreed interfaces of the graphical session are in
[DESKTOP_CONTRACT](plans/DESKTOP_CONTRACT.md); this page says how the two
services implement them.

The [installation image](INSTALLING.md) creates a temporary, passwordless
live session with UID 1000. Only the greeter can request this identity,
and sessiond requires the installation kernel's root-owned RAM marker.
When that desktop is shown, sessiond starts the unprivileged installer in
the same job. A valid setup checkpoint selects `OK_KEYBOARD=gb` for UK
keys. Sessiond leaves `TZ` unset so graphical programs and their children
follow the [system time zone](time-service.md#system-time-zone).

## What the kernel gives and what it does not

The kernel lease (`/dev/seat0`, `OK_SEAT_IOC_ACQUIRE`/`RELEASE`) belongs to
the process that acquired it. Nobody can hand it to another process, query
who holds it or revoke it from outside: only the holder's RELEASE, its exit
or the kernel rescue chord (Ctrl+Alt+Backspace) end it. The kernel creates
the seat nodes (`/dev/seat0`, `/dev/display*`, `/dev/input/event*`)
`root:root` 0600 and lets root change their owner and mode; whoever can open
`/dev/seat0` may ACQUIRE a free lease. Device permissions govern opens.
On native windows the kernel routes input to windows. The compositor
does not need to read the raw keyboard to paint the scene.

## Who may use the seat

- `config/devd-desktop.conf`, staged as `/etc/devd.conf` in the graphical
  image, gives the thirteen seat nodes to `display` (71), mode 0600. devd
  applies it in its first scan, before it reports ready, and again to a node
  that appears later. Inventory publication can retry after readiness if
  `/run` is full. Without the policy file the nodes stay root's.
- seatd registers only seat clients that run as root or as `display`
  (`ERROR code=permission` for any other `OPEN`), so nobody else can queue
  for the seat or make the holder give it up.

An ordinary application cannot use those nodes to take the screen or read
the keyboard. Native clients exchange buffers and input events with the
window service. Wayland clients talk to their compositor.

The broker therefore arbitrates by protocol and enforces by process
lifetime: it ENABLEs one client at a time, which then acquires the lease
itself, and before it ENABLEs the next client it DISABLEs the current one and
waits until that client released the lease (it acknowledges) or is gone. A
client that does not acknowledge within 2 s is killed (SIGKILL); its exit
makes the kernel release the lease. seatd never assumes a lease ended before
the acknowledgement or the holder's death. A process of root or `display` that
bypasses seatd can still take a free lease: the next enabled client's ACQUIRE
then fails with EBUSY, which it reports to seatd (`ACQUIRE-FAILED errno=16`).

## seatd

`apps/seatd` (transport), `apps/seat/seat_broker.c` (pure policy),
`apps/seat/seat_protocol.c` (wire format). Socket `/run/seatd.sock`, mode
0666, in the root-owned `/run`; a stale name is reclaimed only after
ECONNREFUSED. Readiness (PID1 notify) means the socket listens.

Protocol `OKSEAT1`, one LF-terminated ASCII line of at most 96 bytes,
canonical decimals:

| Direction | Message | Meaning |
| --- | --- | --- |
| client to seatd | `OKSEAT1 OPEN` | register as a seat client (root or `display`; keeps the connection) |
| | `OKSEAT1 ACQUIRED grant=G generation=N` | first presentation completed for grant G |
| | `OKSEAT1 ACQUIRE-FAILED grant=G errno=E` | acquisition or first presentation failed |
| | `OKSEAT1 REVOKED grant=G` | the kernel revoked an acquired lease, even before its first presentation |
| | `OKSEAT1 DISABLED grant=G` | it released the lease after DISABLE |
| | `OKSEAT1 STATUS` | one-shot status (anyone) |
| | `OKSEAT1 SWITCH id=N` | root only, answered after the matching grant reports a nonzero lease generation |
| | `OKSEAT1 REVOKE` | one-shot: take the seat and keep it free until a SWITCH (root peer) |
| seatd to client | `OKSEAT1 OPENED id=N` | registration reply |
| | `OKSEAT1 ENABLE grant=G` | acquire the lease now |
| | `OKSEAT1 DISABLE grant=G` | release it and acknowledge |
| | `OKSEAT1 OK`, `OKSEAT1 ERROR code=NAME` | control replies |
| | `OKSEAT1 STATUS active=ID enables=N switches=N revocations=N forced=N`, `CLIENT ...` lines, `END` | status |

Authority comes from `SO_PEERCRED` at connect time, never from a request.
A connection, a report and a grant belong to a client ID, which is never used
twice; registration is refused when the IDs are used up. Nothing refers to a
client by its place in the table, so what an old connection still says or its
end cannot touch the next client.

One rule grants a vacant seat, whether it is the first start, a handback or a
retry. While no hold is in force the seat goes to the pending SWITCH target,
else to the last confirmed client, else to the oldest waiting one. After
REVOKE or the rescue chord nobody is enabled until a SWITCH.

A grant fails when its client reports `ACQUIRE-FAILED` or its time is over.
What follows is decided when seatd reads the report, also if a SWITCH or
REVOKE has just taken the grant back. After an automatic grant the client is
eligible again 1 s later, then 2, 4 and at most 8 s after each further failure;
its first frame resets that. A client whose SWITCH failed or expired waits for
another SWITCH. A SWITCH to a client whose automatic grant is still under way
joins that grant and makes it an explicit one. The chord is no failure: once a
SWITCH ended the hold, that client waits like any other.

Seatd waits for socket traffic or the next registration, grant, retry,
switch, disable or exit deadline. A confirmed or suspended grant needs no
timer. Only a killed holder needs an exit probe every 50 ms. On poll
`ENOMEM` or `EAGAIN` the broker backs off for up to 50 ms within the
remaining deadline, then tries nonblocking I/O. A silent peer gets one second
to send its first request. The same pass rule applies to registration and
grant reports.

In each pass seatd first looks whether a killed holder is gone, then reads
what its clients have sent, whatever poll had seen, and only then acts on
deadlines and grants the seat. So a report that was sent before seatd looked
counts, also `ACQUIRED` or `DISABLED` at the last moment: the first pass after
a deadline is the cutoff, not the deadline itself. From one connection a pass
reads at most 64 KiB, more than the kernel queues for a socket. The last words
of a dead client are complete, and one that never stops sending cannot keep
seatd from its deadlines. A connection is closed only after its input was read.

A client whose connection closes while it is enabled is treated as unresponsive
and killed if its process still exists, unless the ENABLE had not left seatd.
At most four clients; a fifth gets `ERROR code=busy`.

`seatctl status | switch ID | revoke` is the control client. STATUS reports
an outstanding grant as `enabled` and only a confirmed lease as active.
SWITCH waits up to six seconds, including the old holder's disable and exit
deadlines. Expiry returns `ERROR code=timeout`. Every handoff has a number,
and only a SWITCH that joined it takes its answer; a failed, cancelled or
superseded one is answered `ERROR code=busy`. A SWITCH to a client that already
shows its picture is answered `ERROR code=already-active`: seatd knows of that
picture from before and cannot vouch that the chord has not come since.
sessiond takes it as success. A control peer has one request and may shut down
its side after it. Every ENABLE has a deadline, including automatic
grants. On failure or expiry seatd sends DISABLE and waits for retirement
before it grants the seat again. The rescue chord keeps the seat free. A
matching REVOKED sets the hold even at generation zero or during retirement.
It cancels any pending handoff. An EACCES from ACQUIRE is an ordinary
failure. Retire a still outstanding suspended grant with REVOKE before
switching back to that client; the SWITCH may follow at once.

On a busy first PRESENT the compositor keeps the lease and retries every
25 ms for up to one second. DISABLE cancels the retry. Expiry releases
the lease and reports `ACQUIRE-FAILED errno=16` unless RELEASE reveals
a rescue chord, in which case only `REVOKED` is sent.

Seatd owns the grant record. Outside shutdown, sessiond LIST takes one bounded STATUS
snapshot for both active and seat fields. It reports zero during
activation or without a confirmed owner.
Automatic grants and handbacks need no ACTIVATE. A compositor grant counts
for its mapped, running desktop only. STATE still names the login session.

`apps/seatclient NAME RRGGBB [--ignore-disable]` is a minimal client (the
pattern a compositor follows: create buffers, OPEN, on ENABLE acquire and
present, on DISABLE release and acknowledge). It reports ACQUIRED when the
display's vblank event for its frame arrives. On failure it releases the lease
before reporting ACQUIRE-FAILED. The same descriptor tells it of a revocation.
Like `seatprobe`, it retries a display still retiring from a previous lease:
on `EAGAIN` the tools wait 25, 50, 100, 200 and 400 ms before successive
attempts, leaving time for the seatd reply. Only a successful present can
supply a vblank. Option `--ignore-disable` makes it the misbehaving client
the forced revocation is tested with.

A killed holder that is never reaped stays a zombie whose `kill(pid, 0)`
still succeeds. After 3 s seatd hands the seat on anyway and logs
`exit-unconfirmed`; the kernel already ended the lease at exit, so the next
ACQUIRE succeeds (and would report EBUSY if it had not).

### Seat preferences

The first message on an ordinary connection can be OKSEAT1 KEYBOARD,
MOUSE or DEFAULTS followed by first=A second=B. Both fields are required.
A is 0 or 1. B is 0 through 2 for keyboard repeat or wheel speed, and
0 or 1 for log files. The two defaults independently choose Editor or
Logs for text and log files. seatd takes the UID from SO_PEERCRED and
publishes the two digits under /run/seat-UID.keyboard, .mouse or .defaults.
Keep the connection open and send no additional bytes. A disconnected
caller or a buffered suffix cancels the preference write before dispatch.
One OK or ERROR ends the connection. Registration and switch authority
are unchanged. Clients reload input on focus and Files checks on open.
The keyboard preference swaps Y and Z independently of punctuation.
Sessiond takes the US or UK punctuation choice from the setup checkpoint
and passes it to clients through `OK_KEYBOARD` for UK keys.

## sessiond

Before anything else starts, sessiond opens a native child event descriptor
(syscall 1036, version 1). It polls for exits alongside the listener,
clients, both account pipes, desktop startup, seat activation and compositor
control. Only `waitpid` collects status. An idle login screen needs no timer.
The wait includes launch, first surface and outstanding control deadlines
even across reconnects. Console leaders are not its children and are probed
at most 100 ms apart, as is a job that is ending. Poll allocation pressure backs off for
up to 50 ms within the next deadline, then tries one nonblocking pass.
Five seconds after SIGKILL, survivors still keep the session registered.
A replacement greeter waits for the old greeter's job to empty.

| Source | Holds |
| --- | --- |
| `apps/session/session.c` | the session table and the `OKSESS1` wire format (pure) |
| `apps/session/compositor_protocol.c` | sessiond's side of `OKCOMP1` (pure) |
| `apps/sessiond/accounts.c` | the account stores and password checks, in a child |
| `apps/sessiond/members.c` | the process jobs of the desktop and the greeter |
| `apps/sessiond/process.c` | credentials and environment of a new member, console leaders |
| `apps/sessiond/runtime.c` | runtime directories and their deletion in small steps |
| `apps/sessiond/main.c` | the event loop and the policy |

The socket is `/run/sessiond.sock`. Authority comes from `SO_PEERCRED`, never
from a request. A connection carries one request; an incomplete one is dropped
after 5 s, and one user may hold five of the twelve connections. Two are kept
for the greeter, and at most six connections of others watch, because a watcher
never leaves by itself. When no connection can be accepted, sessiond and seatd
try again after 250 ms instead of at every turn of the loop.
The deadline wins over input observed at or after expiry, including a
final request byte or a queued compositor reply. Greeter restart delays
start when sessiond collects the exit, even after a seat lookup.
Terminal socket errors close even a watcher or a half-closed connection.
Sessiond reads any signalled input once before disconnecting a valid
descriptor and reconnects on loss of the compositor channel.

A session is bound to a kernel session ID. It creates the user's runtime
directory `/run/user/UID` (0700, owned by the user) and takes it away when the
user's last session ends. An empty one is removed; any other is moved into
`/run/sessiond-old` (0700, root), so the next session starts with a new one
whatever the last left behind. The event loop deletes the content there in small
steps, one directory each, moving deeper ones up first. A step that fails is
tried again after 5 s; nothing is deleted during a shutdown. A launch holds a reference
from runtime preparation until publication transfers it to the session.
On failure the reference lasts through child and session cleanup. A shared
console session can end in either interval without removing a live directory.

`/run/sessiond` (0700, root) holds what a successor has to know, one short
file per session and one for an accepted shutdown, each written under another
name and moved into place. A console session outlives sessiond: the next one
registers it again under its number when its leader still runs, and removes the
runtime directory of a user none of whose sessions is left. A graphical
session has no leader in its record, because it ends with its sessiond. The
answer to `SHUTDOWN` and `REBOOT` is a promise: it is recorded before `OK`,
the next sessiond resumes the handoff with a new drain time, and the record
goes when PID1 refused for good.

Sessiond tracks a cancelled reservation separately until the compositor
answers `END` with success or `unknown`, or dies. It repeats unanswered
ends on reconnect. A new login and orderly shutdown wait for both the
compositor and child cleanup.

**Console sessions** register themselves: `CREATE tty=NAME`, and sessiond
takes pid and uid from the peer and requires `getsid(pid) == pid`. The console
login does that after it dropped its credentials (`apps/login/register.c`);
it waits at most 2 s and goes on without sessiond. `sessionctl launch TTY
PROGRAM` does it for a program. The record goes when the leader does.
Of eight session slots, seven can hold console sessions, at most two per UID.
Further registrations return `busy`. One slot stays available for the desktop.

**The graphical session** is started here. There is at most one.

| Request | Peer | Reply |
| --- | --- | --- |
| `CREATE tty=NAME` | a session leader | `CREATED id=N` or `ERROR code=not-session-leader\|exists\|busy\|runtime-directory` |
| `LIST` | any | `LIST sessions=N active=ID`, `SESSION id= uid= leader= sid= tty= seat=0\|1` lines, `END` |
| `ACTIVATE id=N` | root | waits for the client in kernel session N to acquire the lease; `ERROR code=no-seat-client\|seatd-unavailable\|seat-switch-refused` |
| `TERMINATE id=N` | root | a console session: SIGTERM to its process group; the graphical one: as `LOGOUT` |
| `STATE` | any | `STATE accounts=unconfigured\|ready greeter=0\|1 active=N` |
| `USERS` | greeter | `USER uid=U name=NAME` lines, `END` |
| `ENROLL user= secret= [locale=en\|zh]` | greeter | `OK`, `ERROR code=configured\|name\|failed` |
| `ENROLL_LOGIN user= secret= [locale=]` | greeter | `CREATED id=N` or an enrollment or session error |
| `AUTHENTICATE user= secret=` | greeter | `CREATED id=N`, `ERROR code=denied\|unconfigured\|busy\|display\|failed` |
| `APPEARANCE id=N look=LSW` | running graphical leader | `OK` |
| `LOCK id=N` | the session's user, root | `OK` once the compositor confirmed it |
| `UNLOCK id=N secret=` | greeter | `OK`, `ERROR code=denied\|not-locked\|busy\|display` |
| `LOGOUT id=N` | graphical leader, root | `OK`; the end is an event |
| `FAULT app=ID signal=N` | Wayland graphical leader with the session uid | `OK` when queued by sessiond |
| `SHUTDOWN`, `REBOOT` | root, login greeter with no graphical session, graphical leader | `OK`, then the orderly path |
| `WATCH` | any | `OK`, then `OKSESS1 EVENT ...` lines |

Every request may also get `ERROR code=permission\|no-session\|invalid\|busy\|shutdown\|timeout`.
`sessionctl` has a subcommand for each request without a secret except
`APPEARANCE`, which belongs to the shell, and `FAULT`, which is internal
to the Wayland shell.

Both shells report the effective settings on their own connection at startup
and on change. `look` contains exactly three ASCII digits in order.

| Digit | 0 | 1 | 2 |
| --- | --- | --- | --- |
| L (language) | English | Chinese | invalid |
| S (name style) | plain | fun | invalid |
| W (wallpaper) | mountains | paper | plain |

The peer's uid and pid must match the leader of graphical session N.
Sessiond keeps the full report in that session only. Once locking
starts, the choices stay fixed through lock greeter restarts. Only the
greeter gets the optional `look=LSW` on `EVENT locked id=N` or
`OK_GREETER_LOOK=LSW` at lock startup. The greeter checks the values again
and uses the system settings if the triple is absent or invalid.
For login only, sessiond also publishes the language digit as `en` or
`zh` in `/etc/okgui/login-UID` and `/etc/okgui/login-last`. These public
files contain exactly two bytes each. The last language applies before
selection, the selected user's language afterwards, with the system
language as fallback. Neither process needs to open a user's home.

The greeter uses one `USERS` request for both account state and names. The
administrator is first, followed by published users under the same lock.
Only an empty list terminated by `END` means unconfigured. A failed inspection
returns `lock-timeout`, `account-lock`, `account-store` or `user-store`. A failed
send cannot complete the list. The `accounts` event records the failing step,
errno and measured lock time in milliseconds. A short send, including zero
bytes, reports `EIO`. A failed send retains the transport errno.
Public `STATE` retains the
generic `accounts` error and never returns names.

### Password checks

PBKDF2 with 600000 rounds takes seconds on real hardware and many under
emulation, so a child does it (one at a time; a second request is `busy`).
It closes every inherited descriptor, opens the console login's stores under
their writer lock (`apps/login/lock.h`), releases the lock and derives.
After a match it takes the lock again, rechecks the selection and completes
recovery or syncs the selected database and its directory before granting
access. It writes one result into a pipe. A separate child handles one
uncached `STATE` or `USERS` snapshot at a time. Queries have five seconds.
The greeter retries failed discovery and periodically refreshes idle forms. `sessionctl state` allows six
seconds. Password checks and enrollment, including `ENROLL_LOGIN`, have
one hour to allow for slow emulation. Sessiond checks the deadline again when reading a request
for permission or a result, even if the pipe was ready before expiry. Expiry or
shutdown cancels the client and kills a worker still reading, waiting or
deriving. A password client disconnect also cancels work before write
permission. Before enrollment or authenticated recovery writes anything,
the child requests permission over its result pipe. After granting it, sessiond
drains the transaction even on expiry or shutdown, ignores a cancelled
verdict and includes the transaction in the shutdown drain. The normal child
reap collects it. A check that ends without a result is
`failed`, never granted. A denial is reported a second after the check, and an
unknown name costs the same derivation as a known one. A console login that
was interrupted between staging and publishing is completed here in the same
order, after its owner authenticated. `ENROLL` derives first and then, under
the lock, requires that no administrator exists. It stages the ordinary user
(UID 1000, reserved name `root` excluded), prepares and syncs that home,
then publishes the administrator `root` and the user. They share the salt
and verifier until one password changes. Before root selection a failed
addition can be rolled back, including its empty home. A retry reclaims
an interrupted first addition under the same lock. After selection a
login as root can finish publication without allocating a new home.
If only root exists, creating the first user requires the current root
password. See [account recovery](native-users.md). With `locale=` the worker writes
`/etc/okgui/settings.conf`, unless there is one; that failing changes no
answer. `ENROLL_LOGIN` does the same work once and returns the user for this
connection. Losing
the connection before launch leaves no reusable grant. Sessiond rechecks
the enrolling socket before forking and before publishing. A disconnect
or incomplete `CREATED` send cancels the launch without a `created` event.
The account remains available for ordinary login. A console enrollment that
is waiting at the same time checks after each answer, including empty
passwords and mismatched confirmations, and once a second while idle. If
the account exists, it clears the form and returns to the login prompt
without waiting for Enter or deriving another password. Secrets are cleared in the parent once the child has them and
in the child after use; no record or error contains one.

### Native windows

An image has one desktop backend, `--desktop_backend=native` (the default) or
`wayland`. For the first, sessiond is built with `SESSIOND_NATIVE` and is
itself the one window manager the kernel admits (`apps/sessiond/desktop.c`).
It takes the Wayland compositor's place behind the messages of
`apps/session/compositor_protocol.h`, so sessions, locks, deadlines and power
follow the same state machine for both.

- **Start.** sessiond takes the manager's role and ends the desktops an earlier
  one left: their programs died with it. The greeter's desktop is kept.
  `/bin/window-compositor` is a service of its own and a client of seatd; it
  draws what the kernel's scene names and has no say in sessions. When it dies
  the sessions go on and the next one draws them again.
- **Session.** `START` creates the user's desktop. The shell is the first
  program of the session's job: it says `R`, sessiond designates it, publishes
  the session and says `G`. The user's programs are started by sessiond at the
  shell's request, in the same job. A shell or an input method that ends is
  started again with a growing delay; the windows of the programs stay. The
  session ends when its user logs out or root ends it, not with its shell.
- **Optional Wayland programs.** At a non-root login, after preparing the
  private runtime directory, sessiond checks for the executable
  `/usr/pkg/bin/wayland-bridge`. It binds a root-owned stream socket with
  mode 0666 inside that 0700 directory. Only a successful listen adds
  `WAYLAND_DISPLAY=wayland-N` alongside `OK_DESKTOP=N` for the shell and
  subsequent programs. N is the kernel desktop number. The greeter and
  console get neither the listener nor this variable.
  Sessiond watches for a connection while the session runs. It leaves the
  connection queued and passes the listener only to the
  [bridge](../apps/wayland-bridge/README.md) via `--listen-fd`. The bridge
  joins the same job through `pr_add`, drops credentials like any program
  and gets no role grant. Sessiond stops polling the socket until it reaps
  the bridge. A crash loses the connected Wayland clients. Pending and
  later connections can start a successor after the usual 250 ms to 8 s
  backoff. Native windows keep their owners and roles. Ten seconds with
  no clients ends the bridge. Lock defers new starts until unlock.
- **Lock.** The kernel shows the greeter's desktop and refuses to show a locked
  one. `LOCK` is answered after the kernel reported the lock, `UNLOCK` shows
  the session again. The idle lock counts from the kernel's `activity_ns`.
- **End.** Sessiond closes and unlinks its listener even if a console
  keeps the runtime directory. Ending the desktop removes every window,
  then the job gets its TERM and KILL like any session's.

The shell asks for launches, lock, log out and power over its private start
channel. A launch includes the launcher ID. Sessiond tracks up to 64 live
application children by PID and ID across shell replacement. A fault sends
`!` and a 32-byte zero-padded ID on that stream, independent of the single
byte replies `+` and `-`. While locked or awaiting a shell, sessiond holds
one pending event per entry. Ending the session clears the table.

A Screenshot launch gets a [one-use compositor
stream](WINDOW_COMPOSITOR.md#screenshots) after a fresh desktop check. Lock
withdraws the compositor owner registration, including any delayed
screenshot. Unlock registers the user again.

Both backends use sessiond to submit a short record to logd, for example
`desktop fault app=files signal=11`. On Wayland the shell reaps its own
children and reports faults via `FAULT`. The service checks the leader's
credentials, launcher ID syntax and signal. The poll loop drains a shared
16-record FIFO without waiting for disk. It retries failed connections and
incomplete sends after 100 ms. Only a valid OKL1 sequence acknowledges
storage. After a full send, a missing or invalid reply allows one replay
and thus at most one duplicate. A second failure counts as unconfirmed.
The next record carries `dropped=N` for overflow and unconfirmed records,
cleared on acknowledgement. Shutdown allows up to 1.5 seconds for logging
within the existing drain period before asking PID 1 to stop services.

### Wayland lifecycle

1. sessiond creates `/run/wayland` (71:71, 0711) before it reports ready; the
   compositor, which depends on it, binds `control` there. sessiond connects
   only if directory, socket and peer belong to `display`. The compositor
   signals readiness to PID1 after its first frame on the acquired lease.
   Until then it sends `W` on grant retirement and every 5 s while registered
   and waiting, including after reporting rescue with a grant outstanding.
   PID1 waits for retiring dependents to be reaped before relaunching a
   provider.
2. While nobody uses the screen it asks for the greeter's socket and starts
   `/bin/wlgreeter` as 72.
3. After `AUTHENTICATE` or `ENROLL_LOGIN` it asks for the session's socket (`START`) and starts
   `/bin/wldesktop` as the user: own kernel session and process group,
   standard input from `/dev/null`, umask 0077, in the user's home.
   The startup channel, a socket pair, can use any available descriptor from 3 up.
   The new image writes `R` on `OK_DESKTOP_START_FD`, removes that variable
   and waits. Sessiond checks the launch deadline, the leader's exit status
   and that the requester still waits. Only then are the session record,
   `created` event and `CREATED` reply issued. The reply is the point of no
   return: once it was sent, sessiond answers `G` and the desktop opens its
   first window and starts programs. End of file instead of `G` means that the
   login was given up, and the desktop exits without having shown anything. A setup or
   exec error, early exit or five-minute launch timeout ends the compositor session
   and returns `failed`. The greeter goes
   when the session's first surface is shown (`EVENT ready`). After five minutes
   without that event, sessiond keeps the greeter while checking `STATUS`.
   A matching active ID with `ready=0` starts another five-minute interval,
   on the native desktop only while the shell itself is serving. A shell that
   never gets that far ends the session.
   A missing session or an unanswered check ends the session and restores
   the login greeter. Every
   reconnect also restores a missed first map from the active ID and
   `ready` bit in `STATUS`. A duplicate event has no effect.
   Each first-map status check allows 30 s for the reply.
4. `LOCK`, or ten minutes without input (`EVENT idle`), locks: the request is
   answered after the compositor's confirmation, then the greeter runs in
   lock mode. `UNLOCK` checks the password of the session's account.
5. The end: `END` at the compositor, which closes the windows and allows 5 s,
   then SIGTERM and after 3.5 s SIGKILL to every process of the job
   (the desktop gives its programs 2 s and then exits by itself).
   Every `END`, including cancellation before publication, has a 30 s
   deadline. If it expires sessiond kills the compositor and continues
   collection. Neither disconnects nor retries extend that deadline.
   The kernel counts and signals the members, whatever session, process
   group or user they moved to and whoever their parent is. A stopped
   process counts, a zombie does not. SIGKILL also seals the job, so no
   fork can escape it. Cleanup starts once the job is empty and sessiond
   has collected the leader with `waitpid`.
6. `SHUTDOWN` and `REBOOT` answer pending authentication and unlock checks
   with `ERROR code=shutdown`, discard buffered results and cancel workers
   without a commit permit. A permitted transaction continues to drain. A reserved login
   gets `END` and the same client error. A late `START` reply cannot
   launch the desktop. Sessiond ends the graphical session and greeter
   before asking PID1 on `/run/init.sock`, subject to the deadline below.

**Shutdown deadlines.** From first acceptance, sessiond allows at most 40 s for
local teardown, including pending launches, display closure, seat switching,
account workers, failed launches and survivors.
If a permitted account transaction is still outstanding then, sessiond
stops the shutdown attempt and records `power-commit-pending`. It keeps
draining the writer and discards its verdict. A new shutdown request can
succeed after the transaction completes. With other work outstanding,
sessiond asks PID1 at the drain deadline and keeps the jobs.
PID1 stops services, quiesces remaining processes and seals the root.
Sessiond budgets another 12 s for the handoff, including five attempts,
one-second exchanges and the fallback from unsupported power-off to halt.
Repeated power requests never reset the clock. During shutdown, `LIST`
returns `shutdown` to avoid a seat lookup. An uncached `STATE` returns
`busy`. Sessiond checks the timer between client requests and stops
recursive runtime cleanup at the drain deadline, possibly retaining files.
It starts no new exchange from 51 s onward and caps each exchange at the
earlier of one second and 52 s from acceptance. These deadlines take effect
at the first event-loop opportunity. Scheduling and time spent inside a
system call can delay that opportunity. PID1 and hardware have separate
timing.

### Process ownership

Sessiond owns two kernel process jobs, one for the graphical session and
one for the greeter (`OK_SYS_JOB_*` in `ok/uapi/syscall.h`).
`apps/sessiond/members.c` is the only user. `pr_start` creates the job
and forks the leader into it, so the program is a member before it runs
its first instruction. It keeps the job from there through publication or
failed launch cleanup. `pr_cancel_start` starts with KILL, for a program that
showed nothing yet.
`pr_signal_all` sends TERM and `pr_wait_empty` escalates without blocking.
The event loop polls the job's descriptor while it ends and sees the last
exit at once. Processes that are still there 5 s after the KILL are reported
once, `event=unkillable` with the kind of session (`graphical`, `launch` or
`greeter`), its number and their count; sessiond goes on waiting for them, and
no other session of that kind starts meanwhile. A signal the kernel still delivers makes the next one wait,
it is repeated on the next pass.

The jobs are made with `OK_JOB_KILL_ON_CLOSE`. No other process can hold
their descriptors: fork and exec leave them out and sockets do not pass
them. If sessiond dies, however that happens, the kernel kills both
sessions. The programs then get no SIGTERM. A desktop shell can be
replaced inside the job while applications go on, but the leader-exit
policy below still ends the session with its leader.

Account workers, the compositor and console sessions are in neither job.
Console sessions are registered from outside and keep group termination:
sessiond checks `/proc/PID/stat` once per second for a zombie leader
while a console session exists.

### Wayland failures

| What dies | What happens |
| --- | --- |
| the greeter | started again after 250 ms, doubling to 8 s while it keeps dying within 10 s; a locked session stays locked |
| the session leader | the session ends |
| the compositor | the session ends, locked or not; PID1 restarts the compositor, then the greeter starts |
| the control connection only | sessiond retries lock, unlock and end. It undoes an unanswered `START`. After an answered `START`, it waits for the same compositor to confirm the reserved active, unlocked ID with `STATUS` before accepting desktop startup. Launch, lock, unlock and termination keep their deadlines. Otherwise a remembered compositor has 30 s to answer `STATUS`, including after a failed `START` send or during child collection. |
| the compositor's answers (30 s) | the compositor is killed, as above. A session that cannot be locked does not stay open |
| the password check | `ERROR code=failed` |
| sessiond | the kernel kills every process of the desktop and the greeter; PID1 restarts sessiond and with it the compositor. Console sessions go on and are taken over; an accepted shutdown is resumed |

The hosted process and dispatch models exercise death, delay and refusal
at job creation, launch, escalation, account checks, display
transitions and PID1 handoff. They also advance time with no more input.

The 30 s deadline for `START`, `LOCK`, `UNLOCK` or `END` belongs to the
transition. Disconnecting, failing to reconnect or replaying a request
does not extend it. Expiry triggers the compositor failure path even with
no open socket, so an unanswered `END` still ends the session.

No failure unlocks: only a granted `UNLOCK` sends the compositor `UNLOCK`.

### Seat and graphical session progress

Deadlines use monotonic time. A confirmed owner, an idle service and an
administrative hold are stable states. Only an accepted root `SWITCH` ends a hold.

| Component | State | Who moves it on and when |
| --- | --- | --- |
| seatd | FREE / IDLE | Client opens, owner leaves or root switches. Only a hold or a failed explicit switch waits for a switch. The end of each pass grants. |
| seatd | Vacant after a failed automatic grant | seatd grants again 1, 2, 4, then 8 s after each failure, for a start and a handback alike. |
| seatd | ACTIVE | Client presents by the first pass after 6 s including handoff or seatd disables it. Ownership lasts until switch, revoke, disconnect or exit. |
| seatd | Hold (chord reported or `REVOKE`) | Root retires any suspended grant with `REVOKE` before switching back to it. |
| seatd | DISABLING / KILLING | Client acknowledges within 2 s or seatd kills it. Exit or a 3 s timeout, each after reading its last reports, retires the client and its connection. |
| Compositor | Disconnected / opening | Client retries every 500 ms. seatd answers `OPEN` or closes. PID1 allows 30 s without startup progress. |
| Compositor | Waiting / suspended | seatd enables or retires the grant. Client renews startup every 5 s. |
| Compositor | Enabled / presented | Client reports failure or first frame by grant expiry, retries lost vblank after 1 s. Disable, chord or EOF suspends it. |
| Native client | Enabled / presented | Client reports failure or its first frame, and `REVOKED` as soon as the chord's event arrives. |
| Compositor, native client | Disabling | Client releases and replies or exits. seatd enforces 2 s. |
| sessiond | Control lost / pending | Retry every 250 ms. Keep the current operation deadline or allow 30 s for `STATUS` from a known compositor before killing it. |
| sessiond | IDLE / REQUESTED | Login triggers `START`. Compositor replies within 30 s or sessiond cancels the request or kills the compositor. |
| sessiond | STARTING | Desktop writes `R` within five minutes or sessiond cancels. It maps nothing before sessiond answers `G`. |
| sessiond | RUNNING / CHECKING / SHOWING | Until the desktop maps, sessiond checks every five minutes and allows 30 s for a reply. A matching `ready=0` keeps the session alive. Lock, logout or exit changes a shown session. |
| sessiond | LOCKING / LOCKED / UNLOCKING | Compositor confirms each change within 30 s. A lock waits for authenticated unlock or termination. |
| sessiond | FAILED / ENDING | Compositor answers `END` in 30 s or sessiond kills it. sessiond reaps children and repeats collection as needed (3.5 s to KILL, 5 s to recheck). |

### Limits

- The administrator is uid 0 (`docs/native-users.md`). Logging in to the
  desktop as `root` runs every program in it as root; the ordinary user of
  the first start uses [`admin`](ADMIN.md) instead.
- Nothing a user starts in the desktop outlives it. A program that calls
  `setsid`, such as a terminal's shell or a daemon, stays in the job and
  ends with it.
- The kernel's UNIX socket and stream buffer tables are system-wide. Their last
  32 slots are kept for callers below uid 1000, so an ordinary user's programs
  cannot keep the lock screen from reaching sessiond; an administrator's
  session runs as uid 0 and shares that reserve, so its programs can.
- One graphical session at a time; there is no switching between users.

## Seat client contract

Sessiond also prepares `/var/display` (0700, display:display) for the
compositor's machine-wide output choice. A read-only disk still permits
temporary changes.

The compositor is a seat client: connect to `/run/seatd.sock` (require a
root peer), send `OKSEAT1 OPEN`, wait for `OKSEAT1 ENABLE grant=G`, then
`OK_SEAT_IOC_ACQUIRE` and present only while enabled. Report
`ACQUIRED grant=G generation=N` when the vblank event of the first frame
arrives (`OK_DISPLAY_PRESENT_EVENT`): only the holder gets it, and a revocation
is told first. The success of a PRESENT with `WAIT_VBLANK` proves nothing, for
the kernel does not look at the lease again after that sleep.
A failed grant cannot be retried until a fresh ENABLE.
On `OKSEAT1 DISABLE grant=G` stop presenting, call
`OK_SEAT_IOC_RELEASE` and send `DISABLED grant=G` within 2 s, or seatd kills
it. A client ends every lease in one place, whatever made it stop: DISABLE, a
failed presentation, the display's revocation event or a lost connection.
There RELEASE returning EACCES means the rescue chord was first, and the client
sends `REVOKED grant=G` before anything else about that grant.
Any other release error forces exit without an acknowledgement.
Both clients drain any outstanding display events before ACQUIRE.
Buffers survive a DISABLE (they belong to the process); after the next
ENABLE it acquires again and presents. EOF on the seatd connection means
seatd went away: release the lease. The graphical image has one seat client,
the compositor PID1 starts; `sessionctl launch` and `sessionctl activate` are
for clients that run in sessions of their own. `apps/compositor/seat_client.c`
implements this ([COMPOSITOR](COMPOSITOR.md), "Sessions").

## Evidence

- Hosted (`tests/tools/test_sessiond_loop.py`, case `model`): a seeded
  scheduler (`tests/seat_loop_model.c`) runs the real main loops of seatd and
  of two `seatclient`s, stopping them at their socket, device, poll and signal
  calls, the compositor's seat client and seat0 backend, and sessiond's
  handlers. In between processes crash, exit and are reaped, bytes arrive in
  pieces or without end, the chord is pressed, another process takes the lease,
  vblanks stop and up to three administrators switch and revoke at a time. It
  checks messages, signals, replies and the lease as they happen, with its own
  account of who may be asked again. After each burst it lets everybody run and
  asks for a justified state: an owner that seatd and the kernel agree on, or a
  hold or failed switch that explains the vacancy. The kernel, sockets, clock
  and event loop are simulated, as are the compositor's damage and drawing, and
  sessiond's own loop is not part of the random order. Set
  `OK_TEST_KERNEL_SDK` for the UAPI headers. The binary takes
  `model FIRST COUNT`; `MODEL_TRACE=1` prints the messages of a seed.
- Hosted (`tests/tools/test_seat_broker_policy.py`, `test_session_table.py`): the
  broker state machine (handover order, stale grants, deadline kill,
  disconnect, zombie timeout, revoke hold, table limits) and both wire
  formats with canonical round trips and refusals. Not guest evidence.
- QEMU (`scripts/test_seat_broker.py`): seatd under PID1, three clients,
  switches checked by QMP screendumps of the virtio-gpu, the forced
  revocation of a client that ignores DISABLE, increasing lease generations,
  REVOKE, `service-ctl restart seatd`, clean halt. Results:
  [SERVICES_COMPLETE](qualification/SERVICES_COMPLETE.md).
- Hosted (`tests/tools/test_sessiond.py`): sessiond's own code as a host
  process with a scripted compositor, greeter and session leader; every
  request and its permissions, the locking order, each failure above, lost
  connections, shutdown and the refused shutdown. The kernel's credentials,
  the stores and PBKDF2 are stand-ins. Not guest evidence.
- QEMU (`scripts/test_session_devices.py`): devd, seatd and sessiond under
  PID1; the seat0 policy applied; two sessions, `sessionctl activate`
  switching seat0 by kernel session, termination handing the seat back,
  runtime directory removal.
- QEMU (`scripts/test_desktop_services.py`): the graphical graph as the image
  has it, with the real stores, credentials and seat, and stand-ins for the
  three programs that draw: enrollment against a waiting console enrollment,
  wrong and right passwords, lock and unlock, logout, a second user, a user
  refused on the seat, killed greeter, leader, compositor and sessiond, and a
  shutdown from the session. Passed on all ten profiles.
- QEMU (`scripts/test_desktop_shell.py`, [DESKTOP_SHELL](DESKTOP_SHELL.md)):
  the real compositor, greeter and desktop on the same image.

## The graphical image

In [the startup graph](STARTUP.md), the console (getty and login), devd,
seatd, logd, timed, resolved, optional netd and admind start independently.
Sessiond waits for both the device policy and the seat listener. Restarting
devd retires sessiond and its dependents while seatd keeps listening.
The compositor (71) follows sessiond. The stager
selects `/bin/window-compositor` for native windows. It signals PID 1
when the seat broker acknowledges registration. The Wayland program
`/bin/compositor` signals after first presentation. On native windows,
PID1 also starts [audiod](qualification/DESKTOP_AUDIO.md) as audio (73)
after sessiond. Sessiond grants playback only after showing a user desktop,
revokes it at the start of locking and on logout, and keeps the inherited
capability out of greeter and console launches. On registration with a new
compositor it restores stale or inactive playback only for a running,
shown and unlocked session. It is the distribution's graph
whenever the compositor, desktop and userland builds are configured:
`xmake -b rootfs-desktop` packs `rootfs.desktop.img`
([RUNNING_THE_DESKTOP](RUNNING_THE_DESKTOP.md)). netd is left out when no
network programs are configured; without one of the three builds the image has
`config/services-login.conf` and says that it has no desktop.
Compositor and desktop admission checks current source, driver and linker
inputs as well as the pinned manifests and artifacts. For the graphical
graph, staging requires matching build modes and protocol capabilities.
The Wayland compositor provides first-map status and reports seat revocation.
The greeter uses combined enrollment and the desktop acknowledges startup.
The native daemons identify the corresponding protocols in their ready
records. Rebuild mismatched components together. There is no run-time
negotiation with older peers.
`--desktop_session=stand-ins` packs the image of the gate above. The
stand-in compositor speaks OKCOMP1, so this fixture selects the matching
sessiond even when the default desktop backend is native. The graphical
workflow exercises the native window protocol with the real programs.

## Kernel interfaces still missing

- A broker-side revoke (`OK_SEAT_IOC_REVOKE` on `/dev/seat0` from a
  privileged process, delivering `OK_DISPLAY_EVENT_LEASE_REVOKED` to the
  holder) so a switch need not kill an unresponsive holder. It needs a new
  public UAPI; the graphical image has one seat client and never switches.
- A lease query (holder pid and generation) so seatd can verify a client's
  ACQUIRED report and detect a lease taken around it.
