# Desktop and service waits on x86_64, ABI 110

Keep `poll` in all six loops. Four need descriptors that failed a queue
watch. In the other two, `resolved` and `netd`, the queue cost more on
both the idle and ready main-loop samples in the desktop guest. It also
cost more when a peer woke a sleeping reader in isolation. None of these
loops uses `epoll_wait` directly.

## Counts from the running programs

Each cell gives median guest instructions per wait in two separate boots
(first / second). The idle column forces a 2 ms timeout with no work due.
The ready column repeats the wait before the program consumes its input.
Slots count the whole `pollfd` array passed to `poll`, including unused
negative descriptors. A dash means there was no equivalent queue wait or
no sample. Error completions do not count as fast wakeups.

| Native desktop loop | Slots | Idle poll | Idle queue | Ready poll | Ready queue |
| --- | ---: | ---: | ---: | ---: | ---: |
| [Window compositor](../../apps/window-compositor/main.cpp) | 16 | 88,035 / 88,009 | — | 38,192 / 38,867 | — |
| [Session manager](../../apps/sessiond/main.c) | 4 | 62,316 / 62,316 | — | 27,169 / 46,255 | — |
| Session manager with five slots | 5 | 68,729 / 68,734 | — | 28,942 / 28,935 | — |
| [GUI window loop](../../lib/gui/native/window.c) in wlgreeter | 3 | 63,704 / 63,688 | — | 21,412 / 21,421 | — |
| [netd](../../apps/net/netd.c), link down | 4 | 59,731 / 59,753 | 59,990 / 60,015 | 21,071 / 21,064 | 22,464 / 22,464 |
| [resolved](../../apps/lib/server_wait.h) | 1 | 45,235 / 45,244 | 48,936 / 48,940 | 19,067 / 19,076 | 20,610 / 20,619 |
| [audiod](../../apps/audiod/main.c), waiting for a grant | 1 | 51,880 / 51,855 | — | — | — |

The compositor reached ramfb and sessiond reported the greeter ready.
QEMU sent Tab, A, B and Backspace. A guest client connected to the
resolver, network and session control sockets four times each. No NIC
was attached. The next table covers UDP and a mixer with a grant.

In scratch copies, link the six programs with `--wrap=poll`. Slice long
waits at 150 ms so even indefinite waits can be sampled after startup.
Stagger sampling by process from 22 to 32 seconds of guest uptime.
For the first quiet long wait of each size, repeat the actual array with
a 2 ms timeout. From 34 seconds, after a positive return, repeat a copy
of the array with the same timeout while it stays ready. Start the input
at 35 seconds. Run the queue comparison immediately after each series.
Keep only complete series. The first four of 35 calls warm the path.

Slot count alone cannot identify the event. The four-slot session wait
varied substantially. A separate one-slot netd wait also varied from
19,051 to 46,089 ready poll instructions against 22,771 to 22,780 for the
queue. Its quiet queue series stopped after 13 calls when readiness
changed. This is inconclusive and separate from `wait_dhcp` with four slots.
These probes change scheduling. Indefinite production waits have zero
periodic returns while quiet. See [idle wakeups](IDLE_WAKEUPS.md) for
the actual deadlines.

## Isolated waits and wakeups

A second experiment ran a native okcrt probe for sessiond and resolved,
then a static musl probe for the other four. Each built the indicated
descriptor set in a guest with PID 1 and no desktop services. Both boots
gave identical medians after the same warmup. Each pair is **poll / queue**
in guest instructions. Where only poll could wait, the table gives its
count alone.

| Wait set and input | Quiet 2 ms | Already ready | Input after blocking |
| --- | ---: | ---: | ---: |
| Compositor, 16 slots, broker socket | 98,021 | 40,243 | 138,352 |
| Sessiond, six slots, local socket | 71,590 | 20,467 | 107,371 |
| Window only, CONFIGURE | 51,438 | 18,434 | — |
| Window and input method socket | 57,741 | 20,104 | 98,064 |
| netd, listener, route and inotify, UDP slot disabled | 59,011 / 59,573 | — | — |
| netd, same with UDP on loopback | 63,191 / 59,573 | 22,052 / 22,447 | 106,196 / 144,005 |
| resolved, Unix listener | 43,815 / 44,069 | 2,261 / 9,392 | — |
| resolved, connected Unix stream | 45,120 / 44,091 | 2,523 / 9,661 | 80,496 / 111,854 |
| audiod, listener, configured device and client | 62,417 | 21,448 | 102,740 |

