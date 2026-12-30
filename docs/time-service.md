# Native time service

`timed` is an ObfuscationOS service consuming the exported Kernel SDK. It does
not change the kernel clock ABI or reduce the ten native architecture profiles.
The console login profile starts it with notification readiness; maintenance
continues to use its independent shell profile. `timed` requires an argument-free
launch by PID 1 with effective UID and GID zero and an exact
`OK_SERVICE_READY_FD` descriptor in the range 3 through 31. Readiness means the
checked local socket is listening. An unavailable realtime clock does not
prevent readiness.

`timectl status` prints a raw realtime sample, its errno when unavailable, a
separately sampled monotonic clock, the daemon PID, and `manual_updates`.
`timectl set SECONDS [NANOSECONDS]` calls the kernel realtime setter. Seconds
must be canonical decimal in `[0,8277292036)` and nanoseconds in `[0,1000000000)`;
omitted nanoseconds are zero. Kernel validation, including its current elapsed
monotonic lower bound, still applies. A kernel error is returned unchanged when
it is a valid errno.

`/run/timed.sock` is a root-owned mode 0666 UNIX stream socket in checked,
root-owned directories without group or other write permission. STATUS is
public. SET requires effective UID zero captured by `SO_PEERCRED`; a client
claim in a payload never supplies authority. Clients check the endpoint metadata
and root server credentials, and bind every non-error reply PID to that peer.
A stale socket is reclaimed only after ECONNREFUSED and unchanged checked
metadata. Live, full-backlog, unsafe or replaced endpoints are refused.

The original clock operations accept `OKT1 STATUS\n` or
`OKT1 SET <seconds> <nanoseconds>\n`. LF is mandatory. Embedded controls,
noncanonical numbers, extra frames, and buffered suffixes visible before
dispatch are refused. One connection carries one request. Replies end in
`\nEND\n`, and clients require EOF with no suffix. Both sides use one fixed
1000 ms monotonic deadline, covering fragments, dispatch and responses; progress
never renews it. Later arriving bytes cannot revoke an already completed setter.

`manual_updates` counts successful setter syscalls in this daemon process only.
It increments before preparing the response, so a lost response can leave a
successful clock change. Retrying is another request. Restart resets the count;
direct clock setters bypass it. The value is not a kernel generation, UTC
provenance, RTC state or persistent history. The service makes no accuracy, RTC write, persistence or power-loss guarantee.
Counter exhaustion is rejected before calling the setter. A transport failure
does not prove that SET failed; clients should query current status before
deciding to retry. Successful replies do not wait for logd or persistent I/O.
Manual epochs are not saved and reapplied on the next boot, when they would be
stale. A boot without an admitted hardware source may again report realtime
unavailable. This bounded manual service does not close M7.

## System time zone

Settings sends two root-only, LF-terminated requests through admind.
`OKT1 ZONE @N` selects a row of the [city table](../apps/time/zone.h)
by canonical decimal index. The older `OKT1 ZONE MINUTES` still accepts
−720 through 840 minutes east of UTC. A numeric offset stays fixed.
A city follows its recurring daylight rules at the instant being displayed.
Neither operation changes the realtime clock.

Musl images stage `/etc/localtime` as the relative symlink `okgui/localtime`.
The minimal okcrt boot archive supports only files and directories.
The persistent record lives at `/etc/okgui/localtime`.
That root-owned, world-readable TZif2 file is the system choice across
logins and boots. Timed syncs a complete staging file, renames it and
syncs the directory. A failed directory sync or lost reply can leave a
visible change. Setupd uses the same encoding and replacement. On the
live image only the live UID can request a city through `SETUP_LIVE_ZONE`.
This affects the live system alone. The installed system's first-start
greeter saves the choice before advancing its setup checkpoint. The
checkpoint retains a one-byte city code for resumption, with the original
four indices unchanged.

