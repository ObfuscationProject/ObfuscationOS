# Measuring startup

The target is the native desktop in a release image with **128 MiB**. Measure
one CPU and two CPUs separately. A fresh disk reaches enrollment. A configured
disk reaches login. The first editable form, the first panel frame and the
first successful menu action answer three different questions.

## Time the first form and the first panel

Run `python3 scripts/boot_times.py "$LOG"` for one boot. It accepts older
serial logs, keeps line numbers where clocks are absent and shows one row
per service launch during startup. The guest columns show launch, PID 1
acceptance or failure, and their difference. The last column uses the
service's own first `ready` stamp when available. For example, netd can
finish DHCP well after PID 1 accepts its exec. Audiod may never serve a
client. Neither holds up the greeter. Overlapping intervals must not be
added together.

For elapsed host time, pipe the **live** serial stream through
`python3 scripts/boot_times.py --stamp > "$LOG"` while collecting it.
Use the resulting log with the same report command. This measures the
interval between receipt of the kernel's `OK_BOOT_MEMORY version=` line
and the first presented form. Buffering and serial load affect that
measurement. Replaying an old file through the filter measures replay.
The report never subtracts a guest clock from a host clock.

With `OK_STARTUP_TRACE=1`, the report also measures PID 1 to the form and
credential submission to the first presented panel using the guest clock.
The latter starts immediately before the authentication or enrollment
request. Check the first menu action separately to verify input works.
On older replay logs, the maximum whole seconds shown while busy gives
only a lower bound. An initial waiting picture, the compositor's empty
frame and a shell that only opened its channel do not count.

## Collect one boot

Follow [Running the desktop](RUNNING_THE_DESKTOP.md) with a matching release
SDK, compiler, ports and xmake release configuration. Use separate output
directories for ordinary and instrumented builds. For the latter, export
`OK_STARTUP_TRACE=1` **before** configuring, building the components and
staging the image. Rebuild the font inputs, native compositor, desktop,
network and package builds and refresh their pins. The build manifests
record the switch. Unset it for production. Keep `/etc/gui-reports` absent.
That file enables expensive replay work independently.

Capture the serial stream from launch, one disk boot per file. The caller
runs the guest and these offline tools. For example, with paths to the log,
staged tree and actual images in the environment, run

```sh
python3 scripts/startup.py "$LOG"
python3 scripts/startup_size.py "$ROOTFS" --image "$KERNEL" --image "$DISK"
python3 scripts/startup_size.py "$PACKAGE_REPO"
```

The first command also reads standard input with `-`. Every enabled mark
samples CLOCK_MONOTONIC, saves errno and writes one bounded record. For
example, a line can look like

```text
OK_STARTUP us=314500 pid=12 task=shell step=wait peer=compositor
```

The disabled trace macros drop their arguments. The greeter and shell
also emit the three endpoint marks with the existing GUI replay switch
(`/etc/gui-reports`). Enabling both paths still emits each mark once per
presentation or submission. With neither switch there is no extra clock
sample or serial output. No user names, arguments, input or secrets go
into marks. Serial I/O and replay digests can perturb the timings. Use
an ordinary build for final external measurements.

The table sorts by guest time, with milliseconds from PID 1 and deltas per
process. PID 1's existing supervision events have only millisecond resolution
and a separate delta per PID and generation. A launch means fork, simple
acceptance means exec succeeded, and notify acceptance requires the
readiness channel. The supervisor chain maximizes the sum of launch-to-
acceptance times over the **observed** `needs` edges. At a join it takes one
predecessor, never the sum of siblings. The report retains reap, restart,
errno and failed launches. Do not treat a missing pair as a zero-time start.

A wait runs to the next mark on the same task and PID. Account worker
start/done or cancel pairs are separate because sessiond can handle other events.
The desktop subtotal combines package recovery, the chain into sessiond
at greeter launch, initial greeter waits, the last completed authentication
before the shell launch and shell waits through panel presentation. It counts
overlap once and leaves typing time out. These spans include work performed
inside the calls. They are neither sampled CPU time nor a scheduler trace.
Check individual rows on retries, particularly if an attempt never replies.
The graph can have a different longest chain from the path to the panel.

