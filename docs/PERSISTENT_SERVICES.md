# Bounded boot-time service configuration

The static-musl production service manager reads `/etc/services.conf` before
launching children. It retains the existing bounded graph lifecycle: simple
exec readiness, inherited notify-pipe acknowledgement, oneshot successful exit,
generation-bound dependency retirement, bounded restart and reverse-order stop.
This is an OS policy extension; no Kernel ABI change is required.

```text
OK_SERVICE_MANIFEST 1
service console simple /bin/oksh -
```

The first line is mandatory. Records have exactly five fields separated by one
ASCII space: `service`, a unique name, `simple|notify|oneshot`, an absolute
executable path, and a comma-separated list of dependency names or `-`.
Dependencies can refer forward to later records. Blank lines and full-line
comments starting with `#` are allowed. Every line ends in LF. Names use ASCII
letters, digits, dash and underscore, have at most31 bytes and cannot equal `-`;
executable paths have at most95 bytes. At most sixteen services and4096 total
bytes are accepted. There is no shell evaluation, quoting, argument syntax,
live reload or credential policy in this version.

Unknown directives/modes/dependencies, duplicate names/edges, cycles, NUL,
non-ASCII/control bytes, excess fields and limits refuse the whole graph.
The parser owns its strings; the running graph binds pointers only to committed
storage. Failure publishes neither a partial manifest nor a partial graph.

The manager pins and checks root-owned `/etc`, then opens the final file with
NOFOLLOW, CLOEXEC and NONBLOCK. Root-controlled `/` and mounted-root authority
are trusted boot prerequisites. The file must be a root-owned regular file
without group/other write bits. Metadata changes, inconsistent size/EOF, I/O
and close failures refuse before any launch. A missing final `services.conf`
retains the default console; missing `/etc` or any present invalid/insecure file
does not fall back. Invalid configuration produces a `config-invalid` event.

Rootfs staging validates one immutable snapshot of `config/services.conf` before
manager admission or output replacement. Admission binds those same parsed bytes
to the sealed configuration digest; staging writes them without rereading the
source path, with mode0644. The existing ext4
rootfs normalization establishes guest uid/gid0 and `/etc` mode0755, independently
of host ownership. The production static-musl dependency seal uses profile
`bounded-boot-manifest-noargs-v2`, pins the parser/loader headers and default
config bytes, and rejects legacy fixed-graph seals and test-manager artifacts.

Hosted parser, loader, actor and packaging controls do not qualify guest
execution. Fresh exact SDK-only production builds and config-driven QEMU
workflows are separate gates. No full M7, authenticated service IPC, durable
configuration update, Internet networking, desktop or physical claim follows.

## WT3.5 services

The production PID1 (`apps/init/native_supervisor.c`) runs these manifests;
each new service is a native notify service whose readiness is a listening
socket or a first published state:

| Service | Program | Readiness | Document |
| --- | --- | --- | --- |
| `devd` | `/bin/devd` | first complete scan with required device policy verified | [DEVICE_MANAGER](DEVICE_MANAGER.md) |
| `seatd` | `/bin/seatd` | `/run/seatd.sock` listening | [SEAT_SESSION](SEAT_SESSION.md) |
| `sessiond` | `/bin/sessiond` | `/run/wayland` made, `/run/sessiond.sock` listening | [SEAT_SESSION](SEAT_SESSION.md) |
| `compositor` | `/bin/compositor` (static musl) | lease acquired and first frame presented | [COMPOSITOR](COMPOSITOR.md) |
| `logd` | `/bin/logd` | store open, `/run/logd.sock` listening; optional `/etc/logd.conf` rotation policy | [NATIVE_LOGGING](qualification/NATIVE_LOGGING.md) |
| `netd` | `/bin/netd` (static musl) | simple: a DHCP exchange with retransmissions has no bound worth restarting the client for; `/run/netd/state` reports the lease | `config/services-net.conf`, [NET_SERVICES](qualification/NET_SERVICES.md) |

`config/services-desktop.conf` orders them `devd`, `seatd` (after devd),
`sessiond` (after seatd) and `compositor` (after sessiond, as user 71);
sessiond starts the greeter and the session itself. The console must not depend on a service an
operator restarts: `service-ctl restart` restarts dependents, so
`config/services-net.conf` keeps the console independent of netd.

