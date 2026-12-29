# Idle wakeups on the ABI 108 desktop

## What the guest showed

The input was `flow/x86_64-108-smp4-221442/serial-boot1.log` from alpha2.
Join the hex data parts of each OK_TASKS sample in order, then decode.
The three uptime values in hundredths of a second were 15622, 17868 and
24391. For the same PID and start time, divide the difference in the P
record's ticks by elapsed hundredths to get the fraction of **one** CPU.
There is no division by four for SMP.

| Process | First ticks | Middle ticks | Last ticks | CPU over 87.69 s |
| --- | ---: | ---: | ---: | ---: |
| devd (18) | 1198 | 1294 | 1473 | 3.14% |
| netd (24) | 626 | 660 | 724 | 1.12% |
| window-composit | 2676 | 2696 | 2705 | 0.33% |
| wldesktop | 436 | 446 | 457 | 0.24% |
| init | 102 | 102 | 107 | 0.06% |
| seatd | 23 | 23 | 24 | 0.01% |
| timed | 30 | 31 | 31 | 0.01% |
| pinyin | 1113 | 1113 | 1114 | 0.01% |

Devd used 4.27% in the first 22.46 s. Logd, resolved, admind, sessiond,
audiod, wlterm, sh, getty and login accumulated no ticks across these
samples. The ticks measure scheduled CPU time. They cannot distinguish
a timer from IPC, a frame, input, a child exit or time spent in a syscall.
In particular the shell's clock can produce compositor work. There is
no post-change guest measurement here.

## Before and after

Counts are timer expirations in (0, 600 s], excluding startup, with no
intervening descriptor activity, scheduling delay or processing cost.
Before counts follow the previous production waits. After counts use
the hosted models below. A descriptor-only wait must ask for -1. The
fake clock then advances the entire interval without returning an event.
A service's incoming requests count separately from its own timers.
The desktop is native, already presented, with a connected IME, no open
Settings, no registered text console and a clock on the minute boundary.

| Loop or operation | Before | After | Who wakes it at rest |
| --- | ---: | ---: | --- |
| devd, default policy | 1200 | 1200 | 500 ms inventory and permission check |
| devd, repeated metadata calls per unchanged fixed node | 1200 | 0 | Reuse published metadata for the same name and inode |
| netd, stable static IPv4, dump-only route socket | 600 | 600 | 1 s link probe |
| netd, stable static IPv4, working subscriptions | 600 | 120 | 5 s reconciliation including router DNS |
| netd, periodic IPv6 snapshot rounds in either case | 600 | 120 | Shares the link deadline, excludes initial publication |
| netd, waiting for first enrollment or offline marker removal | 600 | 0 | Parent directory events or control socket, 600 if watch fails |
| timed, no request or child | 0 | 0 | Listener |
| timed, hypothetical continuously outstanding sync | 3000 | 0 | Child exit descriptor, 200 ms fallback |
| logd, resolved, admind | 0 each | 0 each | Listeners, also child exits for admind |
| seatd, settled lease | 0 | 0 | Broker connections |
| sessiond, shown native session | 1 | 1 | Lock check at the ten-minute endpoint |
| audiod (the sound service), no streams | 0 | 0 | Device, listener and clients |
| Shell-initiated periodic mixer queries with a grant | 120 | 0 | One initial subscription, followed by master changes |
| wldesktop, working watches | 120 | 10 | Clock minute and free space together |
| wldesktop, network watch refused | 120 | 120 | 5 s fallback shares clock boundaries |
| window-compositor, first frame complete | 0 | 0 | Display, scene, seat, controls, mirrors or screenshot |
| pinyin, no dirty words | 0 | 0 | Window, streams, panel, stop pipe |
| wlterm, live child and drained queues | 0 | 0 | PTY, child or window events |
| wlterm, slave closed with a still-running child, no explicit close | 37500 tabbed or 12000 single | 0 | SIGCHLD pipe |

The extra operations rows count work inside another wakeup. Do not add
them to the timers. The continuously running sync row extrapolates the
fallback interval to illustrate its cost. A real one-attempt SNTP child
normally ends much sooner. The guest had a 600 s lease. DHCP traffic,
T1, T2 and expiry are real work excluded from the static network model.
The earlier [desktop measurements](DESKTOP_IDLE.md) used the previous
shell and an isolated DHCP deadline helper. The old daemon itself capped
the helper at one second even with a long lease.