The native greeter marks readiness on a presentation callback for a login,
enrollment, first-run setup or lock form. The shell marks its first panel callback. The
first menu request, entry refresh and menu frame give a separate latency
including deferred work. Check for retries between those marks. Compare
with sessiond's `desktop-shown` and the compositor's completed frame.
A process record, allocation or callback alone cannot establish that the
user saw and operated the desktop. Guest monotonic zero need not coincide
with machine power-on.

## Release path and waits

The graph is [services-desktop.conf](../config/services-desktop.conf),
filtered by [stage_rootfs.py](../tools/stage_rootfs.py). Arrows mean the
right side needs the left side. Services without dependencies may overlap.
Network builds include netd. Setup images add setupd as an independent
simple service. Only native windows use audiod.

```text
/init -> pkg recover -> manifest and supervisor -> console -> login
                                             -> logd, timed, resolved, netd, admind
                                             -> devd  --+
                                             -> seatd --+-> sessiond -> compositor (71)
                                                                     -> audiod (73)
                                                                     -> greeter (72)
greeter -> sessiond account worker -> session job -> shell -> pinyin
```

* **PID 1.** The distribution boot and filesystem recovery precede user
  startup. The native login init probes the package manager and waits for
  its child synchronously. Recovery locks package state, reads serial and
  transaction, clears stale cache and temporary state, and settles interrupted
  publications before other writers. A failed recovery or missing manager
  with package state leaves the console path. A missing service file selects
  the compiled console. Invalid configuration fails closed. The supervisor
  validates a bounded snapshot, opens child events and control, then schedules
  the dependency graph. The acceptance-only 20 ms sleep is outside release.
* **Supervision.** At most 16 services. Exec pipes, readiness, child exits
  and control use poll to the next deadline, indefinitely when idle. Reaping
  precedes accepting a dead child's readiness. Notify has 30 s from launch
  or valid seat progress. Failure backoff starts at 50 ms, doubles up to
  400 ms with a 2 s cooldown at four failures and resets after 5 s stable.
  TERM gets 1.5 s, KILL 500 ms. Control clients get 1 s. Transient accept
  or poll pressure backs off up to 50 ms. Fatal hold reaps children, waits
  indefinitely on ECHILD and retries other wait errors after 100 ms.
  [Native init](native-init.md) covers stop and restart propagation.
* **Console.** Getty prints the issue, configures and sizes a nonblocking
  PTY, forks login, and relays 256-byte chunks. Its simple service need
  not wait for a user. Poll now includes child events and checks waitpid
  without blocking. The 100 ms reap timer remains only if subscription
  fails or breaks. On hangup there are still up to 30 grace ticks of
  100 ms before KILL. Login checks the terminal and identity, serializes
  store access and shows enrollment or login. Input checks for changes
  every second. After success registration has a 2 s budget and the shell
  is oksh. No graphical dependency.
* **devd and seatd.** Devd reads node policy, attempts configured loads
  (none here), inventories devices, CPUs and modules, applies and verifies
  required ownership and notifies before publishing the snapshot. The scan loop
  sleeps 500 ms by default, configurable 100 to 10,000 ms, also on scan
  and publication failures. No general hotplug event replaces it here.
  Seatd only needs its broker state and listening socket to notify. It
  now starts alongside devd. Sessiond requires **both**. This removes a
  serial start while retaining the device-policy gate and independent
  failure reporting. Seatd accepts again after 250 ms on pressure, allows
  1 s for a command and 6 s for a grant or switch, 2 s to disable and 3 s
  for exit with 50 ms exit probes. Automatic grant retries take 1, 2, 4,
  then 8 s. Stable seats sleep on descriptors. Poll pressure costs up to
  50 ms. Blocking seat transport helpers poll in slices of at most 50 ms
  until the caller’s deadline. See [Seat and session](SEAT_SESSION.md).
* **logd, timed, resolved.** Each opens its local listener before notifying.
  Logd reads rotation limits, admits the store, scans previous and current
  records, recovers tails and resumes sequence numbering. Resolved loads
  local aliases. Timed recovers an interrupted sync before notifying
  PID 1 and serves clock queries. Neither a DNS response nor
  network time gates login. Start budgets are 25 s. When free, timed checks
  a running sync child every 200 ms. Otherwise idle waits are indefinite.
  Requests and replies have 1 s deadlines. Log persistence allows 60 s.
  A full descriptor table or temporary poll failure costs at most 50 ms
  per retry. These deadlines cannot interrupt synchronous storage.
