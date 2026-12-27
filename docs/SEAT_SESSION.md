# Seat and session services (WT3.5)

`seatd` brokers the kernel's seat0 lease and `sessiond` keeps the login
sessions: the console's, and the graphical one it starts itself. Both are
native (okcrt) root services supervised by PID1. Their protocols are plain
UNIX-socket line protocols, spoken by programs of both personalities. The
agreed interfaces of the graphical session are in
[DESKTOP_CONTRACT](plans/DESKTOP_CONTRACT.md); this page says how the two
services implement them.

## What the kernel gives and what it does not

The kernel lease (`/dev/seat0`, `OK_SEAT_IOC_ACQUIRE`/`RELEASE`) belongs to
the process that acquired it. Nobody can hand it to another process, query
who holds it or revoke it from outside: only the holder's RELEASE, its exit
or the kernel rescue chord (Ctrl+Alt+Backspace) end it. The kernel creates
the seat nodes (`/dev/seat0`, `/dev/display*`, `/dev/input/event*`)
`root:root` 0600 and lets root change their owner and mode; whoever can open
`/dev/seat0` may ACQUIRE a free lease, and whoever can open an event node may
read it. Access is therefore decided when the node is opened.

## Who may use the seat

- `config/devd-desktop.conf`, staged as `/etc/devd.conf` in the graphical
  image, gives the thirteen seat nodes to `display` (71), mode 0600. devd
  applies it in its first scan, before it reports ready, and again to a node
  that appears later. Without that file the nodes stay root's.
- seatd registers only seat clients that run as root or as `display`
  (`ERROR code=permission` for any other `OPEN`), so nobody else can queue
  for the seat or make the holder give it up.

A user's program can so neither take the screen nor read the keyboard, even
while the lease is free. Everything it shows or reads goes through the
compositor.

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
| | `OKSEAT1 ACQUIRED grant=G generation=N` | the kernel lease it took for grant G |
| | `OKSEAT1 ACQUIRE-FAILED grant=G errno=E` | its ACQUIRE failed |
| | `OKSEAT1 DISABLED grant=G` | it released the lease after DISABLE |
| | `OKSEAT1 STATUS` | one-shot status (anyone) |
| | `OKSEAT1 SWITCH id=N` | one-shot: give the seat to client N (root peer) |
| | `OKSEAT1 REVOKE` | one-shot: take the seat and keep it free until a SWITCH (root peer) |
| seatd to client | `OKSEAT1 OPENED id=N` | registration reply |
| | `OKSEAT1 ENABLE grant=G` | acquire the lease now |
| | `OKSEAT1 DISABLE grant=G` | release it and acknowledge |
| | `OKSEAT1 OK`, `OKSEAT1 ERROR code=NAME` | control replies |
| | `OKSEAT1 STATUS active=ID enables=N switches=N revocations=N forced=N`, `CLIENT ...` lines, `END` | status |

Authority comes from `SO_PEERCRED` at connect time, never from a request.
Policy: the first registered client is enabled while the seat is free; when
the holder leaves, the pending SWITCH target or else the oldest waiting
client is enabled; after REVOKE nobody is enabled until a SWITCH. A client
whose connection closes while it is enabled is treated as unresponsive and
killed if its process still exists. At most four clients; a fifth gets
`ERROR code=busy`.

`seatctl status | switch ID | revoke` is the control client.
`apps/seatclient NAME RRGGBB [--ignore-disable]` is a minimal client (the
pattern a compositor follows: create buffers, OPEN, on ENABLE acquire and
present, on DISABLE release and acknowledge); `--ignore-disable` makes it the
misbehaving client the forced revocation is tested with. Like `seatprobe`,
it retries a display still retiring from a previous lease. On `EAGAIN` the
tools wait 25, 50, 100, 200 and 400 ms before successive attempts, leaving
time for the seatd reply. Only a successful present can supply a vblank.

The broker waits for socket traffic or the next registration or disable
deadline. It checks the clock after waking and again after each receive.
Expiry wins over OPEN or DISABLED even if only the final byte arrives at
the deadline. Each connection gets one receive per pass. When a socket
reports both input and a terminal error, the broker reads a buffered
DISABLED before disconnecting. A departing client cannot register or
regain the seat during handover. A terminal error with no input closes
the connection immediately. On poll `ENOMEM` or `EAGAIN`, the broker sleeps for
up to 50 ms, capped by the remaining time to the next deadline, then
tries nonblocking I/O.
Only a holder already sent SIGKILL needs a liveness check every
50 ms, up to its exit deadline. Before waiting, the broker drops closing
connections with no pending output. This includes invalid first requests
and clients whose output queue overflowed. A queued control reply drains
before the connection closes.

