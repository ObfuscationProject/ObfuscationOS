# Native ordinary init

## Changing the first administrator password

Sign out of the console shell with `exit`. At the next fresh `Login:` prompt,
enter `:passwd`, then the administrator account name and current password.
After authentication, enter and repeat the new password. Passwords are not
echoed. The account name, UID/GID 0 and `/root` stay the same; the new verifier
uses fresh trusted entropy and the existing PBKDF2-HMAC-SHA-256 policy. This
entry runs in login on the session's pts before any shell starts.

Rotation is available only for an active account with no recovery transaction.
Finish ordinary activation or authenticated recovery before selecting it.
Wrong current credentials retain the existing KDF cost and one-second monotonic
retry delay. Mismatching, empty or oversized new passwords cause another prompt
without starting a store transaction.

The writer creates a private `.accounts.tmp` file, checks its final size and
metadata, syncs and closes it, then
renames it to `.accounts.next` and syncs `/etc`. Under the account lock, the next writer
discards a protected leftover draft even if all its bytes reached disk.
Only a rename from `.accounts.next` replaces `accounts.db`. An interrupted
save may require the new password on the next sign-in. Recovery authenticates
a complete active staging record for the same account before publishing it.
Partial, malformed or conflicting staging keeps login closed and is never
automatically discarded. A failed save does not promise the old password is
still selected. The desktop image also provides [Settings and the
`passwd` command](ADMIN.md) through `admind`.

## Persistent console login profile

The login profile is the ordinary native PID1 with `/bin/getty` as its
`console` service (`service console simple /bin/getty - 0 0` in
`config/services-login.conf`, and the compiled fallback of the login PID1,
`init-login.elf`, when the leaf manifest is missing), plus the unwrapped getty
and login executables. Malformed or unsafe manifests still hold PID1. Login
needs a journalled ext4 root: enrollment and password changes are published
with the kernel's persistent sync, which only an ordered-data journalled mount
provides.

Console login is on by default for the product image (see the pts pair limit
under "getty, login and the pts" below for the availability risk this
carries). The graphical release always runs getty on the console and its
drivers-only boot archive has no console service. For the separate native
images, `native_console_login` chooses where login runs.

| Value | Login runs on | Everything else |
|---|---|---|
| unset (default, shown as `auto`) | the journalled product image (`rootfs-ext4-journalled`, `rootfs.login.ext4-journalled.img`), packed from its own tree `build/<arch>/<mode>/rootfs-login` | the native full and rescue trees and their simplefs, plain ext4 and rescue archive images keep the maintenance `service console simple /bin/oksh -`; with startup acceptance (`native_init_acceptance`, `native_vm_acceptance`, `native_udp_probe`, which `qemu-distro --require-native` selects) or a managed/service-graph PID1, the journalled image keeps it too |
| `y` | every tree and image | startup acceptance and alternative PID1s are refused, and `qemu-distro` accepts only `--fs=ext4-journalled --interactive` |
| `n` | nothing | the journalled image is the maintenance `rootfs.ext4-journalled.img` |

xmake reserves the word `auto`: leave the option out, or reconfigure with `-c`
without it, to return to the default (`--native_console_login=auto` is
refused by xmake itself). Tasks that reconfigure the project pass an explicit
`y` or `n` through; `distro-test` boots its acceptance images with `n`.

### getty, login and the pts

getty holds the console lease; login and the shell run on a pseudo-terminal:

1. PID1 starts getty as the `console` service and gives it the lease. getty
   never makes the console its controlling terminal and leaves the console's
   raw-compatible termios (ICRNL only) alone.
2. getty opens `/dev/ptmx` (`O_NOCTTY`, close-on-exec, nonblocking), unlocks
   the slave and sets its window to 24x80. It forks a child that resets the
   signals to their defaults, calls `setsid`, opens `/dev/pts/N`, which makes
   that pts its controlling terminal, duplicates it onto descriptors 0-2 and
   executes `/bin/login` with only `TERM` and `OK_CONSOLE_EPOCH` in its
   environment.
3. getty relays console input to the master and master output to the console,
   with `poll` (100 ms ticks) and `waitpid(WNOHANG)`. While the master is
   full it stops reading the console. The child check also catches a shell
   exit when a descendant keeps the slave open. The pts line discipline
   echoes, edits lines and turns ^C, ^\ and ^Z into signals for the
   foreground group.