* **netd.** Simple launch if installed. Read policy, probe link and MAC,
  start DHCP, apply address and route, publish state and resolver data.
  Release uses three attempts with a 2 s base doubling up to 64 s, no
  static fallback. On no lease retry after 5 s, doubling to 300 s. Renew
  at T1 and rebind at T2. Poll follows DHCP deadlines, with a 50 ms clock
  fallback or bounded pressure sleep. The panel can show pending or down.
  Do not add this branch to a serial desktop time.
* **admind.** Validates launch, prepares the listener and child events,
  then notifies. Authentication and commands run on demand. Request budget
  5 s, account lock 30 s, denial delay 1 s, hangup grace 3 s, accept retry
  250 ms. No startup password derivation.
* **sessiond.** Prepares the display and runtime directories, restores
  session and power records, opens its listener, initializes audio policy
  and takes the native desktop manager role. It retires stale user desktops
  (EBUSY retry every 50 ms up to 5 s), arms child events and notifies.
  Runtime cleanup continues in 20 ms steps with 5 s retries. The manager
  can launch the greeter while the separate compositor takes the seat.
  It checks for an optional Wayland bridge in a non-root session. The
  bridge process waits for a pending connection and stops relaunching
  after five short failures. Desktop user registration retries in 1 s.
* **Native compositor.** Waits for seatd OPENED (this notifies PID 1),
  then waits separately for ENABLE and lease acquisition. A rescue hold
  can last indefinitely.
  Select the output, prefer a rollback record over the saved mode, map
  scanout, connect to windows, publish the extent and open controls.
  `ready` here means the display loop can run. GET_SCENE obtains the
  current snapshot. Map visible pictures read-only, compose, PRESENT,
  match vblank, acknowledge FRAME_DONE and report the first frame to
  seatd. Wait on events between frames. Snapshot, mapping, title and
  presentation retries start at 25 ms, double to 1 s. Busy activation
  has a 1 s bound. Output rechecks when watching are 1 s. Mode trials
  count down once per second for 15 s. Recovery retries after 1 s when
  busy or 10, 20, 40, then 60 s on other failures.
* **Greeter.** Load the UI and fallback fonts, exchange role bytes,
  connect the shell and block on output events if the extent is unknown.
  For ordinary startup, start WATCH and USERS in that order before loading
  appearance and building the lock layer. Check queued events before the
  snapshot and apply the list only at END. A slow service still gets a
  waiting picture. Live sessions, locks and setup retain their own paths.
  Only the text and seals below the heading need damage on a busy tick.
  The clock ticks each second. A failed request retries on a tick, a failed
  WATCH after three skipped ticks. The list refresh interval is 10 s.
  Time spent typing and password derivation differ from initial drawing.
* **Accounts.** Query workers have 5 s. Authentication and first enrollment
  have a 1 h safety budget for slow emulation. Account locks retry every
  20 ms for up to 30 s in workers and console login, 250 ms for a server
  check. Denials retain their 1 s delay. Verify outside the lock where
  supported, recheck the authenticated generation and obtain commit
  permission before publishing. The first language is saved last.
* **Session job.** After START, sessiond creates the desktop, prepares
  the home and runtime, launches the shell and grants its role. Only the
  admitted child can open it. Native shell, greeter and input method use
  the R/G/S startup channel. Client I/O has 10 s deadlines. Manager LOADING
  and STARTING phases each have 30 s. Exits use 250 ms exponential backoff
  through 8 s, reset after 10 s stable. First surface checks run at 300 s
  with a 30 s answer budget. The manager can service requests meanwhile.
  Request lines get 5 s, seat lookup 1 s, switch 8 s, accept and Wayland
  reconnect retry 250 ms. Process/ending-job probes are 100 ms when needed,
  console checks 1 s, pressure backoff up to 50 ms, idle lock 600 s.