The compositor held the seat, display and compositor connection, with
control and screenshot listeners and empty client slots. A screen change
also gave 40,235 for a ready SCENE. Sessiond watched a listener, native
child events, the manager connection and three Unix streams. The GUI
probe created a toplevel. The network probe verified the route groups and
watched /etc. The audio probe acquired and configured virtio sound and
read status to clear the initial notification before measuring client input.

For the last column, wake a helper via a pipe before the wait. It sleeps
1 ms, marks the send, writes one byte to a Unix stream or sends a 300-byte
UDP datagram, then blocks again. Check that the send marker is between
the wait markers, exactly the expected slot is readable and the reader
drains the expected bytes after the wait. Use a 50 ms safety timeout.
These totals include the helper, scheduling and wake notification. Compare
like workloads across backends. They cannot be attributed solely to the
waiting process. The already-ready trials leave one input pending across
the series and exclude the sender.

## Why keep the existing loops

* `EQ_ENTER` accepted the watches, but the child-event, display and audio
  operations returned `-OK_EOPNOTSUPP` (−95). The manager, compositor and
  program connections to /dev/windows returned `-OK_ENOSYS` (−38), even
  with a window event pending. The kernel manual lists windows as
  watchable. In this export, `watchable` admits the node, but
  `watched_description_readiness` goes through the epoll provider path.
  Ordinary poll separately calls `module_file_poll_events`. A successful
  queue setup or batch submission is insufficient to prove support.
* The best isolated timeout savings were 5.7% with UDP armed and 2.3%
  on a connected resolver client. The corresponding delayed-input costs
  rose 35.6% and 39.0%. The resolver normally waits on the listener
  between requests. The queue cannot combine the Unix or UDP transfers
  with the wait. Its accept, receive and send operations target TCP.
* The smallest shared interface worth reconsidering is one per-loop
  state object and a wait function taking the existing `pollfd` array,
  count and timeout. Keep dispatch, backoff and deadline policy in the
  callers. A hosted implementation could delegate to `poll`. A guest
  implementation would have to retain unfinished watches across timeouts,
  rearm completed ones, cancel obsolete interests, distinguish reused
  descriptors, and translate masks, errors and interrupted batches.
  A GUI window can have 64 watched descriptors plus the window and input
  method, beyond the 64-operation batch. Splitting that set or falling
  back must preserve every slot. There is no measured win to justify
  adding this machinery to the existing single calls.

## Measurement boundary

OS revision `a0c77332`, supplied x86_64 release kernel image
`db21542a7d35` and release SDK manifest `9a14f87a582b` (SHA-256 prefixes).
The live test used the supplied native desktop disk and relinked debug
user objects (debug SDK manifest `44230d892284`). The isolated test used
the release product disk, GCC 14.2.0 at `-O2` and musl 1.2.5 or okcrt.
Both SDKs passed `tools/kernel_sdk.py validate` for their own mode. The
six wait sites matched the supplied sources. The queue, wait, immediate
poll and POSIX fd implementations matched kernel revision `94845cb9`.

QEMU 8.2.2 used `-machine pc -cpu max -m 512M -smp 1 -accel tcg,thread=single
-icount shift=0,align=off,sleep=off -net none`. A TCG plugin incremented
a counter per executed instruction on the vCPU. Take differences at
distinct NOPs bracketing each call. This includes guest kernel work,
interrupts and other scheduled tasks. Virtual clock jumps during halt
add no instructions. The counts are neither elapsed nanoseconds nor
hardware retirement counters.

Use [lib/eq](../../lib/eq/eq.h) with one queue per series, depth equal to
the slot count. Submit one `EQ_WATCH` per live slot with increasing IDs
and the slot index in `user_data`. Leave quiet watches pending. Resubmit
only completed slots in the next enter. Compare the count and per-slot
results with poll. Prepare the absolute monotonic deadline and operations
outside the markers. Queue setup, close, interest reconciliation and
application handlers are excluded. This favors the queue.

Scope is the native window backend on one virtual CPU. No claim covers
Wayland, other profiles, SMP, physical devices, continuous playback,
external network traffic or full-session throughput.