A killed holder that is never reaped stays a zombie whose `kill(pid, 0)`
still succeeds. After 3 s seatd hands the seat on anyway and logs
`exit-unconfirmed`; the kernel already ended the lease at exit, so the next
ACQUIRE succeeds (and would report EBUSY if it had not). Whether the broker
observes exit or reaches the exit deadline, it closes any inherited connection
before reusing the registration slot.

## sessiond

Before starting the guard, sessiond opens a native child event descriptor
(syscall 1036, version 1). It polls for exits alongside the listener, clients,
account pipe and compositor. Only `waitpid` collects status. An idle login
screen needs no timer. Requests, compositor replies and reconnects, the first
surface, greeter backoff and power retries supply deadlines. While a console
session or a termination sweep needs checks on nonchildren, sessiond also
wakes at most 100 ms later. Five seconds after SIGKILL, surviving
members still keep the session registered. The guard continues its own
cleanup on sessiond exit. A replacement greeter waits for the old greeter's
entire session to disappear. Poll allocation pressure backs off for up to
50 ms within the next deadline, then tries one nonblocking pass over
the listener, clients, account pipe and compositor before timer work.

| Source | Holds |
| --- | --- |
| `apps/session/session.c` | the session table and the `OKSESS1` wire format (pure) |
| `apps/session/compositor_protocol.c` | sessiond's side of `OKCOMP1` (pure) |
| `apps/sessiond/accounts.c` | the account stores and password checks, in a child |
| `apps/sessiond/process.c` | credentials, environment, runtime directories, ending a kernel session, the guard |
| `apps/sessiond/main.c` | the event loop and the policy |

The socket is `/run/sessiond.sock`. Authority comes from `SO_PEERCRED`, never
from a request. A connection carries one request; an incomplete one is dropped
after 5 s, and one user may hold five of the twelve connections.
The deadline wins over input observed at or after expiry, including a
final request byte or a queued compositor reply. Greeter restart delays
start when sessiond collects the exit, even after a synchronous ACTIVATE.
Terminal socket errors close even a watcher or a half-closed connection.
Sessiond reads any signalled input once before disconnecting a valid
descriptor and reconnects on loss of the compositor channel.

A session is bound to a kernel session ID. It creates the user's runtime
directory `/run/user/UID` (0700, owned by the user) and removes it, with its
contents, when the user's last session ends.

**Console sessions** register themselves: `CREATE tty=NAME`, and sessiond
takes pid and uid from the peer and requires `getsid(pid) == pid`. The console
login does that after it dropped its credentials (`apps/login/register.c`);
it waits at most 2 s and goes on without sessiond. `sessionctl launch TTY
PROGRAM` does it for a program. The record goes when the leader does.

**The graphical session** is started here. There is at most one.

| Request | Peer | Reply |
| --- | --- | --- |
| `CREATE tty=NAME` | a session leader | `CREATED id=N` or `ERROR code=not-session-leader\|exists\|busy\|runtime-directory` |
| `LIST` | any | `LIST sessions=N active=ID`, `SESSION id= uid= leader= sid= tty= seat=0\|1` lines, `END` |
| `ACTIVATE id=N` | root | switches seatd to the client in kernel session N; `ERROR code=no-seat-client\|seatd-unavailable\|seat-switch-refused` |
| `TERMINATE id=N` | root | a console session: SIGTERM to its process group; the graphical one: as `LOGOUT` |
| `STATE` | any | `STATE accounts=unconfigured\|ready greeter=0\|1 active=N` |
| `USERS` | greeter | `USER uid=U name=NAME` lines, `END` |
| `ENROLL user= secret=` | greeter | `OK`, `ERROR code=configured\|name\|failed` |
| `AUTHENTICATE user= secret=` | greeter | `CREATED id=N`, `ERROR code=denied\|unconfigured\|busy\|display\|failed` |
| `LOCK id=N` | the session's user, root | `OK` once the compositor confirmed it |
| `UNLOCK id=N secret=` | greeter | `OK`, `ERROR code=denied\|not-locked\|busy\|display` |
| `LOGOUT id=N` | the session's user, root | `OK`; the end is an event |
| `SHUTDOWN`, `REBOOT` | root, greeter, the session's user | `OK`, then the orderly path |
| `WATCH` | any | `OK`, then `OKSESS1 EVENT ...` lines |