## Wait sources and remaining deadlines

The loops below block between events unless a listed deadline applies.
A clock read or a nonblocking drain inside an event handler does not
create a periodic wake. Multiple deadlines in one loop use the earliest
one. An additional timerfd would still need to expire at that same time.

### Devices, network and time

- **devd** runs the scan in `apps/devd/main.c` after each relative
  nanosleep, including after scan, policy or publication failure.
  `interval-ms` allows 100 to 10000 ms. Every pass still enumerates
  /dev and its subdirectories, reads CPU present and online lists,
  enumerates /lib/modules and reads /run/disks. Publication and event
  logging require a difference or an earlier failed publication. The
  observed inventory had 22 nodes, four CPUs, no modules and one disk.
  Eight fixed character nodes can avoid up to 9600 fstatat calls in ten
  minutes. Seat, audio, PTY and module devices still get fresh metadata.
  Policy and module load requests come from startup configuration.
- **netd** uses `wait_dhcp` during setup, link down, acquisition, lease
  ownership, static service and retry. UDP replies, local root controls,
  route multicast and inotify share the poll. Setup watches /etc and
  /etc/okgui before reading users.db, first and offline. A saved policy
  takes effect by replacing /etc/net.user. Watching its parent survives
  rename. A route socket must confirm link, IPv4 and IPv6 address and
  route group membership. Any notification invalidates the cached
  observations. Lost watches restore the one-second check. Cable return
  still triggers immediate lease confirmation or a new attempt on
  detection. Stable probes skip rebuilding the state, resolver data and
  IPv6 dumps until the five-second deadline. Changes, forced checks and
  outstanding manual IPv6 configuration or publication errors get earlier
  work. On dump-only kernels an independent IPv6 or RDNSS change can now
  take about five seconds to reach the published files. The OS resolver
  also reads current RDNSS at lookup.
- DHCP uses the earlier of that check and its own send, renewal, rebind
  or expiry deadline. Initial retransmission base is 2 s by default.
  After ACK the conflict probe retries at 200 ms for up to 15 s or lease
  expiry. A decline delays discovery 10 s. Failed acquisition without
  an address backs off from 5 s to the configured retry (default 300 s).
  With a fallback address the configured retry applies. A control peer
  has 250 ms. Clock or poll resource failures use at most 50 ms backoff.
  An error during the enrollment wait can also cause a 1 s sleep.
- **timed** accepts clock, zone and sync requests. It runs one SNTP
  child on demand. The parent opens a level-triggered native child
  descriptor, polls it alongside the listener or current client and
  collects status with waitpid. Exit before open remains visible. Only
  a missing or failed child descriptor needs 200 ms checks. There is no
  recurring time synchronization job.

### Local services and process supervision

- **logd, resolved and timed** use `apps/lib/server_wait.h`. Free servers
  wait on listener input. One active client waits for bytes or reply
  space against a 1 s absolute admission budget. Log persistence has a
  separate 60 s budget. Rotation, resolver updates and zone publication
  follow requests. A pending interrupted peek retries immediately. A
  full descriptor table pauses 50 ms. Poll allocation failures sleep up
  to 50 ms bounded by outstanding deadlines.
- **admind** polls its listener and child events indefinitely. Each
  worker reads or writes with a 5 s budget and waits for its command
  or peer hangup. Hangup allows 3 s before job cleanup. Account lock
  budget is 30 s and denial delay is 1 s. Accept failures back off
  250 ms and poll pressure up to 50 ms.
- **seatd** polls the listener and client sockets. First request gets
  1 s, switch 6 s, disable 2 s and forced exit 3 s with 50 ms checks
  only while killing. Failed acquisition backs off 1 to 8 s. Accept
  and poll pressure use 250 ms and at most 50 ms respectively.
- **sessiond** polls the listener, clients, native child events, process
  jobs, workers, startup pipes, seat queries, fault delivery and
  compositor control. Native `dt_poll` adds manager, user registration,
  launch, greeter and input method channels. `dt_timeout` schedules one
  inactivity check using kernel input time. Activity can move the lock
  later. Errors retry in 50 ms or 1 s. A registered non-child console
  leader needs a 1 s liveness check. Ending jobs and some transitions
  use 100 ms probes. Child crashes wake supervision directly.
