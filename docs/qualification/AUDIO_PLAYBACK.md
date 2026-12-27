# Virtio playback

The [driver contract](../DRIVER_MODULES.md#virtio-sound) covers boot,
format, queue lifetime and failure handling. Use the paired SDK with the
audio marker and matching ABI, architecture, mode and compiler. Keep receipts
and guest captures in ObfuscationEvidence.

## Hosted checks

Set `OK_TEST_KERNEL_SDK` to the SDK directory. Before export, only these
hosted models can use the paired kernel worktree as their header provider.

```sh
python3 -B tests/tools/test_virtio_sound.py
python3 -B tests/tools/test_audio_probe.py
python3 -B tests/tools/test_stage_rootfs.py
python3 -B tests/tools/test_kernel_sdk.py KernelSdkTests.test_playback_is_optional_until_the_coordinated_export
```

The model substitutes a device and module services under the playback driver.
It checks a delayed response, permanent silence, short or invalid returns,
duplicate and reordered heads, rollover, IRQ posts and polling, restart, XRUN,
stop and failed reset with a late DMA write. Byte swaps use the host ABI.
The node model captures the C probe's PCM bytes. These tests exercise no
emulated hardware.

## Direct acceptance

Build `distro_image` and `rootfs-ext4` with the matching SDK and the maintenance
console (`--native_console_login=n`). The full maintenance root includes
`/bin/audio-probe`. Login, desktop, release and rescue trees omit it.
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