Every request may also get `ERROR code=permission\|no-session\|invalid\|busy\|shutdown\|timeout`.
`sessionctl` has a subcommand for each request without a secret.

### Password checks

PBKDF2 with 600000 rounds takes seconds on real hardware and many under
emulation, so a child does it (one at a time; a second request is `busy`).
It closes every inherited descriptor, opens the console login's stores under
their writer lock (`apps/login/lock.h`), releases the lock, derives, and
writes one result into a pipe. A check that ends without a result is
`failed`, never granted. A denial is reported a second after the check, and an
unknown name costs the same derivation as a known one. A console login that
was interrupted between staging and publishing is completed here in the same
order, after its owner authenticated. `ENROLL` derives first and then, under
the lock, requires that no administrator exists. A console enrollment that
is waiting at the same time checks after each answer and once a second while
idle. It reports the new account and returns to the login prompt without
waiting for Enter. Secrets are cleared in the parent once the child has them and
in the child after use; no record or error contains one.

### Lifecycle

1. sessiond creates `/run/wayland` (71:71, 0711) before it reports ready; the
   compositor, which depends on it, binds `control` there. sessiond connects
   only if directory, socket and peer belong to `display`.
2. While nobody uses the screen it asks for the greeter's socket and starts
   `/bin/wlgreeter` as 72.
3. After `AUTHENTICATE` it asks for the session's socket (`START`) and starts
   `/bin/wldesktop` as the user: own kernel session and process group,
   standard input from `/dev/null`, no other descriptor, umask 0077, in the
   user's home, with exactly the environment of the contract. The greeter goes
   when the session's first surface is shown (`EVENT ready`), or after 30 s.
4. `LOCK`, or ten minutes without input (`EVENT idle`), locks: the request is
   answered after the compositor's confirmation, then the greeter runs in
   lock mode. `UNLOCK` checks the password of the session's account.
5. The end: `END` at the compositor, which closes the windows and allows 5 s,
   then SIGTERM and after 3.5 s SIGKILL to every process of the kernel session
   (the desktop gives its programs 2 s and then exits by itself).
   Both sessiond and its guard enumerate `/proc` and check `getsid()` across
   process groups. Before admission each reserves an independently positioned
   directory description. Neither waits for a process slot or a fresh open
   description to signal the programs holding those resources. A failed or incomplete
   scan keeps the session registered for another pass. Only a complete
   empty scan allows cleanup. A zombie is no longer alive, even when its
   parent never waits. Discovery and cached checks exclude a confirmed
   `Z` in `/proc/PID/stat`. Unknown state keeps a matching PID eligible for
   signals and retry. Sessiond still collects its own children with `waitpid`.
   Each sweep saves its own directory cookie after four batches. The member
   array bounds simultaneous members only. The last PID in the kernel's
   `/proc/loadavg` bounds a walk under churn. Before declaring emptiness at
   that boundary the scanner samples again and covers the new range too.
   A missing bound requires actual directory EOF.
6. `SHUTDOWN` and `REBOOT` answer pending authentication and unlock checks
   with `ERROR code=shutdown`, discard buffered results and kill any still
   outstanding check. The child collector reaps it. Enrollment can be
   writing the account store and is allowed to finish. A reserved login
   gets `END` and the same client error. A late `START` reply cannot
   launch the desktop. Sessiond ends the graphical session and greeter
   before asking PID1 on `/run/init.sock`, subject to the deadline below.

**Shutdown bound.** From first acceptance, sessiond allows at most 40 s for
local teardown, including compositor replies, enrollment and survivors.
It then asks PID1 even with work outstanding and keeps its sweep records.
PID1 stops services, quiesces remaining processes and seals the root.
Sessiond budgets another 12 s for the handoff, including five attempts,
one-second exchanges and the fallback from unsupported power-off to halt.
Repeated power requests never reset the clock. Within 52 s sessiond has
either handed off or stopped trying. On failure login can resume once
cleanup and guard recovery permit. These are monotonic event-loop deadlines,
assuming sessiond runs and kernel calls return. PID1's own shutdown
and the hardware power switch have separate timing.

### Failures