* **Shell.** Load font data, connect, read the 14 image entries (15 on live media), install
  package and settings watches and the input indicator, then sample time
  and appearance. Open wallpaper and panel layers and enumerate existing
  tasks. The panel callback establishes the usable layout and schedules
  the first network and mixer checks for the next timer turn. Disk space
  checks also wait for the panel. A watch or a changed stamp triggers
  rereading. Subsequent network and mixer checks
  are 5 s apart, 1 s with Settings open. With a grant, the client reads
  a 16-byte token from an inherited descriptor and a control exchange
  has a 100 ms budget. The clock wakes at a minute boundary.
  Notices expire after 6 s, close confirmation waits 5 s. Native buffer
  pressure retries from 25 ms doubling up to 1 s, bounded by six failures.
  Ordinary frame pacing and buffer return use events.
* **Pinyin.** Starts after the shell serves its channel. Register the
  designated engine, load and validate the dictionary, open the learned
  words store under its writer lock, install the stop pipe and listener,
  then send S. Candidate graphics are on demand. Indicator reconnect,
  first field timeout and deferred saves use 2 s. With no work it polls
  indefinitely. The save copy and writer thread appear only on change.
* **audiod.** Simple launch. Wait for the session event and a matching
  grant, then open output, listen and load per-user levels. A missing
  permanent device parks indefinitely. Other open/listen failures wait
  250 ms. A session with a pending grant rechecks within 100 ms. Clients
  get 2 s, blocked tails recheck in 20 ms and dirty levels after 500 ms
  with 5 s failure retries. Playback remains gated on a shown session.
* **Wayland differences.** The compositor builds globals, keymap and
  control socket. Sessiond connects to that control endpoint. A suspended
  lease sends W progress every 5 s. Readiness follows a presented frame.
  The lost-presentation watchdog is 1 s. The shell starts wlime and owns
  child exit and the 2 s TERM grace. The common launcher, appearance and
  drawing changes apply to both. Wayland staging omits audiod. Each
  image stages only its selected compositor.

## Reads and durability

Sizes are logical bytes. A dash below means absent on a fresh staged disk.
Optional sizes are caps or formats, never assumed measurements of a user's
disk. The file table from `startup_size.py` supplies every executable's
actual length for each architecture. ELF segment loads, descriptor traffic,
directory reads, device mappings and regular file contents have different
costs.

| Reader | Path or operation | Fresh bytes and bounds |
| --- | --- | --- |
| init and new UID selection (login or sessiond) | `/etc/services.conf` | 1,219 native, 1,163 Wayland with netd. Subtract 36 without it. Setup adds 41. Limit 4,096. |
| pkg recover | `/var/pkg/.lock`, `serial`, `txn` | Lock file, serial decimal plus LF up to 11 bytes (2 for serial 1), txn absent or 256-byte current slot. Legacy and interrupted transactions can also require generation info and exports. |
| getty | `/etc/issue` | 72 |
| login and account workers | `/etc/accounts.db`, `.accounts.next`, `users.db`, `.users.next` | Seed 32, staging absent. Account files up to 512 each, user files up to 4,096 each. Unconfigured accounts skip user files. |
| devd | `/etc/devd.conf`, CPU `present` and `online` under `/sys/devices/system/cpu` | 802, CPU lists in 64-byte buffers. Directory scans of `/dev`, children and `/lib/modules`. Published snapshot up to 8,192. |
| logd | `/etc/logd.conf`, `/var/log/system.log`, `system.prev` | – (256 cap), 33, – (8,192 cap per log) |
| resolved, netd | `/etc/hosts`, `/etc/netd.conf` | 20 (4,096 cap), 149 (8,192 buffer). Full test policy is 467. |
| sessiond | `/run/sessiond/*` including `power`, `/proc/PID/stat` on liveness checks | No retained sessions on fresh boot. Up to 63 bytes per saved record and 511 per stat probe. |
| compositor | `/run/wayland/display-previous`, `/var/display/size` | –, –. Each at most 32, width x height plus LF. |
| GUI programs | `/etc/gui-reports` | Absent. One cached metadata check per process, test marker is empty. |
| greeter, shell | `/etc/okgui/settings.conf`, `$HOME/.config/okgui/settings.conf`, `/usr/share/okgui/names.tsv` | –, –, 2,626. First language line 12 bytes. Settings up to 4,096 per layer, names up to 65,536. |
| greeter, shell, later titles | `/usr/share/fonts/okgui/NotoSans-Regular-subset.ttf`, `NotoSansMonoCJKsc-subset.otf` | 47,788 and 1,852,400 in the hosted font bundle. Titles skip both until needed. |
| shell | `/usr/share/applications/*.desktop` | about 60, calc 99, clock 52, disks 61, editor 113, files 104, help 68, logs 99, pkg 45, screenshot 60, settings 111, tasks 102, terminal 107, viewer 139. Total 1,220. Live media add installer 69. Cap 4,096 each. |
| shell | `/run/netd/state` | Generated or missing. Read in 256-byte blocks through both address families and the application result, up to 8,192. Missing state falls back to interface enumeration. |
| pinyin | `/usr/share/okgui/pinyin.dat`, `$HOME/.config/okgui/pinyin-learned` | Cached x86_64 dictionary example 822,096, cap 4 MiB. Learned file absent, cap 512 KiB. |
| audiod | `/run/audio.grant`, `/var/audio/UID.v1` | 32, – (1,123 bytes for the current preference structure) |