- Session client and query budgets are 5 s, authentication up to 1 h,
  seat lookup 1 s and activation 8 s. Startup and compositor replies
  allow 30 s, desktop readiness and first map up to 300 s per stage.
  Reconnect and accept retry take 250 ms, user registration 1 s and
  failed starts 250 ms to 8 s. Native busy startup retries every 50 ms
  for up to 5 s. Fault delivery retries in 100 ms with 1.5 s to drain.
  Shutdown has a 40 s drain and 12 s reply budget. These waits end
  with the work that created them.
- **audiod** waits for a session change on the device, indefinitely
  without a device at boot or after permanent loss. An active session
  awaiting its grant retries in 100 ms and transient open or setup
  failures in 250 ms. The serving loop waits on the listener, device
  and client sockets. Writable device events matter only during fill
  or playback. A blocked drain checks each 20 ms period. Admission and
  replies use 2 s. Preferences debounce for 500 ms, check a running
  writer at 500 ms and retry failures in 5 s. A single authenticated
  panel watch receives a snapshot and stays connected without a timer.
  The mixer closes it on a master change or service loss. A new
  subscription obtains the latest state even after several changes.

### Resident clients and display

- **wldesktop** multiplexes the shell display, input, task list,
  notification and IME sockets, session replies and faults, shortcuts,
  mixer and file watches. On Wayland the process status pipes and
  SIGCHLD pipe also wake it. Parent directory watches cover settings,
  package transactions, network state and the time zone. Overflow
  triggers a fresh read. A missing watch or report, pending appearance
  reply, unpresented background or unavailable mixer with an audio
  capability retains a 5 s refresh. A missing store watch matters with
  the menu open. Settings open uses 1 s. Startup allows one wallpaper
  retry. A minute change updates the clock and samples free space.
  An unaligned minute can add a callback in fallback mode.
- Active shell deadlines are 250 ms for a shortcut peer, 350 ms hover,
  450 ms preview, 500 ms notification admission, 6 s notice expiry and
  5 s close confirmation. Wayland shutdown allows 2 s for programs
  with 20 ms collection steps. The GUI libraries also handle key repeat,
  redraw retries and frame callbacks only when needed.
- **window-compositor** submits the first scene, then polls display
  completion, scene changes, broker, display controls, screenshots and
  mirrors. It suppresses new scene reads during presentation. A control
  client enables 1 s display suggestion checks. A 15 s mode trial counts
  down each second. Rollback retries in 1 s when busy or 10 to 60 s
  otherwise. Scene, title, picture and mirror failures back off from
  25 ms to 1 s. Screenshot phases have 5 s, 120 s and 30 s budgets.
  The broker can wait indefinitely for its own socket. There is no
  scheduled idle redraw.
- **pinyin** polls the window, listener, up to eight streams, panel,
  stop pipe and running save's completion pipe. Dirty words debounce
  for 2 s. An unbound stream expires in 2 s. A disconnected panel
  retries every 2 s. Popup retries use 16 to 256 ms. The writer closes
  its pipe on completion. Only failure to obtain the pipe retains
  the 2 s completion check. The Wayland engine polls its display,
  signal and indicator channels with pending save, repeat, frame
  pacing, indicator reconnect and 1 s draw retry deadlines.
- **wlterm** watches PTYs, the SIGCHLD pipe, window input and IME.
  It drains waitpid and queued output on those events. Ordinary
  backpressure requests writable events. A conversion needing an
  atomic write retries after 10 to 640 ms. Active tabs share a 16 ms
  timer for retries and batched frames, with synchronized output capped
  at 63 ticks. If the last slave closes first, the child pipe still
  reports exit. Only a confirmed close needs 50 ms checks singly or
  16 ms with tabs. Leave escalation allows 40 or 125 such ticks.
  The timer turns off after the queues drain. An eligible focused field
  retries a missing IME after 1 s. Native key repeat starts at 400 ms
  then runs at 25 Hz while held.

### Other graph entries and alternate backend