| What dies | What happens |
| --- | --- |
| the greeter | started again after 250 ms, doubling to 8 s while it keeps dying within 10 s; a locked session stays locked |
| the session leader | the session ends |
| the compositor | the session ends, locked or not; PID1 restarts the compositor, then the greeter starts |
| the control connection only | sessiond reconnects and repeats pending lock, unlock or end requests. It cancels an interrupted start on reconnection |
| the compositor's answers (30 s) | the compositor is killed, as above. A session that cannot be locked does not stay open |
| the password check | `ERROR code=failed` |
| sessiond | its guard, a child that holds the read end of a pipe and a list of the kernel sessions, ends them and exits; PID1 restarts sessiond and with it the compositor |

The hosted process and dispatch models exercise death, delay and refusal
at guard registration, discovery, escalation, account checks, display
transitions and PID1 handoff. They also advance time with no more input.

The 30 s deadline for `START`, `LOCK`, `UNLOCK` or `END` belongs to the
transition. Disconnecting, failing to reconnect or replaying a request
does not extend it. Expiry triggers the compositor failure path even with
no open socket, so an unanswered `END` still leads to a session sweep.

The guard starts orphan cleanup only on pipe EOF. If the pipe wait cannot
allocate, it keeps the healthy desktop and retries after 50 ms. A broken
channel or partial record makes the guard exit for replacement.

If the guard dies, sessiond remains the owner of every session and continues
teardown. It suspends admission and greeter launches until a replacement
has accepted all current SIDs, including sweeps in progress. It retries
creation or replay every 250 ms. A failed replay retires the child before
closing its pipe so it cannot mistake partial replay for an orphaned desktop.
Guard writes are nonblocking.

No failure unlocks: only a granted `UNLOCK` sends the compositor `UNLOCK`.

### Limits

- The first administrator is uid 0 (`docs/native-users.md`), so the
  administrator's desktop and every program in it run as root.
- A program that calls `setsid` leaves the session. Before signalling even
  a cached PID, the scanner rechecks its SID. It drops departures and retries
  uncertain lookups without signalling. A concurrent `setsid` can still race
  the separate signal syscall. A terminal's shell leaves on purpose and is
  hung up when the terminal closes its pty.
- The kernel's UNIX socket and stream buffer tables are system-wide. Their last
  32 slots are kept for callers below uid 1000, so an ordinary user's programs
  cannot keep the lock screen from reaching sessiond; an administrator's
  session runs as uid 0 and shares that reserve, so its programs can.
- One graphical session at a time; there is no switching between users.

## Seat client contract

The compositor is a seat client: connect to `/run/seatd.sock` (require a
root peer), send `OKSEAT1 OPEN`, wait for `OKSEAT1 ENABLE grant=G`, then
`OK_SEAT_IOC_ACQUIRE` and report `ACQUIRED grant=G generation=N`; present
only while enabled. On `OKSEAT1 DISABLE grant=G` stop presenting, call
`OK_SEAT_IOC_RELEASE` and send `DISABLED grant=G` within 2 s, or seatd kills
it. Buffers survive a DISABLE (they belong to the process); after the next
ENABLE it acquires again and presents. EOF on the seatd connection means
seatd went away: release the lease. The graphical image has one seat client,
the compositor PID1 starts; `sessionctl launch` and `sessionctl activate` are
for clients that run in sessions of their own. `apps/compositor/seat_client.c`
implements this ([COMPOSITOR](COMPOSITOR.md), "Sessions").

## Evidence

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

`config/services-desktop.conf` is the service graph: console (getty and
login), logd, timed, resolved, netd, devd, seatd after devd, sessiond after
seatd, and the compositor (71) after sessiond. It is the distribution's graph
whenever the compositor, desktop and userland builds are configured:
`xmake -b rootfs-desktop` packs `rootfs.desktop.img`
([RUNNING_THE_DESKTOP](RUNNING_THE_DESKTOP.md)). netd is left out when no
network programs are configured; without one of the three builds the image has
`config/services-login.conf` and says that it has no desktop.
`--desktop_session=stand-ins` packs the image of the gate above.

## Kernel interfaces still missing

- A broker-side revoke (`OK_SEAT_IOC_REVOKE` on `/dev/seat0` from a
  privileged process, delivering `OK_DISPLAY_EVENT_LEASE_REVOKED` to the
  holder) so a switch need not kill an unresponsive holder. It needs a new
  public UAPI; the graphical image has one seat client and never switches.
- A lease query (holder pid and generation) so seatd can verify a client's
  ACQUIRED report and detect a lease taken around it.