[PID1](native-init.md#maintenance-console-and-service-supervision) waits for
exits and descriptor events between graph actions. The single-client servers
`logd`, `timed` and `resolved` wait indefinitely on their listeners when free.
With a client they wait for request bytes or reply space up to the current
absolute deadline. They sample the monotonic clock again after handling
input or output and skip the wait if the deadline has passed. A socket
error ends the client session even if a receive would still block.
An interrupted check for trailing bytes retries the
buffered request immediately. If the descriptor table fills, the server waits
50 ms before trying to accept again. If poll returns `ENOMEM` or `EAGAIN`,
these servers and `seatd` read the clock again for any pending deadline
and sleep for at most 50 ms or the remaining time, whichever is shorter.
They retry nonblocking I/O even if poll capacity stays exhausted.

`netd` waits for DHCP packets or the next retransmission, renewal, rebinding
or expiry time. If it cannot read the clock to compute the wait, it polls
for at most 50 ms before checking again. If poll returns `ENOMEM` or
`EAGAIN`, netd sleeps for at most 50 ms, capped by the remaining time to
the next DHCP action. It then tries a nonblocking receive so queued offers
and acknowledgements can advance acquisition and renewal. An interrupt
returns to the state machine. A permanent wait failure ends acquisition
or retires the current lease and starts transport recovery.

The default long-running netd also waits for controls on /run/netd.sock,
from the first DHCP attempt through retry waits, reacquisition, renewal
and static operation. A root peer can send OKN1 DHCP or OKN1 FIXED
ADDRESS/PREFIX GATEWAY with LF. A dash omits the gateway. The prefix is
1–30 and the addresses must be distinct usable hosts on the same subnet.
The peer must stay connected for the reply. A request has 250 ms after
accept. EOF, an expired request or a short acknowledgement leaves the
current profile and any acquisition intact. A full OKN1 OK admits the
new profile, closes the old DHCP transport and interrupts acquisition
without waiting for a lease timeout. When switching to DHCP the state
reports method none and applied no during acquisition. Check /run/netd/state
for the applied address. DHCP retries use the boot configuration for
fallback. Restarting netd restores the boot address policy.

Lease information goes to /run/netd/lease.conf. The active resolv.conf
in that directory initially points there. A root peer can send resolved
OKR1 DNS followed by one unicast IPv4 address or auto and LF. The service
switches the link atomically between manual.conf and lease.conf and
answers OKR1 OK or OKR1 ERROR. When manual DNS is already active, replacing
manual.conf alone commits a change. A request whose peer is already gone
at dispatch leaves the selection intact. Renewal leaves manual DNS in effect.
The image's /etc/resolv.conf follows the active link. The hosts lookup
protocol remains local.

The graph holds sixteen services (`SG_CAPACITY`, one bit each in the 16-bit
dependency masks). A notify service has 30 s from its launch to its readiness
byte (`SG_READY_MS`). A byte observed at the deadline times out and PID1
stops and restarts the service. PID1 discards late readiness during
retirement. The registered compositor sends `W` every five seconds while
waiting for a grant or under a rescue hold and on grant retirement.
Only `R` releases dependents. This allows the compositor time to map its
buffers and probe its seat on an emulated CPU. An orderly shutdown has
34 s after PREPARE for the whole graph and all adopted processes (`NC_QUIESCE_MS`).
Each service gets 1.5 s after TERM. PID1 retries KILL every 500 ms until
reap within that overall budget.

PID1 reserves a `/proc` descriptor before service launch when control is
enabled. During a power action, once the graph has stopped, it attempts
SIGTERM for listed PIDs above 1 without opening status files. A sweep
ends at EOF or when the count of positive PIDs across all pages reaches
the SDK process capacity. Even a partial
pass that attempted a signal advances to the next stage. If children
remain, PID1 scans again with SIGKILL after 1.5 s and every 500 ms
thereafter. Only a fresh ECHILD permits commit within the original
shutdown deadline. `quiesce` signals only the services
and waits for the rest.
