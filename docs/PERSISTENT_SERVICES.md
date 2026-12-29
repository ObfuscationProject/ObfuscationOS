# Bounded boot-time service configuration

The desktop uses the [native PID 1](native-init.md) and
[services-desktop.conf](../config/services-desktop.conf). The
[shared parser](../apps/init/service_manifest.h) accepts two formats.
Version 2 adds a numeric UID and GID at the end of each version 1 record.
For example, `service compositor notify /bin/window-compositor sessiond 71 71`
starts the native compositor as display after sessiond. The
[stager](../tools/stage_rootfs.py) selects the compositor path, omits netd
without network programs and omits audiod on Wayland. See the
[service map](ARCHITECTURE.md#pid-1-and-the-service-graph) for restart behavior.

## Version 1 and the maintenance console

```text
OK_SERVICE_MANIFEST 1
service console simple /bin/oksh -
```

The first line is mandatory. Version 1 records have exactly five fields separated by one
ASCII space: `service`, a unique name, `simple|notify|oneshot`, an absolute
executable path, and a comma-separated list of dependency names or `-`.
Dependencies can refer forward to later records. Blank lines and full-line
comments starting with `#` are allowed. Every line ends in LF. Names use ASCII
letters, digits, dash and underscore, have at most 31 bytes and cannot equal `-`;
executable paths have at most 95 bytes. At most sixteen services and 4096 total
bytes are accepted. There is no shell evaluation, quoting, argument syntax,
live reload or credential policy in this version.

Unknown directives/modes/dependencies, duplicate names/edges, cycles, NUL,
non-ASCII/control bytes, excess fields and limits refuse the whole graph.
The parser owns its strings; the running graph binds pointers only to committed
storage. Failure publishes neither a partial manifest nor a partial graph.

The loader checks root ownership and write permissions on `/etc` and the
regular manifest, refuses symlinks and checks the read against the metadata.
The native supervisor holds on a bad manifest. Only a missing final file
selects the compiled fallback, `getty` for the login build or `oksh` for
maintenance.

The optional `--service-graph-build` path stages the separately built
[static musl manager](../apps/init/service_manager.c). Its seal binds
the version 1 `config/services.conf` snapshot to the build. The stager
writes that snapshot as `/etc/services.conf` with mode 0644. This manager
reports `config-invalid` on a rejected configuration.

## Desktop services

PID 1 uses the following ready conditions. Simple services need no notify
byte. The serial console runs `/bin/getty` as an independent simple service.

| Service | Program | Readiness | Document |
| --- | --- | --- | --- |
| `devd` | `/bin/devd` | first complete scan with required device policy verified | [DEVICE_MANAGER](DEVICE_MANAGER.md) |
| `seatd` | `/bin/seatd` | `/run/seatd.sock` listening | [SEAT_SESSION](SEAT_SESSION.md) |
| `sessiond` | `/bin/sessiond` | `/run/wayland` made, `/run/sessiond.sock` listening | [SEAT_SESSION](SEAT_SESSION.md) |
| `compositor` | `/bin/window-compositor` (native windows) | seat broker registration acknowledged, before a grant | [WINDOW_COMPOSITOR](WINDOW_COMPOSITOR.md) |
| `audiod` | `/bin/audiod` (native windows) | simple, after sessiond, as user 73 | [Desktop audio](qualification/DESKTOP_AUDIO.md) |
| `admind` | `/bin/admind` | `/run/admin.sock` listening | [ADMIN](ADMIN.md) |
| `timed` | `/bin/timed` | `/run/timed.sock` listening, interrupted synchronization handled | [Time service](time-service.md) |
| `resolved` | `/bin/resolved` | `/run/resolved.sock` listening | [Local resolver](qualification/NATIVE_RESOLVER.md) |
| `compositor` | `/bin/compositor` (Wayland) | lease acquired and first frame presented | [COMPOSITOR](COMPOSITOR.md) |
| `logd` | `/bin/logd` | store open, `/run/logd.sock` listening; optional `/etc/logd.conf` rotation policy | [NATIVE_LOGGING](qualification/NATIVE_LOGGING.md) |
| `setupd` | `/bin/setupd` (native) | simple, with peer checks for each request | [installation and first start](INSTALLING.md) |
| `netd` | `/bin/netd` (static musl) | simple: a DHCP exchange with retransmissions has no bound worth restarting the client for; `/run/netd/state` reports the lease | `config/services-net.conf`, [NET_SERVICES](qualification/NET_SERVICES.md) |

In `config/services-desktop.conf`, devd and seatd can start together.
Sessiond requires both. The compositor runs as user 71 after sessiond.
Sessiond starts the greeter and the session itself. The console must not depend on a service an
operator restarts: `service-ctl restart` restarts dependents, so
`config/services-net.conf` keeps the console independent of netd.

The native console-login product uses the exact `services-login.conf`
inventory with resolved and no netd. A console-only `rootfs-desktop`
starts from the same manifest. With network programs staged,
`tools/stage_rootfs.py` adds an independent netd service there.

`tools/setup_image.py` adds setupd to the live and installed service
graphs. The ordinary desktop graph omits it.
On a freshly installed desktop, automatic netd startup waits for publication
of the first ordinary account and removal of the offline marker. Choosing
Skip network leaves that marker in place. Explicit netd commands still run,
and a request on `/run/netd.sock` ends the wait until the next start.
**Save network** in Settings applies a persistent policy and clears the
offline marker.

[PID1](native-init.md#maintenance-console-and-service-supervision) waits for
exits and descriptor events between graph actions. The single-client servers
`logd`, `timed` and `resolved` wait indefinitely on their listeners when free.
While an SNTP child runs, timed checks for exit every 200 ms when free.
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
from the first DHCP attempt through address checks, retry waits,
reacquisition, renewal and static operation. A root peer can send OKN1 DHCP or OKN1 FIXED
ADDRESS/PREFIX GATEWAY with LF. A dash omits the gateway. The prefix is
1–30 and the addresses must be distinct usable hosts on the same subnet.
The peer must stay connected for the reply. A request has 250 ms after
accept. EOF, an expired request or a short acknowledgement leaves the
current profile and any acquisition intact. A full OKN1 OK admits the
new profile, closes the old DHCP transport and interrupts acquisition
without waiting for a lease timeout. When switching to DHCP the state
reports method none and applied no during acquisition. Check /run/netd/state
for the applied address. Temporary DHCP uses the image fallback while
keeping the saved IPv6 and DNS settings. Replacing /etc/net.user or
restarting netd restores the saved address policy. The service watches
policy replacement and tries to subscribe to link, address and route
changes. Without all required watches it probes every second. See
[Idle wakeups](qualification/IDLE_WAKEUPS.md) for the reconciliation
interval and the ABI 108 limitations.

Lease information goes to /run/netd/lease.conf. The active resolv.conf
in that directory initially points there. A root peer can send resolved
OKR1 DNS followed by one unicast IPv4 address or auto and LF. The service
switches the link atomically between manual.conf and lease.conf and
answers OKR1 OK or OKR1 ERROR. When manual DNS is already active, replacing
manual.conf alone commits a change. A request whose peer is already gone
at dispatch leaves the selection intact. Renewal leaves manual DNS in effect.
Replacing /etc/net.user makes netd point the link at lease.conf again.
The image's /etc/resolv.conf follows the active link. The hosts lookup
protocol remains local.

The graph holds sixteen services (`SG_CAPACITY`, one bit each in the 16-bit
dependency masks). A notify service has 30 s from its launch to its readiness
byte (`SG_READY_MS`). A byte observed at the deadline times out and PID1
stops and restarts the service. PID1 discards late readiness during
retirement. The registered Wayland compositor sends `W` every five seconds while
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
