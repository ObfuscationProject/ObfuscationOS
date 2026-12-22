# Seat and session services (WT3.5)

`seatd` brokers the kernel's seat0 lease between sessions and `sessiond`
keeps the login sessions those leases belong to. Both are native (okcrt)
root services supervised by PID1: the seat0 nodes are reachable only from
the native personality (kernel `docs/modules/display-input.md`, "Not yet").
Their protocols are plain UNIX-socket line protocols, so a client of either
personality can speak them once it can reach the seat nodes.

## What the kernel gives and what it does not

The kernel lease (`/dev/seat0`, `OK_SEAT_IOC_ACQUIRE`/`RELEASE`) belongs to
the process that acquired it. Nobody can hand it to another process, query
who holds it or revoke it from outside: only the holder's RELEASE, its exit
or the kernel rescue chord (Ctrl+Alt+Backspace) end it. The seat nodes are
mode 0666 and the device filesystem refuses chmod/chown, so any process may
ACQUIRE while the lease is free.

The broker therefore arbitrates by protocol and enforces by process
lifetime: it ENABLEs one client at a time, which then acquires the lease
itself, and before it ENABLEs the next client it DISABLEs the current one and
waits until that client released the lease (it acknowledges) or is gone. A
client that does not acknowledge within 2 s is killed (SIGKILL); its exit
makes the kernel release the lease. seatd never assumes a lease ended before
the acknowledgement or the holder's death. A process that bypasses seatd can
still take a free lease: the next enabled client's ACQUIRE then fails with
EBUSY, which it reports to seatd (`ACQUIRE-FAILED errno=16`). See "Kernel
interfaces still missing" below.

## seatd

`apps/seatd` (transport), `apps/seat/seat_broker.c` (pure policy),
`apps/seat/seat_protocol.c` (wire format). Socket `/run/seatd.sock`, mode
0666, in the root-owned `/run`; a stale name is reclaimed only after
ECONNREFUSED. Readiness (PID1 notify) means the socket listens.

Protocol `OKSEAT1`, one LF-terminated ASCII line of at most 96 bytes,
canonical decimals:

| Direction | Message | Meaning |
| --- | --- | --- |
| client to seatd | `OKSEAT1 OPEN` | register as a seat client (keeps the connection) |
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
misbehaving client the forced revocation is tested with.

A killed holder that is never reaped stays a zombie whose `kill(pid, 0)`
still succeeds. After 3 s seatd hands the seat on anyway and logs
`exit-unconfirmed`; the kernel already ended the lease at exit, so the next
ACQUIRE succeeds (and would report EBUSY if it had not).

## sessiond

`apps/sessiond`, `apps/session/session.c` (pure table and protocol). Socket
`/run/sessiond.sock`. A session is bound to a kernel session ID: its leader
registers itself (`OKSESS1 CREATE tty=NAME`), and sessiond takes pid and uid
from `SO_PEERCRED` and requires `getsid(pid) == pid`. It creates the user's
runtime directory `/run/user/UID` (0700, owned by the user), drops the
session when the leader is gone and removes the directory with the user's
last session.

| Request | Reply |
| --- | --- |
| `OKSESS1 CREATE tty=NAME` | `OKSESS1 CREATED id=N` or `OKSESS1 ERROR code=not-session-leader\|exists\|busy\|runtime-directory` |
| `OKSESS1 LIST` | `OKSESS1 LIST sessions=N active=ID`, `SESSION id= uid= leader= sid= tty= seat=0\|1` lines, `END` |
| `OKSESS1 ACTIVATE id=N` (root) | sessiond asks seatd for its clients, finds the one whose process is in kernel session N (`getsid`), sends seatd `SWITCH`; `OK` or `ERROR code=no-seat-client\|seatd-unavailable\|seat-switch-refused` |
| `OKSESS1 TERMINATE id=N` (root) | SIGTERM to the session's process group; `OK` |

`sessionctl launch TTY PROGRAM [ARGS...]` forks a child that creates a kernel
session (`setsid`), registers it and executes PROGRAM as the session leader;
the parent returns at once, so PID1 adopts and reaps the leader.
`sessionctl list | activate ID | terminate ID` are the other requests.

WT2.2's `login` does not call sessiond yet: its executable is part of the
console-login product's exact admission inventory, and wiring it is the next
step of this worktree (login would CREATE after authentication, before it
drops privileges and execs the shell). Until then sessions come from
`sessionctl launch`.

## Compositor contract (for `feat/compositor`)

The compositor is a seat client: connect to `/run/seatd.sock` (require a
root peer), send `OKSEAT1 OPEN`, wait for `OKSEAT1 ENABLE grant=G`, then
`OK_SEAT_IOC_ACQUIRE` and report `ACQUIRED grant=G generation=N`; present
only while enabled. On `OKSEAT1 DISABLE grant=G` stop presenting, call
`OK_SEAT_IOC_RELEASE` and send `DISABLED grant=G` within 2 s, or seatd kills
it. Buffers survive a DISABLE (they belong to the process); after the next
ENABLE it acquires again and presents. EOF on the seatd connection means
seatd went away: release the lease. Launch the compositor through
`sessionctl launch` (or, later, login) so `sessionctl activate` can switch to
its session. `apps/compositor/seat_client.c` implements this
(docs/COMPOSITOR.md, "Sessions").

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
- QEMU (`scripts/test_session_devices.py`): devd, seatd and sessiond under
  PID1; two sessions, `sessionctl activate` switching seat0 by kernel
  session, termination handing the seat back, runtime directory removal.

## Kernel interfaces still missing

- A broker-side revoke (`OK_SEAT_IOC_REVOKE` on `/dev/seat0` from a
  privileged process, delivering `OK_DISPLAY_EVENT_LEASE_REVOKED` to the
  holder) so a switch need not kill an unresponsive holder.
- A lease query (holder pid and generation) so seatd can verify a client's
  ACQUIRED report and detect a lease taken around it.
- Access control on the seat nodes (devfs chmod/chown, or ACQUIRE limited to
  a broker grant) so only seatd's grantee can acquire.
- Linux-personality access to the seat nodes for a musl compositor.