The release path also opens endpoints such as ptmx, the slave terminal,
null, seat, displays, input, windows, audio, local sockets and child-event
descriptors. Their lengths do not measure work. No startup read of help,
sample pictures, packages for sale or public repository indexes is needed
on the clean native path. Runtime locale or timezone file probes by libc
and actual storage reads require guest observation.

Keep these persistence boundaries in order.

1. Package recovery holds the writer lock and commits even a clean recovery
   with a serial or existing marker. Volume fsync uses the package directory
   with marker or serial fallback. Journal staging, exports, version switch,
   cleanup and recovery commits stay ordered. Never launch other writers
   through a failed recovery.
2. Log admission validates the ancestors without syncing unchanged `/` and
   `/var`. It still syncs the log directory and each inspected file. The
   seeded path goes from four syncs to two. Missing current requires file
   and directory sync for the new checkpoint. Appends, renames, rotation
   and acknowledgement keep their [existing barriers](qualification/NATIVE_LOGGING.md).
3. Read-only account opens validate metadata and staging. Confirmation,
   authenticated recovery, staged writes, publication and directory sync
   remain mandatory. An interrupted ADD must be durable before home changes,
   then home and parent are synced before publication. Public passwd/group
   caches (seed 158/50) and the optional first locale use file then directory
   sync. Learned words, later settings, saved modes and mixer changes use
   durable replacement. Temporary display rollback and runtime admission
   files need only atomic publication.
4. Power control still drains jobs before quiescing the service graph.
   Sessiond allows 40 s drain and 12 s reply, five tries 1 s apart.
   PID 1 control uses 10 ms retry slices inside its 1 s request budget,
   with a 34 s graph stop bound. Keep shutdown storage and device ordering
   intact. See [power handling](SEAT_SESSION.md).

## Work moved or left independent

Seat registration can overlap device discovery. Greeter preparation and the
native compositor already overlap. Console, logging, network, clocks and
administration have no dependency on painting. Login and greeter both check
accounts because the generation can change between requests. Sharing a
stale authorization result would be unsafe. The first user's language still
has to follow enrollment, and an input method needs its designated job.

Sessiond closes the gaps between inherited descriptors in each child's
private table with up to four close-range calls. A rejected range falls
back to individual closes before the identity change or exec. Verify the
fast path on the target SDK and guest. The native greeter and wallpaper
layers paint their entire damage, so they can omit the preceding canvas
clear. Other layers retain it.

The shell watches the store immediately. It first checks active packages on
menu open, a surviving task, a fault or a native panel pin absent from the
image. Later transaction events refresh
the loaded list. A full refresh temporarily needs room for 512 entries.
Installed images are validated before use and reused across unchanged
generations. Help is text loaded by the editor. Sample images wait for the
viewer. The wallpaper is drawn procedurally. The greeter now draws the
damaged region directly, skipping an out-of-clip moon mask. Task icons and
text outside panel damage are skipped. Glyph rasterization checks the hinted
outline including bold and overhang. Shaping still determines advances.