Before reporting ready, timed migrates an old setup checkpoint if the
record is absent. It creates a missing relative link or replaces the old
`../run/timed.zone` link. Other link targets are preserved. It publishes
the record without replacing a concurrent setup choice. Subsequent
starts leave an existing record alone, including a damaged one. Readers
never infer a zone from the checkpoint. A missing record gives UTC.
The desktop reader also uses UTC for a malformed record.

The table covers representative cities across inhabited regions. No
IANA database is pinned. The rules model **2026**, including northern
and southern summer time. They repeat outside that year without historical
corrections or any guarantee about future legislation. POSIX signs are
west-positive. Only the exact records generated by this version of the
table are accepted. Changes to an existing rule need a migration for
previous records. The table is append-only for checkpoint and wire IDs.

## Consumers

Sessiond supplies no `TZ` on either backend. Terminal inherits the
environment. A deliberate `TZ`, including an empty value, is left to
libc. Use `unset TZ` to resume following the system. There is no per-user
zone key. A user's appearance settings never select the system clock.
The greeter and lock screen use the system zone. Admin commands and
services with clean environments use the same default.

Stock musl 1.2.5 looks up `/etc/localtime` when `TZ` is absent. The
64-bit block has one sentinel transition at the Unix epoch. This makes
musl use the POSIX footer for contemporary dates. With no transitions
it would use the fixed type instead. No libc or store package changes
are required. A new process sees the latest record. Musl caches the
path, so an already running third-party program such as Python or Vim
may need restarting. There is no named `zoneinfo` dataset.

The [GUI clock](../apps/gui/local_clock.h) checks the record's inode,
size and modification time once per displayed minute. The panel also
invalidates its cache immediately on a directory watch event. On
invalidation or a changed stamp, `ts_zone_read` validates the record
and extracts the rule. The UI thread scopes the rule to the conversion
with `tzset` and restores an absent `TZ` before returning to the event
loop. It never replaces a deliberate `TZ`. The panel and calendar,
greeter and lock screen, and Date and time page use this helper.
Screenshot captures take their local timestamp before saving on a
worker thread.

Notifications have no independent wall clock. Files preserves filesystem
timestamps and has no wall-clock column. Logs shows logd's monotonic
receive milliseconds as elapsed seconds. There is no UTC epoch in OKLR1
to convert. Stored logs, UTC timestamps and application text are unchanged.

## Synchronisation

OKT1 SYNC asks for a single /bin/sntp -a 1 run with the configured server.
Only one can run at a time. Timed polls child exit readiness alongside
its listener or client. A missing or failed child descriptor restores
200 ms checks. The two controls answer OKT1 OK or OKT1 ERROR
on a single line. For SYNC, OK means started. /run/timed.sync records
pending, ok or failed. Before notifying PID 1 that it is ready, a new
timed instance marks a pending result as
interrupted because it cannot collect the previous child's exit status.
It preserves completed results and removes stale status if a replacement
cannot be published. Both desktop requests require an open connection
at dispatch. Direct SNTP setting leaves manual_updates unchanged.

## Hosted checks

`tests/tools/test_time_zone.py` exercises checkpoint migration, missing
and malformed records, live replacement, seasonal transitions, two shell
environments and a fresh exec. Python independently parses each city's
TZif and compares January and July offsets with libc. Fresh processes
use `TZ=:absolute-path` to direct unmodified libc to a private copy of
the relative symlink. They check a missing target,
a fractional offset and both London daylight transitions. The default
test uses host libc. Set `OK_TEST_HOST_MUSL` to a trusted local x86_64
musl 1.2.5 build directory on x86_64 Linux to run the same checks linked
directly with its stock static libc.

Hosted actual-source tests in `tests/time_service_tests.c` inject syscall faults,
check descriptor cleanup, strict framing, peer authorization, raw clock errors,
lost responses and fixed deadline boundaries under ASan/UBSan. They are separate
from native guest execution and physical reference-machine qualification.