4. login accepts only this session: descriptors 0-2 are one read-write pts
   description that it leads (`tcgetsid(0)` and the foreground group are
   login's own), owned by root with no access beyond 0620. Its parent is
   getty. Account names are echoed by the line discipline; passwords are read
   with ECHO cleared, and the terminal attributes are restored on every path.
   Each prompt first discards earlier input with `tcflush(TCIFLUSH)`. login
   ignores SIGINT, SIGQUIT and the job-control stops so that a key cannot cut
   an account transaction short, and keeps SIGHUP at its default.
5. For an ordinary account login gives the pts to the user (`fchown`, mode
   0620) before the credentials drop, then checks the session again as that
   user. login executes `/bin/oksh` with SIGHUP at its default. It sets
   `HOME`, `USER` and `LOGNAME` from the authenticated account, adds
   `PATH=/bin:/usr/pkg/bin`, `TERM=vt100`, `LANG=C.UTF-8`, `EDITOR=vim`, `VISUAL=vim` and the lease
   epoch. Only the epoch stays behind when oksh runs a program. In images
   with the musl userland, run `sh -i` at the console for interactive ash.
6. The session ends when login or the shell exits, when the slave's last
   descriptor closes (the master reads EIO or polls POLLHUP), or when the lease
   is revoked (the console polls POLLERR|POLLHUP). getty writes out what is left
   on the master, closes it, which hangs up the session (SIGHUP and SIGCONT to
   its leader), gives the session 3 s to exit before SIGKILL, reaps it and
   exits 0. PID1 then starts the `console` service again under a new lease
   epoch, after its usual restart back-off.

getty writes one line per session event to the console, each with a single
write and on a line of its own:

| Line | Meaning |
|---|---|
| `GETTY event=open pts=<n> pid=<pid>` | login runs on `/dev/pts/<n>` as `<pid>` |
| `GETTY event=close pts=<n> pid=<pid> status=<wait status> reason=<exit\|hangup\|revoked>` | the session ended; `status` is the raw wait status in decimal (`-1` if none was available) |
| `GETTY event=error stage=<stage> errno=<n>` | setup failed (`arguments`, `open`, `fork`) and getty exits 1, or the child failed before login ran (`signals`, `master`, `setsid`, `open`, `ctty`, `dup`, `close`, `exec`) and exits 127 |

`reason=exit` means getty reaped login first, `hangup` that the slave closed
first; a logout can report either.

The hangup reaches only the session leader and, when the leader exits, the
foreground group. As on Linux, a process that keeps running in another group
of the session is not signalled by the kernel and keeps its descriptors on the
old slave, and the kernel frees a pts pair only when both of its sides are
closed. The kernel has 8 pairs (`OK_PTS_CAPACITY`) rather than Linux's
thousands. The login shell therefore hangs up its own jobs when it exits:
oksh, as the leader of the pts session, sends SIGHUP and SIGCONT to every job
still in its table, running or stopped, like a ksh login shell
(`apps/oksh/README.md`). That covers jobs left with `&` at logout, and the
login lane checks that a running one is gone and its pair reused. It does not
cover processes the shell no longer tracks, such as a background job of a
nested `oksh -c`, or a process that ignores SIGHUP: any account, ordinary
users included, can keep such processes and their pairs past logout, and
each `/dev/ptmx` such a process opens (mode 0666) holds one more pair. Once all
8 are held getty reports `GETTY event=error stage=open errno=11` (`EAGAIN`) and
exits 1, and PID1 restarts it after its back-off until a pair is free again;
nobody, root included, can log in on the console until those processes exit,
and there is no other login path, so in practice that means a reboot. getty
does not signal the rest of the session (the kernel offers no way to name its
members), so with console login on by default this remains a denial-of-service
risk on the product image; closing it needs the kernel to hang up the whole
session or to provide more pairs. Hosted tests in
`tests/tools/test_native_getty.py`, `test_native_login_main.py` and
`test_native_login_input.py` model these paths over substituted system calls;
`scripts/test_getty_login.py` drives the real guest over serial
(`xmake getty-login-test`, below).

Configure the selected architecture/mode SDK, compiler toolchain and explicit
Linux journal-activation image with its SHA-256, then run:

```sh
xmake -y -b distro_image
xmake qemu-distro --fs=ext4-journalled --interactive --qemu=/usr/bin/qemu-system-x86_64
```

`xmake getty-login-test [--out=DIR]` runs the login lane for the configured
profile: it builds the kernel, the login tree and the product image, packs a
lane disk from the same login root with a test helper added, and drives
first-boot enrollment, job control on the pts (`^C`, `^Z`, `jobs`, `fg`, `&`),
logout and getty's restart, a wrong and a right password, an ordinary account
and a second boot over serial. It needs the Linux activation image, so CI does
not run it; `docs/qualification/GETTY_LOGIN.md` has its results.

The console profile uses `rootfs.login.ext4-journalled.img` and reuses that disk
so subsequent runs retain the account. Before each launch, it requires complete
activation evidence and reads the actual disk to match `/init`, `/bin/getty`,
`/bin/login`, `/bin/oksh` and `/etc/services.conf` to the selected build,
including protected path metadata. Disks from the profile that ran login
directly on the console are refused: their product and service configuration
differ. A maintenance disk, incomplete publication or changed product
holds closed; select a fresh output or explicitly migrate the existing disk.
Journalled image creation refuses an existing image or evidence sidecar. First boot shows
`ObfuscationOS`, asks for the first administrator's name and password, and opens
the shell only after persistent publication. Later boots authenticate that same
account. Missing trusted entropy or persistent-sync support refuses enrollment.
The image never contains an initial password. This is native console login;
the isolated graphical greeter and complete desktop session remain M8/M9 work.
Closing QEMU is host retirement and does not establish clean shutdown.

Before getty, login ran directly on the console as the `console` service (ABI
69). That product passed separate x86_64 Debug and Release
same-disk two-boot qualification through the actual xmake task, including hidden
input, wrong-password retry, `/root` shell entry and logout/relogin. Independent
readers bind original compile/dependency/link, serial input and PBKDF2/disk
metadata. Initial image admission plus eight malformed/stale-image controls
pass. Targeted init/login compile coverage has twenty positive rows; its original
aggregate run retains a top-level Lua diagnostic failure. The final option
callback has five actual exact rejection controls plus an unchanged-input
successor build join. Receipts are workspace
`build/qualification/native-console-login-product-{debug,release}-v2/`,
`native-console-login-product-prep-v1/`, `native-console-login-product-cross-v1/`
and `native-console-login-guard-successor-v2/`.

## Maintenance console and service supervision

The ordinary rootfs installs the native `app-init` product as `/init` on all ten
profiles. PID1 supervises a bounded service graph selected by `/etc/services.conf`.
The packaged default is `service console simple /bin/oksh -`. Missing leaf
configuration selects that same default; unsafe or malformed configuration
retains PID1 in a diagnostic hold without launching the service. The native
metadata adapter checks the fields supported by native stat. Device identity
and timestamp mutation checks require a future native stat contract.

Each service has its own child identity, generation, exec channel and restart
state. Failed pipe/fork allocation and exited services use the shared
50/100/200 ms retry burst and 2 second
cooldown. Stable operation resets the burst. A CLOEXEC error pipe frames one
native integer errno. `simple-ready` records conventional exec-channel closure
after a WNOHANG reap check; an actual prompt/command response establishes user
entry independently. Events are complete `NATIVE_PID1` lines and use bounded
64-bit formatting on 32-bit profiles. The single-console configuration retains
the `direct-child-v1` event profile; other graphs use `dependency-graph-v1`.

The shared graph admits `simple`, `notify` and `oneshot` services. A notify
service writes one `R` byte to `OK_SERVICE_READY_FD`. The fork child moves a
writer above descriptor 31 into the range 3 through 31 and closes the original.
PID1 checks the clock after reading. A byte observed at or beyond 30 seconds
counts as a startup timeout. Only the registered compositor waiting for
ENABLE can renew that deadline. It sends `W` every five seconds, including
during a rescue hold, and on grant retirement. Its first completed
presentation allows it to send `R`. PID1 ignores late readiness during
retirement. After reading `R`, including a combined `WR`, PID1 rechecks
that generation with a nonblocking `waitpid` even after a full reap batch.
A waitable exit consumes the status and discards the byte. The deadline
applies through this check. A oneshot becomes ready only after a successful exit. Dependents launch after their dependencies are ready.

Startup failure, timeout and dependency loss retire the affected generation.
PID1 attempts TERM, allows 1,500 ms, then retries KILL at 500 ms intervals
until reap. A blocked recipient can refuse a caught TERM. PID1 records
refusals and transient delivery errors and continues escalation. A delayed
exit keeps its PID and blocks replacement while independent services continue.
Launch counts use 64 bits. The adopted-exit counter saturates without
interrupting collection. Native termination requires an SDK with
`native_termination_profile=bootcpu-positive-pid-probe-term-kill-deferred-v1`;
the module ABI number alone does not establish this service.

PID1 waits for child exits, exec and notify pipes, and control traffic,
including shutdown requests. It sets a timeout only for the earliest pending
action. This includes startup, a restart whose dependencies are ready, TERM
or KILL escalation, client expiry, orphan signals and the overall shutdown
deadline. A blocked dependent contributes no restart timer. A full control
table leaves the listener out of the wait until a slot opens.

Before launching services, PID1 opens one native child event descriptor
(`OK_SYS_CHILD_EVENTS`, syscall 1036, version 1 in UAPI 0.23.0). The kernel omits it
from fork children. PID1 polls it for `POLLIN` alongside the pipes and
control sockets in one call. An exit between collection and poll remains
visible until collected. Stops and continues do not report an exit.
PID1 collects up to eight exits with `waitpid(-1, ..., WNOHANG)` per batch.
After a full batch it checks each remaining service PID with a nonblocking
wait before publishing live readiness. This lets control requests, startup
and signal escalation make progress during sustained adopted-child exits.
The child state stays unknown and the next collection runs without sleeping.
PID1 samples the monotonic clock on each reap and uses that time for the
graph even if the final exec pipe drain crosses a service deadline. The
absolute shutdown budget still uses the current clock.

An interrupt returns PID1 to collection. On poll pressure (`ENOMEM` or
`EAGAIN`), PID1 uses `nanosleep` for at most 50 ms, capped by the time
remaining until the earliest deadline, then collects again. Temporary control
accept failures, including interrupted calls, resource shortages and aborted
connections, delay the next accept by 50 ms. Existing clients remain eligible.
An empty queue returns to the normal poll wait.

Debug and Release both default to production supervision. Configure
`--native_init_acceptance=y` to run the retained native acceptance before the
manager starts. Existing `native_udp_probe` and `native_vm_acceptance` also
explicitly select those checks. `qemu-distro --require-native` selects the init
acceptance option before rebuilding; `distro-test` and `qualify_workstation.py`
select it for their Debug native gates. An external image must contain the
acceptance itself. `test_persistent_ext4.py --require-native` requires it from
an explicitly selected image, independently of its compiler mode.

The native poll and cumulative musl descriptor probes fill a nonblocking
pipe in 4 KiB atomic writes until `EAGAIN`, up to 64 KiB, then drain the
measured capacity. The native check frees 100 bytes at a time to compare
atomic refusal with partial scalar and vector writes.

Run hosted controls with `xmake native-init-model-test --out=NEW_DIRECTORY
--host-cc=/usr/bin/cc`. Hosted controls do not execute native processes.
Native acceptance must boot the packaged ELF, exit a shell, observe its matched
reap/relaunch and execute commands in the next shell. Text saved by Notes can
then be reopened to check continuity within that same boot.

`tools/qualify_native_service_graph.py` builds an explicitly selected SDK-only
consumer and runs native blocked-child TERM/KILL and self-KILL, oneshot/notify
startup, provider crash, dependent retirement, generation replacement and an
independent missing executable. Its test-only manifest stays in that retained
consumer; the packaged default remains the console. The qualifier preserves
actual guest evidence separately from hosted graph/channel tests and Kernel
boot diagnostics.

With `--native-adoption`, the qualifier also starts a oneshot native parent
which leaves live and completed descendants. PID1 adopts both and reaps their
distinct exit values 23 and 31; the live child observes `getppid()==1`. This
requires `native_init_profile=designated-pid1-native-linux-adoption-v2`. The
kernel rebinds live lineage on normal exit, native fatal termination and checked
administrative termination. Already-zombie Linux orphan notification/autoreap
policy remains outside this bounded adoption contract.

`--shell-acceptance` adds the native shell fixture to the same SDK-only consumer:
a 12,289-byte four-stage stream, ordered redirections, quoting, status/error
handling and twenty repeated pipelines. Current x86_64 Debug and Release guests
pass both optional lanes. Their exact results and stricter independent serial
readbacks are under workspace `build/qualification/native-m7-adoption-debug-v2/`,
`native-m7-adoption-release-v1/` and
`native-m7-adoption-independent-v1/{debug,release}/`. Post-retirement read-only
fsck exits zero for both. Host retirement after shell sync does not qualify
synchronized shutdown or physical durability.

Complete service shutdown policy and synchronized poweroff remain pending
mechanisms. Accounts/login, device/network/resolver,
logging, time and mount services also remain M7 work. The sealed musl
PID1/service-graph replacement paths retain their separate Linux-personality
mechanisms and admission. This native increment does not complete M7 or M0-M12.

Bounded native control is enabled by default; `--native_init_control=n` disables
the endpoint. The ordinary application set
includes `service-ctl status [SERVICE]`, plus start, stop and restart with a service name.
Without an enabled PID1 endpoint the CLI reports a connection error.

The endpoint is `/run/init.sock`, in the root-owned RAM `/run` mounted by the
distribution. PID1 checks that `/run` is a directory owned by root without group
or world write permission, and refuses every existing endpoint name, including
symlinks. It does not unlink names on setup failure. The socket permits public
status queries; mutation requires the effective UID captured by server-side
`SO_PEERCRED` to be zero. The CLI authenticates server PID 1 and UID 0 through
`SO_PEERCRED` before sending a request. A requested UID or PID in text is never
an authentication input.

Each connection carries one ASCII line: `OK_INIT_CONTROL 1 STATUS`, optionally
followed by a service name, or START, STOP or RESTART followed by a name under the same prefix, terminated by
LF. Names contain 1–31 letters, digits, underscores or hyphens. Requests are
smaller than 96 bytes. Full status can list sixteen services, and all
responses are at most 4,096 bytes. Replies start with
`OK_INIT_CONTROL 1 STATUS`, `ACCEPTED` or `ERROR`, contain explicit fields, and
end with an `END` line and connection EOF. The CLI validates complete response
syntax before printing it. An error response gives the CLI a nonzero exit code.
The server dispatches at the first buffered LF frame and closes after replying.
Extra bytes in that same received buffer are rejected. Later bytes cannot cancel
an already dispatched request, and no second request is processed.

STOP accepts a waiting, starting or ready service. It retires dependents
and keeps the named service stopped after reap. START accepts only a
stopped service and returns it to dependency checks with a fresh failure
budget. Both require UID zero, reject shutdown and return the old identity
in ACCEPTED. Keep the connection open for the reply. PID 1 discards
a buffered START or STOP if it observes EOF, a suffix or an expired
deadline before dispatch. Use STATUS to check the transition. Task
Manager also follows [admind's desktop policy](ADMIN.md#desktop-controls).

An accepted restart reports the old PID and generation. It withdraws readiness
transitively, retires dependents before their provider, and reuses the graph's
existing TERM/KILL, exact reap and crash backoff. Acceptance does not imply that
the replacement is ready; a later status query establishes its new generation.
Unknown, unauthorized and busy requests do not mutate the graph. Completed
oneshots can also be restarted. The bounded quiescence operation below stops
services; synchronized shutdown remains outside this protocol.

PID1 processes at most two control clients per actor iteration. Each has a fixed
one-second deadline measured immediately after its own accept. PID1 reads the
monotonic clock after receiving bytes and discards a request that reaches
its deadline before dispatch. Fragments never extend the budget. The CLI
checks its own one-second deadline through receipt of EOF. Sockets are
nonblocking and CLOEXEC. Writes suppress SIGPIPE, and no received ancillary
descriptors are admitted. A socket error expires just that client before
the next receive.
Fork children explicitly close all control descriptors before exec.
A setup failure or a permanently invalid listener disables control while service
supervision continues. Deadline exhaustion is reported as `EAGAIN` by the CLI.

`python3 -B -m unittest discover -s tests/tools -p test_native_control.py` runs
hosted protocol, authorization, dependency retirement, malformed response,
partial-I/O, descriptor and deadline fault controls against the actual server,
client and CLI sources. `OK_TEST_KERNEL_SDK` can select an explicit exported SDK
for its UAPI headers. These controls do not execute the native ABI. The separate
`tests/native/native_control_fixture.lua` target builds
`native-init-control-probe`; a retained consumer may stage it explicitly and run
it after the service graph reaches generation two. It invokes the packaged CLI
and verifies new provider/dependent identities. Its `denied` mode requires an
actual nonroot process and checks public status plus unchanged denied mutation.
Without `--native-credentials`, the root probe orchestrates that child through
the separately pinned static-musl `tests/musl/native_control_drop.c` helper,
staged as `/bin/native-control-drop`. It drops real, effective and saved UID/GID
to 1000 using the Linux personality, then execs the native probe. The later
native credential lane uses `tests/native/native_control_drop.c` instead, with
no Linux helper. The root probe also exercises malformed and fragmented requests,
disconnects and an activity-independent server deadline, then holds an
incomplete client during replacement. The native graph children check all
nonstandard descriptors at entry. The fixture emits acceptance records only
when run; its source is not guest evidence.

The corrected earlier control fixture passes actual x86_64 Debug and Release
SDK-only guests, alongside the original service graph, orphan adoption and shell
lists. The Linux bridge proves real/effective/saved IDs 1000 before native exec;
the native denied client checks public status and unchanged provider/dependent
generations. Root CLI restart replaces both generation 2 children with distinct
generation 3 PIDs, respecting dependent-first TERM/reap and provider-first
readiness. Entry fd scans find no unexpected inherited control descriptors.
Malformed, fragmented and disconnected clients are covered. A fixed monotonic
1200ms bound observes EOF at 1015/1014 ms despite activity at 607 ms; this rejects
the sliding timeout that the initial fixture could have accepted. A later
interactive shell pipeline succeeds, and both host-retired disks pass read-only
fsck. These are not synchronized guest shutdown or physical durability results.

Evidence is under workspace `build/qualification/native-m7-control-{debug,release}-v2/`
and `native-m7-control-readback-v3/{debug,release}/`. The original v1 guests remain
failed because their unknown-target test accidentally selected the configured
`missing` service. The initial reader's missing import closure is also retained.
`native-init-control-cross-v1/` and its separate readback qualify 120 freestanding
objects: six enabled implementation/fixture units on ten profiles with Debug
and Release flags. That matrix is compile-only; native control guest execution
is presently x86_64. All thirteen complete M0-M12 milestone gates remain open.

## Native service quiescence

`service-ctl state` reports the lifecycle phase independently of service status.
`service-ctl quiesce` requires peer effective UID 0 and starts a fixed 34,000 ms
retirement deadline. Repeated requests return the original start and deadline;
activity and EINTR never extend it. New launches and restarts are rejected.
PID1 withdraws readiness and stops dependents before their providers. Each
TERM attempt starts a 1,500 ms grace period. KILL attempts are 500 ms apart.
PID1 checks the original deadline before each signal. Retries consume the
same budget as the sixteen service retirements and the orphan drain.

The version 1 `STATE` reply contains `phase=running|quiescing|quiesced`,
`graph=running|stopping|stopped`, `children=unknown|live|empty`, `started_ms` and
`deadline_ms`, followed by `END`. The version 1 `QUIESCE` acknowledgement contains
`accepted=1` and the same timestamps, followed by `END`. The client authenticates
PID1/root and validates complete replies. STATE is public; unauthorized QUIESCE
cannot change the lifecycle.

A stopped graph alone is insufficient: an adopted child may still be live.
Only a fresh `waitpid(-1, WNOHANG)` collection reporting `ECHILD` after the graph
boundary admits `quiesced`; a zero return still means live children. PID1 emits
`quiesce-started`, `graph-stopped` and `quiesced` lifecycle records. Successful
quiescence preserves PID1 and its control endpoint. A retirement, wait or fixed
deadline failure enters the existing fatal-hold path and closes the endpoint.

The actual x86_64 Debug and Release SDK-only guests pass public nonroot STATE,
denied nonroot QUIESCE, root CLI acknowledgement, duplicate deadline identity,
busy restart and dependent-before-provider retirement. A native observer is
adopted by PID1 and remains live through twenty post-graph state observations;
completion remains blocked until its actual exit 37 is reaped. The reader checks
the raw wait status 9472 and causal ordering before the sole completion record,
then observes another second without launches. The same guests retain native
credential/control/adoption, shell lists and a later pipeline before quiescence.
Both host-retired disks pass independent read-only fsck. No shell command runs
after quiescence. No sync, device FLUSH or platform power action is supplied by
this operation, and these results are not synchronized shutdown evidence.

Evidence is under workspace `build/qualification/native-quiesce-host-v2/`,
`native-quiesce-os-compile-v1/`, `native-quiesce-guest-{debug,release}-v2/` and
`native-quiesce-guest-readback-v2/{debug,release}/`. The hosted controls cover
protocol authorization, child collection, fixed deadlines and interrupted I/O.
The initial five-unit matrix contains 100 actual objects across ten profiles and
Debug/Release; it is compile-only coverage. The later probe-only twenty-row
compile and `canonical-v2-coverage-join.json` in
`native-quiesce-probe-compile-v2/` join unchanged eighty production objects to
twenty revised probes; all original hundred objects and dependency records
remain unchanged. Both original v1 guests passed and
remain retained. The v2 guest fixtures also admit a transient initial unknown
child observation and one exact shell prompt prefix on the CLI acknowledgement,
while requiring exact END framing and strict live-child observations after the
graph stops. Full M7 and all thirteen complete milestone gates remain open.

## Native power policy

`service-ctl halt`, `service-ctl reboot` and `service-ctl poweroff` send
the version 1 `HALT`, `REBOOT` and `POWEROFF` control requests. PID1 checks
that the peer's effective UID is 0 before calling `ok_power_prepare` for
the selected action. A refused or unsupported PREPARE leaves the running
service graph and lifecycle unchanged. An `accepted=1` reply reports the
start and deadline. Only the terminal report can confirm a clean shutdown.
The private positive token never enters a reply.

All three power actions use one lifecycle. After PREPARE succeeds, PID1
reads the monotonic clock again. That reading starts the 34,000 ms
deadline for reverse dependency retirement, child collection and descriptor
closure. A failed or backward reading or an overflowing deadline leaves
the graph running. Repeating PREPARE for that action returns the same token.
Once retirement starts, same-action repeats retain the selected action,
token, start and deadline. A different power request returns busy and
cannot replace the reservation. A prior service-only QUIESCE cannot
be upgraded to a power action.

With control enabled, PID1 opens `/proc` before launching services so a full
open-file table cannot block shutdown. Fork children close the descriptor.
If children remain after the graph stops, PID1 rewinds the directory for
each sweep, reopening it when necessary. Each `getdents64` page resumes
after the last PID named even if earlier processes have disappeared.
Each sweep ends at EOF or after as many positive PIDs across all pages as
the SDK process table holds. This lets escalation proceed even when new
PIDs keep appearing. PID1 signals only PIDs above 1. Opening `/proc/PID/status`
can fail for live processes when other descriptors pin all the nodes.
The kernel rejects signals to kernel processes and tolerates departed targets.

PID1 sends TERM on the first sweep, waits 1,500 ms from the end of that
sweep, then sends KILL on fresh sweeps spaced 500 ms apart as needed.
A scan error before any signal attempt retries after 50 ms. Once PID1
has attempted a signal, a later scan error ends that pass and starts
the usual grace period. PID1 checks the original
shutdown deadline during enumeration and before signalling. It can drain
a full process table without creating a process or scanning unused PIDs.

Only a fresh ECHILD permits power commit. PID1 checks the closure of every
exec/ready channel, the child and directory descriptors and all control sockets,
then calls `ok_power_commit` with the exact PREPARE token.
A queued COMMIT parks PID1. Subsequent actor steps cannot restart services
or repeat the call. A missed deadline, a failed close or a failed COMMIT
leaves PID1 in fatal hold. Temporary poll pressure and directory scan errors
can retry within the original budget.
Ordinary QUIESCE retains its existing service-only behavior and open control
endpoint. The kernel owns the final platform action and interrupt-disabled
terminal fallback if a qualified reset fails.

HALT, REBOOT and POWEROFF require a selected terminal backend and every
owner's admission. PREPARE tries the network gate on PID 1's CPU and
holds it across the TCP owner and capability checks. Contention can
return `EBUSY` with services still running. For power requests only,
the client retries a complete `code=busy` reply on a fresh authenticated
connection after 10 ms. All attempts share the original one-second client
deadline. A lost reply does not trigger this retry.

COMMIT drains accepted transmissions under the network gate on the
committing CPU. CPU 0 checks the final
inventory, retires interrupts and producers and seals storage. Failed
stages and their dependents count as abandoned. On failure the kernel
reports `OK_SHUTDOWN clean=0 failed=...` and dispatches the requested
action once. Dropped software frames and transmissions still held by
a healthy NIC at the drain bound count as abandoned frames. Storage can
still seal once the NIC acknowledges reset.

Storage qualifies the original durable root or recovery `/target`, or the
published raw recovery disk. PREPARE refuses the mounted-metadata root
because borrowed children prevent detachment. A busy block or entropy gate
also refuses admission without waiting. Seal detaches `/run`, freezes the
durable writer in place and resets the original disk. Raw recovery requires
a checked flush of dirty data before IRQ closure and refuses new dirt at
seal. An archive root alone cannot qualify.

The public power wrapper uses the existing UAPI and a matching exported SDK.
Hosted controls in `test_native_halt.py` exercise both actions through the
actual server/client/CLI and PID1 actor with deterministic syscall failures.
The separate `test_native_shutdown_storage.py` includes the actual OS storage
callbacks with hosted provider/VFS/transport seams and real exported SDK
status, ticket and barrier types. These controls establish OS policy and
ordering; they do not establish provider hardware execution or guest reset.

Native reboot qualification must use a fresh private journalled disk and
ordinary Debug and Release guests. Required observations are a unique
persisted marker, authenticated reboot, original clean seal, actual guest
reset and a second boot in the same QEMU process on the same disk. That boot
must authenticate the retained account and read the marker without host
repair. A later clean HALT and read-only filesystem inspection are separate
observations. QEMU debug-exit, host reset/quit and terminal hold do not count
as guest reboot. Physical-machine and manual desktop acceptance remain deferred.

## Native service identities

The native SDK capability
`native_credentials_profile=bootcpu-single-live-thread-real-effective-saved-v1`
provides `setuid`, `setgid`, `setreuid`, `setregid`, `setresuid`, `getresuid`,
`setresgid` and `getresgid`. Each credential setter requires a process with
exactly one live thread; supplementary groups, thread-group setxid and sessions
are outside this contract. The SDK ABI/UAPI version alone does not identify this
additive capability.

Version 1 manifests retain their implicit UID/GID 0. Version 2 adds canonical
decimal IDs, excluding the unchanged-ID sentinel:

```
OK_SERVICE_MANIFEST 2
service worker simple /bin/worker - 1000 1000
```

Only the fork child changes identity. After closing supervisor descriptors, it
sets real/effective/saved GID, then UID, reads back all six IDs and execs only
after exact agreement. A syscall failure or mismatch reports errno through the
existing exec channel and exits 127. The static-musl manager rejects version 2
instead of silently running a configured nonroot service as root. This is
numeric service identity policy; it does not authenticate a login or establish
a terminal session.

`--native-credentials --native-control --native-adoption --shell-acceptance
--shell-lists` qualifies a retained version 2 manifest and native-only helper.
Fresh x86_64 Debug and Release guests verify UID/GID 1000 service launch, denied
privilege regain, reversible saved-root changes, high unsigned IDs, pair setters,
failure atomicity, permanent drop, file permission denial and failed/successful
exec semantics. Control, adoption and the shell regressions also pass. Separate
readback binds the service's launch, identity record, successful reap and
oneshot readiness to the same PID; both host-retired disks pass read-only fsck.

The current receipts are workspace
`build/qualification/native-credentials-guest-{debug,release}-v2/` and
`native-credentials-guest-readback-v2/{debug,release}/`. The first Release guest
remains failed because an exec fixture record was attached to the shell prompt;
the successor prefixes fixture records with LF and waits for identity-service
completion before control testing. The first Debug guest passed separately.
These results do not establish authentication, TTY ownership or clean shutdown.

## Pending login and synchronized shutdown

The selected login policy is a local account database with password verification
and interactive first-boot creation of an administrator account. While waiting
at each first-account prompt, login checks the store under the account lock
after one second without a complete line. If graphical enrolment has finished,
login clears the form and exits so the console service restarts at login.
No default
password or build-time account import is selected. The `app-login` target implements the selected flow. The explicit console
profile packages it as the ordinary service; the maintenance default remains
separate until the general journalled-root default is qualified. Numeric service identities and quiescence alone do not
establish login sessions.

The kernel now protects actual serial-console input with a scheduler-owned
bounded lease. Input defaults closed. Only the original PID1 manager can claim
and revoke kernel-issued epochs; a claimed child and its later forks retain
membership across exec. Leader death retires the whole epoch before completion
becomes observable. Native/Linux read/readv, poll and blocked retries use the
same authority; stale requests cannot consume a later epoch. UART intake remains
without echo. Hosted production/model, sanitizer and standalone twenty-row SDK
checks pass. Actual x86_64 Debug/Release archive-only guests also pass unrelated
root and old-descendant input/control denial while new input is buffered,
revocation of blocked read/readv/poll, fresh-epoch input and exact adopted-child
reaps. Separate source/product/serial readers pass. The ordinary PID1
console fork blocks on a pipe until its parent registers ownership, claims input
and sends a complete epoch frame. If the child dies before the claim or
during that write, PID1 retires the generation without publishing readiness
and reaps it before restarting. Unrelated services receive no lease.

First-boot persistence should use one protected versioned account database with
explicit unconfigured, pending and active states. A missing or malformed database
must not reopen enrollment. Account/home admission needs a trusted writable
journalled-root contract, root-authorized creation with exact initial nonroot
ownership where needed, protected database packaging and crash/restart proof.
The current mounted provider does not implement general chown; current disk
policy gives /home root-owned0700. RAM-root fsync success is not account durability.
The initial administrator policy fixes UID/GID 0 and `/root`; ordinary-user home
ownership is a later policy. Packaging seeds only an explicit unconfigured
`/etc/accounts.db` as root:root0600 and `/root` as root:root0700; both ext4
normalizers preserve that policy, refuse protected-path symlinks and refuse
preconfigured account imports. Host staging, actual image metadata/content and
read-only fsck checks pass. This does not establish native enrollment durability.
Bounded password and account-format code now exists:
PBKDF2-HMAC-SHA-256 with 600,000 rounds, 16-byte salts, 32-byte verifiers and no
default password. Published vectors, an independent Python hashlib oracle and
hosted UBSan checks pass. Format version 1 strictly admits one administrator and
the unconfigured/pending/active states; malformed or unsupported bytes do not
reset state. Independent crypto/parser review found no defect; a separate
ASan/UBSan roundtrip and failure-atomicity harness passed 155,552 cases. The
pure policy library also passes all twenty architecture/mode compile rows and
an independent original-object/dependency/archive reader. These remain separate
from native account authentication.

The internal store validates root-owned directory descriptors, a single-link
0600 database and a 0700 `/root`, refusing symlinks. Inspection, including
console enrollment checks and staged reads, does no persistent sync.
Console enrollment checks for a competing first account after the name
and each password answer, before validating the input. It checks again
after derivation and revalidates the predecessor under the commit lock.
After authentication, a login using a published administrator record
rechecks it under lock and syncs the database and its directory. This
completes the barriers even if an earlier rename returned an uncertain result.
Commit, rotation and recovery require persistent sync before mutation and
retain the file and directory barriers through publication.
The writer syncs and closes an exclusive draft before installing it as
staging, then syncs the parent. Any attempted mutation that
fails poisons the current store; reopening inspects actual state. A complete
legal staged successor retains its chosen identity and requires password
authentication before recovery. Malformed or conflicting staged content holds
closed. Eleven hosted UBSan groups cover partial I/O, interruption, every open,
commit and recovery I/O failure, close handling and uncertain rename results.
The account encoder rejects noncanonical bytes after the name terminator before
staging-file creation.
The harness explicitly substitutes ownership and strong-sync capability; it
does not establish device or crash durability.

The login executable validates real/effective/saved root credentials and its
session (the pts checks in "getty, login and the pts"), and displays the
selected `ObfuscationOS` name after protected store admission. Enrollment uses
only trusted `getrandom` salt acquisition and publishes active credentials at
once, so that nothing which fails afterwards, such as a full disk, can keep the
owner out. A pending record of an earlier version is activated by a login with
its password. New passwords consist of printable ASCII characters: the greeter's
US keyboard can type no others, and a password it cannot type would lock its
owner out of the desktop. A password that was set earlier is not checked. Authentication requires the verifier's explicit success value;
failed attempts use a monotonic delay. After authentication it closes the
store, enters a held, validated `/root` dirfd, constructs a fixed session
environment and executes `oksh` in its own process. The rest of this paragraph
records the direct console login of ABI 69, which getty replaced: login then
required PID1 as its parent and the inherited console descriptors, flushed the
current lease epoch before each prompt, never echoed entered bytes and was
itself the leased process. Nine hosted input groups and sixteen
hosted main-flow groups pass, including explicit verifier-error refusal, entropy
failure without fallback, authentication before recovery, ordered pending/active
publication, retry delay and failures before shell execution. The maintenance default starts `oksh`. Actual x86_64 Debug and Release SDK-only
journalled guests pass five boots per mode: first enrollment, restart with
wrong-password delay and successful authentication, logout/relogin, a real
staged-write interruption followed by authenticated recovery, and trusted-entropy
refusal without account mutation. Independent readers verify serial noecho,
PBKDF2, original build inputs and protected disk metadata. The staged interruption
and session identity observations use explicit test fixtures; the ordinary
console product is separately qualified without those wrappers.

The `ok_sync_persistent` wrapper uses UAPI0.9 with
`native_persistent_sync_profile=retained-linked-mounted-ordered-journal-device-flush-v1`.
Its six syscall words are explicit. Strict consumer and rehashed-contract
rejection tests passed in the prior ABI68 qualification, including twenty
architecture/mode SDK producers, their independent readers and twenty OS
consumers. Rebuild the extension and all modules against the matching exported
SDK for each profile and mode. Earlier ABI results do not qualify changed
object layouts. These callback changes add no power syscall.

After service quiescence, synchronized shutdown still needs a kernel workload
admission barrier, complete resource retirement, ordered runtime/root mount
detach or sealing, filesystem sync/device FLUSH and a supported platform action.
Host QEMU retirement remains separate. Physical M11 and manual M12 acceptance
remain deferred by the user; their software requirements stay in scope.