Greeter and shell each used to parse settings twice, for names and wallpaper.
Each appearance refresh reads each layer once. Native panel pins, shortcuts,
desktops and accessibility use that same snapshot. Both clients load names and the two font
files. Different sizes in one program borrow one font pair. FreeType and
shaping faces open on demand. Sharing across processes needs a stable
read-only mapping contract. The CJK face serves even an English panel's seal.
Deferring the dictionary until the first keystroke would move failure and
validation latency into text entry. Keep engine admission observable.
In a 600 s simulated idle shell, both backend models took 120 timer
wakes, redrew the clock ten times and did no further network file reads.
Time service startup does no remote synchronization. DHCP and sound can
finish after the panel and must remain independently diagnosable.

## Hosted counts

These **accounting estimates** and the executable sizes below compare the
startup lane before and after its changes, before the desktop lanes joined.
The host was x86_64, using GCC -O2, -fstack-usage, the exported
debug SDK (module ABI 107) for interfaces and no startup trace. No kernel
or guest was built or run for these numbers.

* For native okcrt programs, compile the C groups in `xmake/targets.lua`
  freestanding with the native desktop, console login and control defines,
  then combine each group with `ld -r`. Use GNU size data and bss columns.
  This excludes crt0, libokcrt, compiler helpers and final link padding.
  Here D = ceil(data/4096) and B = ceil((data+bss)/4096) minus D.
* For the seven programs in the stripped file table, use the program
  source lists from `tools/build_{packages,net_services,window_compositor,desktop,native_ime}.py`,
  native GUI and server-frame defines, the toolkit archive and host shared
  FreeType and HarfBuzz. Strip both sets. After also uses function and
  data sections and linker garbage collection. Count unique pages covered
  by writable ELF PT_LOAD segments with `scripts/startup_size.py`. D covers
  file bytes, B covers additional zero-fill pages. A mixed page counts once.
  Host dynamic loader pages and the target static musl layout differ.
* The stack column is pages covering **one** named compiler frame, including
  its byte count. Callers, arguments, TLS, signals, libc, worker stacks and
  library allocations are extra. A stack limit is not a resident count.
  H is identifiable long-lived application heap payload in page equivalents,
  rounded after summing. Zero means no persistent application allocation
  identified on this path. The plus sign allows for variable allocations.
  Changes in H are shown as before → after. The old greeter estimate
  includes the private wallpaper. W counts display pictures at 1024×768,
  one copy per backing object.
  Shared mappings are shown separately from private D, B, H and stack.

| Program | D/B before | D/B after | Stack after, pages (frame bytes) | H pages | W first picture |
| --- | ---: | ---: | --- | ---: | ---: |
| init | 1/0 | 1/0 | 6 supervisor (22,576) | 0 | 0 |
| getty | 1/0 | 1/0 | 1 main (896, was 864) | 0 | 0 |
| login | 3/0 | 1/2 | 1 main (1,056), 3 manifest (11,312) during UID selection | 0 | 0 |
| devd | 1/5 | 0/6 | 1 parse (1,456) | 0 | 0 |
| seatd | 1/2 | 1/2 | 1 main (1,200) | 0 | 0 |
| admind | 3/9 | 1/11 | 1 answer (960) | 0 | 0 |
| sessiond | 3/5 | 1/7 | 1 restore (2,400) | 0 | 0 |
| logd | 1/0 | 1/0 | 3 inspect (8,592) | 0 | 0 |
| resolved | 0/10 | 0/10 | 1 main (96) | 0 | 0 |
| timed | 0/0 | 0/0 | 1 main (736) | 0 | 0 |
| pkg (transient) | 2/104 | 2/104 | 1 main (1,104) | 0+ | 0 |
| netd | 2/22 | 2/4 | 1 main (2,944) | 0+ | 0 |
| audiod | 2/45 | 2/45 | 1 main (448) | 0+ | 0 |
| window-compositor | 2/68 | 2/48 | 1 show_scene (1,920) | 528+ → 0+ | 768 scanout |
| wlgreeter (login) | 2/49 | 2/9 | 3 layout (8,512) | 1,248+ → 470+ | 768 |
| wldesktop | 2/177 | 2/37 | 2 watch read (4,192) | 479+ → 473+ | 768 + 34 |
| pinyin | 2/99 | 2/59 | 1 main (2,496) | 323+ → 268+ | 0 |

