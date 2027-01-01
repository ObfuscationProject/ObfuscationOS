# Desktop playback

The native desktop build produces the musl programs `audiod`, `audioctl`
and `wavplay` and the archive `lib/libokaudio.a`. Use the
[desktop build instructions](../RUNNING_THE_DESKTOP.md) with a matching
SDK and rebuild sessiond and the desktop image together. The legacy Wayland
image, maintenance shell, console login and rescue have no mixer service.
The [direct probe](AUDIO_PLAYBACK.md) remains a separate maintenance test.

## Decisions

| Question | Choice |
| --- | --- |
| Scope | Playback only, one exclusive hardware output |
| Format | 48 kHz stereo signed S16LE |
| Latency target | Five 20 ms periods, refill at three |
| Ownership | One supervised system mixer, admission controlled by sessiond |
| Lock | Stop and discard all streams including background apps |
| Greeter | Silent |
| Console | No automatic admission. Sharing requires explicit delegation |
| Membership | Revocable inherited capability plus peer UID |
| RISC-V | Qualify with networking disabled, leave PCIe for later |
| First hardware fallback | HDA if a supported target needs it |
| Foreign audio | An ALSA userspace adapter first, deferred |
| Shared memory | Defer until copy costs warrant it |
| Long storage stalls | Count missed refills and recover. Resumable storage waits are separate work |

## Ownership and handover

The native service graph starts audiod as `audio` (73) after sessiond.
Devd gives it `/dev/audio0` mode 0600. Only sessiond uses a root read-only
control open. With no node at boot or after permanent loss, audiod sleeps
indefinitely so PID1 need not restart it. Sessiond closes its controller
quietly on ENXIO. Login and applications remain usable.

Sessiond creates a sealed memfd holding 16 random bytes per graphical
login. The desktop and programs launched into its job inherit the fd.
`OK_AUDIO_FD` locates it. A terminal child can change its POSIX session
and still use it. Closing the fd or stripping its environment entry can
disable playback in descendants. A program can deliberately delegate the
capability to another program of that user. Program labels are supplied by
clients for grouping and carry no authority. As with other device policy,
the administrator can override it.

After the desktop is shown or unlocked, sessiond opens a fresh kernel
generation. It atomically publishes the generation, UID and token in
`/run/audio.grant` under the root-owned directory, readable by the mixer.
Audiod must acquire that generation on a new writable open before it listens
at `/run/audio/playback`. Peers verify the mixer UID. The mixer checks the
connecting UID with SO_PEERCRED and requires the capability on requests.
The grant also lets a restarted mixer acquire the current active session.
When the running, shown desktop registers with a replacement compositor,
sessiond checks admission again. It renews an inactive or stale generation
using the same login capability. A matching active grant keeps its lease.

While admission is closed, audiod waits on an unleased writable open.
The next session change hangs it up. Activation can precede the grant
rename, so audiod retries after 100 ms if the active grant is missing or
stale. The speaker requests a snapshot with AUDIO_WATCH. One authenticated
client can retain its socket until master volume or mute changes or the
service goes away. The panel then asks for a new snapshot. If subscription
fails it checks every five seconds, or every second with Settings open.
It skips connections without a grant. Panel actions query the mixer immediately.

At entry to locking or termination, sessiond closes kernel admission before
waiting for the screen change. The kernel also revokes on seat loss and
visible desktop changes. Hangup or terminal failure closes the listener
and all streams. Unlock requires new connections. Logout retires the
capability, even for another login with the same UID. Samples already
consumed by a host backend may still be audible for a short time.

## Client and mixer

Include `lib/audio/audio.h` and link the archive from the matching desktop
build. Pass a stable program name of 1–31 ASCII letters, digits, dots,
underscores or hyphens to `audio_open`. Use one handle per producer.
`audio_write` accepts frames of signed native 16-bit mono or interleaved
stereo at 8,000–192,000 Hz. Finish with `audio_drain` or cancel with
`audio_drop`. Both free the handle. Calls use errno on failure. A failed
write leaves the handle unusable. Reopen after a disconnect.

The client duplicates mono and linearly interpolates between adjacent
frames with an integer phase in units of 1/48000 input frame. It retains
the left endpoint and fractional phase between calls and holds the last
sample through the final interval. The output length is the ceiling of
input frames × 48000 / input rate. The device rate needs no lookahead.
There is no band-limiting filter for high-frequency downsampling.

The local stream protocol in `lib/audio/protocol.h` uses native-endian
control fields and explicit S16LE samples. A connection identifies one
stream or carries a single control transaction. Each request has a serial,
a bounded payload length and one reply. A producer waits for the reply
before sending the next record. Short reads and writes resume at their
saved offsets. Up to eight producers each have four 960-frame slots.
Only the final packet can be short. Queue saturation defers that client's
payload and acknowledgement. The service has six additional connections
for controls and handshakes and services at most one request per peer per pass.

Cold start puts four periods of silence before the first data period to
give producers time to fill their queues. The target is 100 ms of device
queue, plus any client buffering, scheduling and downstream delay.
An empty producer contributes silence while the others advance. Each
accepted device write commits one rendered period. EAGAIN and a rejected
refill leave the samples in place. On published exhaustion the service
prepares again and prefills from unconsumed input. A discontinuity can be
audible. `audioctl` reports the lease's missed refill count. Drain normally
waits for completion of the producer's last period. Recovery retires drain
targets for lost periods. Exact discards never advance the completion
count. After an uncertain stop, PREPARE starts fresh frame totals and
clears all old targets. Both cases keep client connections open.

