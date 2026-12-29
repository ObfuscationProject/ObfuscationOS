# Desktop idle work in the hosted models

These are the earlier measurements. See [Idle wakeups](IDLE_WAKEUPS.md)
for the ABI 108 service loops, mixer subscription and current shell counts.

`tests/desktop/desktop_client_tests.c` advances a model clock by the
shell's requested wait. The run starts on a minute boundary with a
presented wallpaper and a stable network report. Counts exclude startup.
Native and Wayland builds gave the same results over 600 seconds.

| Work | Before | After |
| --- | ---: | ---: |
| Shell timer callbacks | 600 | 120 |
| Panel clock updates | 10 | 10 |
| Full panel or wallpaper redraws | 0 | 0 |
| Repeat reads of the network file | 120 | 0 |

The five-second check still examines file metadata. The model replaces
the report with a same-length address, removes it and restores it. Only
a change in icon state needs a panel redraw. A wall clock adjustment
puts a minute between two file checks and exercises the earlier timer.
Such a minute can cost one additional wakeup.

## Poll deadlines

The service models inspect poll arguments with a scripted clock.
Each row assumes no intervening input, work or earlier deadline.

| Model and condition | Previous wait | Current wait |
| --- | --- | --- |
| `tests/window_compositor/service_tests.cpp`, virtio-gpu0 without Settings | 1 s | indefinite, one initial frame and no further frames in a quiet minute |
| Same display with Settings connected | 1 s | 1 s for host suggestions |
| `tests/desktop/native_ime_session.c`, connected panel and no outstanding work | 2 s | indefinite |
| `tests/sessiond_desktop_tests.c`, native idle lock at ten minutes | at most 60 s | remaining time to lock |
| `tests/sessiond_wait_tests.c`, registered console leader | 100 ms | remaining time to the next 1 s check |

The Wayland session service can already wait indefinitely without a
console or outstanding work. The network daemon keeps its lease timer.
In `tests/net/netd_wait_tests.c` a 3600 s renewal deadline two seconds
into the lease gives a 3598000 ms wait. Lock, teardown, display trials,
input method saves and retries retain their own deadlines.

These counts describe callbacks, drawing and requested waits in hosted
models. Guest scheduler wakeups, CPU use and physical scanout need
separate measurement.