Do not add all rows to obtain a RAM requirement. Pkg exits before services.
Greeter and shell can overlap during handoff. A replacement process or
account worker may briefly contribute another address space. The seven
host ELFs span 578 writable pages before and 320 after. Excluding pkg
and greeter leaves 421 and 203 respectively. Those are load ranges, not
measurements of dirty pages. Verify demand paging and fork sharing in the
guest. The console and sessiond may independently be waiting for input.

### Where the pages go

* Three 8,392-byte user database workspaces each used an initialized
  descriptor sentinel. Initialize it on entry instead. The tables now
  occupy bss. Devd does the same for a 1,228-byte config with one nonzero
  interval. The four objects' aggregate initialized data goes from 30,940
  to 4,488 bytes including alignment. Total writable pages barely change.
  Authorization, descriptor cleanup and recovery order stay the same.
* Netd drops unused protocol objects. The mixer retains eight four-block
  PCM queues of 3,840 bytes per block (30 pages) and 14 client payloads
  (14 pages rounded together). This bounds hot-path audio work.
* The compositor's scene scratch was 86,016 bytes. Eight inline records
  now take 2,688 bytes. The first overflow allocates 16 records, then
  doubles through 256. Allocation failure releases overflow and retries.
  The two scene descriptions preserve damage history. They reference the
  same read-only picture mappings. Opening title fonts used to reserve
  65,536 + 2,097,152 bytes (528 pages) before the first form. First login
  with no framed applications now needs zero title font bytes. Titles
  still pay that cost when used.
* One font pair totals 1,899,840 bytes (464 pages). Seven greeter font
  sets and six shell sets shrink from 8,400 to 2,256 bytes each by using
  256 buckets instead of 1,024. The 4,096-glyph cap remains. Add actual
  shaping tables, faces, rasterized glyphs and widget text. The estimates
  include two and three native window structures respectively at 2,856
  bytes each. Greeter drops a second private full-screen wallpaper
  (3,145,728 bytes or **768 pages** at this mode). A shell spare wallpaper
  is retired only after release and outside a pending retry.
* A picture costs ceil(pitch × height / 4096) pages. With packed 32-bit
  pixels the 34-pixel panel costs 34 pages. During redraw a busy picture
  and its successor may both exist. Native client storage is MAP_SHARED.
  Charge its backing once across client and compositor. Add scanout,
  driver buffers and pitch padding separately. Wayland SHM and compositor
  output must be measured on that backend.
* Shell state goes from 437,688 to 60,864 bytes. The old 512 × 736-byte
  table becomes 16 × 736 bytes on the heap (3 pages), enough for either image.
  A store refresh can still borrow the maximum scratch space temporarily.
  GUI message buffers used to reserve two 64 KiB queues and 32,769 bytes
  of formatting space even for silent programs. Ordinary short messages
  use 512 bytes of stack. Only long messages allocate a bounded line and
  only best-effort writers allocate queues, swapping them without a copy.
  On exit the best-effort flush waits at most 200 ms.
* In the cached dictionary example, pinyin's allocation falls from
  1,048,577 to 822,098 bytes (257 to 201 pages). A stat hint leaves room
  for EOF without trusting the size on a concurrent change. Add 180,224
  bytes of learned entries, 24,576 of candidates and 66,948 of search
  scratch. The static service object (227,952 bytes) retains separate
  tentative candidates and learning until the client confirms the edit.
  A save can allocate another learned snapshot. No popup at idle.

## Files and package contents

| Stripped hosted file | Before bytes | After bytes | After executable sections | After read-only sections |
| --- | ---: | ---: | ---: | ---: |
| pkg | 137,448 | 125,152 | 82,585 | 31,265 |
| netd | 59,616 | 39,048 | 22,912 | 8,753 |
| audiod | 22,664 | 22,656 | 10,139 | 4,195 |
| window-compositor | 84,184 | 75,984 | 50,953 | 15,717 |
| wlgreeter | 178,480 | 141,600 | 95,962 | 36,203 |
| wldesktop | 244,016 | 207,136 | 148,298 | 45,911 |
| pinyin | 96,560 | 80,168 | 53,162 | 18,663 |
| **Total** | **822,968** | **691,744** | **464,011** | **160,707** |