- PID1 (`ns_wait_events`) polls child exits, exec and notify pipes and
  control clients indefinitely once settled. Startup readiness allows
  30 s. Failed starts have a 50/100/200 ms retry burst then 2 s.
  Shutdown escalates TERM after 1.5 s and retries KILL at 500 ms.
  See [native init](../native-init.md) for the control and shutdown
  budgets. Getty bridges console and PTY with child events. A lost
  child descriptor restores a 100 ms tick. Login blocks for input.
  Enrollment and failed authentication have their own 1 s waits.
  An interactive shell in the terminal blocks for input or its foreground
  job. Setupd, when installed, waits indefinitely for a connection and
  gives an accepted request 5 s.
- The greeter runs before login or on lock. It has a 1 s clock, wizard
  and progress tick and retries failed session watches after three
  skipped ticks. These are outside the shown desktop interval.
- The alternate Wayland compositor blocks in event dispatch and sends
  idle reports at whole periods (default 60 s) while a user session is
  shown. That wakes sessiond through its control socket. Pending seat
  grants renew readiness every 5 s and reconnects wait 500 ms. Dark
  checks run at 50 ms during a switch. Outstanding presentation has a
  1 s watchdog and failed rendering uses backoff. Mode checks and trials
  use the display deadlines above. Input method holds expire in 1 s,
  clipboard transfers in 5 s, session end allows 5 s and child reaping
  has a 3 s timeout. These paths were inspected separately from the
  native model counts.

## Coverage and limits

The hosted checks use `tests/idle_clock.h`. All paths below are under
`tests/`. The native models used the supplied x86_64 debug SDK.

| Model | What is checked |
| --- | --- |
| devd_policy_tests.c | Real scan and retry loop, one fixed node, mutable keyboard on every scan, new disk record published on the following pass |
| net/netd_lease_tests.c | 600 vs 120 poll returns and 121 address dumps including initial publication, late cable, replug, renewal and NAK |
| net/netd_wait_tests.c, net/netd_control_tests.c | Route and rename hints, lost file and route watches, DHCP deadline ordering, setup, controls and policy replacement |
| logging_tests.c, resolver_service_tests.c, time_service_tests.c | Actual listener waits, absolute client deadlines, pressure and error paths, child exit readiness, hangup and failed child open |
| admind_idle_tests.c, seatd_timeout_tests.c | Listener plus child descriptor and settled broker wait |
| sessiond_desktop_tests.c | Native lock deadline, earlier pending work, child and restart handling |
| audio/model.c | Quiet device and idle authenticated subscription, snapshot, per-program change and master invalidation |
| desktop/desktop_client_tests.c | Ten minute boundaries, no extra network reads or wallpaper redraws, mixer rearm, same-length file replacement and refused-watch fallback |
| window_compositor/service_tests.cpp | Initial presentation followed by an indefinite display wait with one frame |
| desktop/native_ime_session.c | Quiet engine, save and binding deadlines, writer completion and changes while saving |
| desktop/native_ime_terminal.c, desktop/pty_read_tests.c | Backpressure, timer cancellation after a conversion drains, quiet PTY hangup, exit from the child pipe and explicit close deadline |

The host sandbox refused local socket binding. For pinyin the isolated
check supplied a learned word directly before exercising the real file
writer. The isolated compositor check ended at the quiet poll before
the first management connection. Full panel and display control sessions
remain unverified. There was no suite, sanitizer, QEMU or hardware run.

ABI 108's native syscall interface has child events and process jobs.
It lacks a device generation, native inotify and a uevent subscription.
The sysfs uevent attributes describe devices. The Linux personality
supports inotify, but the SDK's route implementation in
`ok/user/linux_route_dump.hpp` services dump requests. Do not assume
multicast from socket creation. The subscribed case is modeled. Without
notifications, increasing the device or carrier interval would delay a
new node or cable. A device event descriptor covering metadata, CPUs
and module changes and multicast delivery are needed to remove those
fallbacks safely. The boot record in /run/disks does not implement
physical hotplug discovery.

In a guest, repeat the same PID/start-time samples over quiet ten-minute
windows, separating lock, lease and input events. Trace poll returns and
device interrupts to attribute residual CPU. Check the actual carrier
and address subscriptions, DHCP replug, IPv6 expiry, atomic policy and
zone changes, PTY creation, CPU online changes, permissions, crash and
restart, sound grant revocation, master updates, IME saves and display
idle frames. Physical disk attachment, link reporting, monitor mode
changes and playback interrupts also need driver and hardware checks.