Once all streams and the notice sound finish, the device drains to idle.
If producers stay connected with empty queues, the mixer allows three
seconds of silence before draining. Fresh data restarts playback. The
service waits for socket and device events, client deadlines and pending
saves. Only a pending client drain needs a short completion check.

Levels are percentages with a squared amplitude curve. Mute preserves
the level. Changes ramp for 240 frames during playback. The mixer adds
scaled contributions in signed 64-bit arithmetic, applies master gain,
then clips once. The 80 ms notice has a short attack and decay. Test
sound bypasses the notices preference and respects master mute.

One writer coalesces changes for 500 ms and saves a fixed-size snapshot
off the refill path using a temporary file, sync and rename under
`/var/audio/UID.v1`. The service waits for its outstanding writer and
flushes pending changes after closing an outgoing lease. A crash may lose
recent adjustments. If the final save fails, the next grant for the same
UID reuses the unsaved preferences and retries the save. Switching to
another UID or restarting audiod drops that in-memory copy. Invalid
state falls back to 100%, unmuted, notices enabled. Up to 32 program
settings are retained per user. An inactive slot, preferably one still
at defaults, can be reused when full.

## Hosted checks

With `OK_TEST_KERNEL_SDK` pointing to the validated debug SDK, run
`python3 -B tests/tools/test_audio_mixer.py`. It uses the real mixer,
device loop, clients and a model of device acceptance and completion.
Connected UNIX pairs stand in for pathname establishment. Credentials
and the control ioctl are injected. Short transfers use read and write.
It also exercises exact and uncertain recovery, idle waits, failed saves,
Settings selection, panel geometry, grant renewal and device loss. It
checks native header compilation at both word sizes.
Run `test_sessiond_loop.py`, `test_native_user_registry.py`,
`test_desktop_tools.py`, `test_service_manifest_config.py` and
`test_rootfs_profiles.py` under `tests/tools` for integration checks.

## Guest gate

Use a fresh output directory in ObfuscationEvidence and a fresh user
with no other sound sources. Follow the [device matrix](AUDIO_PLAYBACK.md#guest-gate)
for i386, x86_64, aarch64, arm32, rv64, rv32, loongarch64, mips, mips64
and ppc. Use each available QEMU 8.2 and 10.2 backend. Repeat with two
CPUs on x86_64, aarch64 and rv64. After configuring each native desktop,
start the guest with a new WAV capture. Add `--no-network` on rv32 and rv64.

```sh
xmake qemu-desktop --sound-wav="$OUT/mixer.wav"
```

Log in graphically. In its Terminal, run the following. The example option
creates a new 44.1 kHz stereo WAV and refuses to overwrite a file.

```sh
audioctl notices off
audioctl 100
audioctl unmute
audioctl 100 wavplay
audioctl unmute wavplay
wavplay --example check.wav
wavplay check.wav
audioctl
```

Require success and zero missed refills. Wait for drain, then exit QEMU
cleanly so it finalizes the WAV header. On the host run

```sh
python3 -B scripts/compare_mixer.py "$OUT/mixer.wav"
```

The comparator checks every one of the 19,200 non-padding frames against
an independent rational interpolation, with one unit of host rounding
and silence allowed at the ends. Missing, swapped, inserted or repeated
samples fail. Keep the capture and console log outside the OS tree.

Use a separate run for these checks.

- Verify PID1 supervision, service UID, node owner and mode, peer credentials,
  real socket connection and capability inheritance from the graphical shell.
  Deny a separate console login, including the same ordinary user.
- Play two copies concurrently. Stop one producer with a signal, let its
  queue empty and continue it. Check the other continues. Kill one client.
  Check the speaker wheel, middle click, slider, volume keys, Settings
  levels, mute, notice switch and test sound. Check persistence across login
  and isolation between users.
- Lock during playback, unlock, log out, restart the compositor and mixer,
  and test rescue takeover. Require fresh playback after revocation with
  no replay of the previous queue. Measure any host tail separately.
- Restart the compositor during an unlocked session and verify playback
  with a new client. Check mixer availability within half a second of
  unlock. Check idle wakeups at the greeter, while locked and without a
  device. Pause the only producer for five seconds and verify drain and
  restart. End a selected program and verify the level buttons leave
  Master unchanged. Repeat lock and unlock with a failed preference save.
- Test storage stalls through and beyond the queue depth. Check missed
  refills, silence and recovery. Check clean shutdown, the ordinary
  networked desktop with no sound device and disabled controls.

## Music from Files

Use the x86_64 native debug desktop image and its matching hosted reference
build. Choose a new output directory outside the source tree.

```sh
python3 -B scripts/test_music.py --qemu "$QEMU" --kernel "$B/distro/kernel.bin" \
  --rootfs "$B/rootfs.desktop.img" --reference "$HOST" --out "$OUT" --timeout 420
```

The check installs a generated 48 kHz stereo WAV as `/check.data` on a
copy of the disk, creates a graphical account and uses Terminal to start
Files with that file selected. Enter must launch Music. The check waits
for the queue to finish and closes Music and QEMU. It compares 19,200
frames at Music's default 80% level with the independent device test
signal. Only leading and trailing silence and one sample unit of rounding
are allowed. This exercises the window, mixer and Virtio device together.
The check uses QMP over two private pipes and TCG with
`-icount shift=0,sleep=on`. This gives the guest a fixed instruction
budget per audio period while it runs. It does not qualify physical
speakers, compressed audio in the guest or real-time scheduling.

With the default QEMU clock on a busy host, one capture contained all
the expected samples in order with silent periods between them. That
capture failed the comparison. To check real-time playback separately,
omit the `-icount` option and its value and use the same comparator.