These files save 131,224 bytes (15.9%). Executable sections were 559,758,
read-only 188,688 and writable 12,356 bytes. Writable sections are now
11,580 bytes. Both sets have zero debug and ordinary symbol-table bytes.
Headers, alignment and other sections explain the balance. Static musl
and statically linked GUI libraries can change these ratios significantly.

Across the ten relocatable okcrt groups above, GNU size reports text
(including constants) 373,463 → 374,148, data 31,244 → 4,792 and bss
128,144 → 154,644 bytes. That is 25,767 fewer bytes of text and initialized
data before final linking. Most of the change moves zeros out of files.
Bss still consumes address space. These groups omit the common runtime
and contain unused functions subject to final link collection.

The staged tree includes native programs and rescue tools, BusyBox and its
applet links, Vim and runtime, optional network programs, desktop programs,
assets, notices, package manager and any signed seed. Native compositor and
desktop manifests can contain the same fonts. Staging already emits one
copy. Separate static executables still carry common code and constants.
Release omits qualification programs and test trees. Desktop staging strips
verified executable copies, pkg is stripped before staging and the release
network link now strips the remaining symbols. Signed packages are measured
as supplied. Do not strip or remove files inside a signed archive.

The 15 launchers and names occupy 3,846 bytes together. Built-in icons
are code and data. Help is generated from the [quick guide](RUNNING_THE_DESKTOP.md#quick-guide)
and its translation. The native editor adds current shortcuts at open.
The [page test](../tests/tools/test_desktop_tools.py) reserves up to
1,349 bytes in English and 1,386 in Chinese for those bindings within
the 8,192-byte limit. The three samples total 2,705 bytes.
They and the installed licenses have later uses. On a clean boot
the seed archives, INDEX, signature, keys and license catalogue need no
bulk read. As a parser check on an older cached x86_64 seed, the 6,942-byte
greet-2.0 package contained 426 bytes of metadata, a 6,512-byte executable
and a 4-byte version. That executable had 1,768 symbol/string bytes and no
debug sections. This example is independent of the caller's seed.

The size runner reports regular file bytes by part, every ELF's section
sizes and writable pages, per-package contents and metadata, and identical
nonempty payloads by digest. It skips symlinks and counts regular paths
including hard links. Archive contents explain their parent total and must
not be added again. Inspect duplicate paths before assuming they can be
removed. Package and rescue copies can be intentional. Image lengths include
filesystem space, padding and journal capacity. Count the linked kernel,
boot archive, partition image, disk and any installer separately, keeping
nested components out of the same sum.

## Guest measurements still needed

Use the same disk state, resolution, devices, seed, toolchain and emulator
options for both revisions. Use the desktop runner's `--memory=128M` and
`--smp=1`, then `--smp=2` on supported SMP profiles (x86_64, aarch64 and
rv64). Build and check single-CPU startup on i386, x86_64, aarch64, arm32,
rv64, rv32, loongarch64, mips, mips64 and ppc. Record actual
memory, online CPUs and SMP/IPI evidence. No hosted value here proves a
128 MiB boot.

1. Capture host monotonic time immediately before launch and on first
   visible editable form and first responsive menu. Use the same automated
   input, distinguish enrollment from returning login, and record user
   dwell separately. Repeat cold and warm runs and report median and range.
   Use guest deltas for PID 1 onward. Never subtract guest time directly
   from host time. Compare untraced runs for total latency.
2. On the traced build, capture a complete boot and run the table above.
   Check recovery, supervisor failures and the join into sessiond, both
   first frames, role grants, typing, launch, CJK input, sound, display
   resize, lock, logout and power off. Exercise offline DHCP, missing audio,
   service failure/restart, console escape and interrupted transactions.
   Repeat the desktop workflow on Wayland, including wlime and a title.
3. Record free and peak memory at PID 1, greeter, credential handoff, idle
   shell with pinyin and first app/menu. Obtain per-process private,
   shared and stack high-water counts from guest or kernel accounting
   where available. Separate page cache, kernel/driver memory, scanout,
   shared pictures, worker peaks and allocator slack. Record unavailable
   fields explicitly. Reconcile the size report against the staged release
   tree, package catalogue, actual disk usage and final image lengths.
