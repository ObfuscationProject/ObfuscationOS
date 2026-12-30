# Virtio playback

The [driver contract](../DRIVER_MODULES.md#virtio-sound) covers boot,
format, queue lifetime and failure handling. Use the paired SDK with the
audio marker and matching ABI, architecture, mode and compiler. Keep receipts
and guest captures in ObfuscationEvidence.

For the logged-in desktop, use the [session mixer gate](DESKTOP_AUDIO.md#guest-gate).
The direct probe below tests device operation independently.

## Hosted checks

Set `OK_TEST_KERNEL_SDK` to the SDK directory. Before export, only these
hosted models can use the paired kernel worktree as their header provider.

```sh
python3 -B tests/tools/test_virtio_sound.py
python3 -B tests/tools/test_audio_probe.py
python3 -B tests/tools/test_stage_rootfs.py
python3 -B tests/tools/test_kernel_sdk.py KernelSdkTests.test_playback_requires_profile_and_hashed_headers
```

The model substitutes a device and module services under the playback driver.
It checks status-only and full-length PCM_INFO replies, missing records
in a poisoned buffer, a delayed response, permanent silence, invalid returns,
duplicate and reordered heads, rollover, IRQ posts and polling, restart, delayed XRUN events,
a refill racing the last completion, STOP accounting and failed reset
with a late DMA write. The attached service retries a busy IRQ removal at
shutdown with and without a working source mask. Byte swaps use the host ABI.
The node model captures the C probe's PCM bytes. These tests exercise no
emulated hardware.

## Direct acceptance

Build `distro_image` and `rootfs-ext4` with the matching SDK and the maintenance
console (`--native_console_login=n`). The full maintenance root includes
`/bin/audio-probe`. Login, desktop, startup acceptance, release and rescue trees omit it.
The probe is a native acceptance program under decision 0001. Run as root
on an idle node. It refuses an active session. It opens admission, takes a
fresh writable lease, checks prepare/drop/prepare, prefills five periods,
starts and refills through poll. It drains 24,000 frames, checks the
completion and loss counters, releases the lease and closes admission.
`audio-probe --absent` requires ENOENT.

The first twenty periods carry 500 Hz on the left and 750 Hz on the right.
Each period changes the two gains in opposite directions. The final five
periods are silent to allow for downstream buffering. Control records use
native byte order. Samples are always interleaved S16LE.

## Guest gate

Run `python3 -B tests/tools/test_qemu_sound.py` and
`python3 -B tests/tools/test_audio_playback_harness.py` for command lines,
serial evidence and deliberate waveform faults without an emulator.

For guest checks use QEMU 8.2 or newer with the model and backend installed.
The test uses the launcher's desktop devices, a maintenance root in snapshot
mode and no NIC. Leave both rescue input devices in place. The two RISC-V
boards have room for exactly eight MMIO devices with this configuration.
Run each row with 8.2 and 10.2 where available.

| Profiles | Machine | Transport |
| --- | --- | --- |
| i386, x86_64 | pc | PCI |
| aarch64, arm32 | virt | MMIO |
| rv64, rv32 | virt | MMIO |
| loongarch64 | virt | PCI |
| mips, mips64 | malta | PCI |
| ppc | ppce500, native single CPU | PCI |

For example, with `D=build/x86_64/debug`, `QEMU` set to the executable and
`OUT` outside the OS tree, use fresh output directories.

```sh
python3 -B scripts/test_audio_playback.py --qemu "$QEMU" --arch x86_64 \
  --kernel "$D/distro/kernel.bin" --rootfs "$D/rootfs.ext4.img" --out "$OUT/wav"
python3 -B scripts/test_audio_playback.py --qemu "$QEMU" --arch x86_64 \
  --kernel "$D/distro/kernel.bin" --rootfs "$D/rootfs.ext4.img" --backend absent --out "$OUT/absent"
```

The default WAV gate checks the boot and user markers, shell return and
all 19,200 non-padding frames against an independent sample generator. It
allows leading and trailing silence and one unit of mixer rounding. Keep
`serial.log` and `playback.wav` together. Use `--backend none` for progress
without a waveform. The absent control requires the driver's
`discovery=absent` log, the boot report `state=absent` and ENOENT at the
node. A missing archive entry, claimed device or incompatible function fails.

Use an SDK built with `--native_exit_reports=y` to require `--expect irq`
or `--expect poll`. Only builds with `OK_NATIVE_EXIT_REPORTS` format the
per-STOP activity report. Rebuild with OS `--virtio_polling=y` for the forced
poll run. If boot omits audio counters, the harness runs `/bin/hello`
before the probe to obtain an exit report after polling begins. A reported
run needs a matching baseline and fresh counters. The IRQ gate requires fresh platform deliveries, audio posts
and service passes, and growth in the sound handler's queue interrupt
count between START and STOP. Shared-line traffic and configuration
interrupts alone cannot qualify. The driver reports timer callbacks and
passes that consumed TX after a tick without a new sound queue interrupt.
The ISR identifies the function but cannot identify the particular queue.
Such recovery counts as `events=recovered` and fails `--expect irq`.
These counters describe the run as a whole. Without exit reports the
default gate reports `events=unreported`. Repeat on x86_64, aarch64 and rv64 with
`--smp 2` and lock diagnostics. Check code publication, controller errors
and clean shutdown. Verify the ordinary networked desktop still boots
without sound on all ten profiles. A captured file says nothing about
physical speakers, scheduler latency under load or session policy.


The serial deadline also limits empty polls. A stalled clock with continuous
input or a backwards clock aborts the run. Both termination and kill have
bounded waits. Emulator termination finalizes the capture and does not
test guest shutdown.

## Integration checks

On each profile verify standalone kernel boot, matching SDK export,
distribution linkage, rootfs contents and a normal networked desktop boot
without sound. Require a positive discovery miss on the absent control.
Collect big-endian captures and use real 32-bit builds.

With fault injection, hold a remote handler snapshot during device loss.
Verify that committed shutdown completes removal without restarting
playback. Delay completions across STOP and verify the lower
bound and uncertainty flag, then verify a fresh exact stream. Race an XRUN
with the final drain completion and inject another after the next START.
Neither should terminate playback. Duplicate replies, withhold queue interrupts
and fail reset on a shared line. Check other devices still make progress.
On SMP race close, exec and revocation with drain under lock diagnostics.
Test committed guest shutdown separately during playback and after failed
probe. A retained DMA owner must prevent a clean shutdown.
