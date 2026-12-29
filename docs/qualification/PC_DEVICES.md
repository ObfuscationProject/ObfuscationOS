# PC devices

## Scope

The PCI profiles are i386, x86_64, loongarch64, mips, mips64 and ppc.
On aarch64, arm32, rv64 and rv32 the current board mappings provide
no PCI configuration window. Expect absent xHCI and HDA there.
Virtio audio and the existing input devices retain their own transports.

The implementation uses the [xHCI 1.2b specification](https://cdrdv2-public.intel.com/625472/625472_xHCI_Rev1_2b.pdf),
[USB 2.0](https://www.usb.org/document-library/usb-20-specification)
and [USB 3.2](https://usb.org/usb-32-0) hub and device requests,
[HID 1.11](https://www.usb.org/sites/default/files/hid1_11.pdf),
[bulk-only transport](https://www.usb.org/sites/default/files/usbmassbulk_10.pdf),
[UAS](https://usb.org/document-library/usb-attached-scsi-protocol-uasp-v10-and-adopters-agreement),
[Audio 1.0](https://www.usb.org/sites/default/files/audio10.pdf),
[Audio 2.0](https://www.usb.org/sites/default/files/Audio2_with_Errata_and_ECN_through_Apr_2_2025.pdf)
and [Intel HD Audio 1.0a](https://www.intel.com/content/dam/www/public/us/en/documents/product-specifications/high-definition-audio-specification.pdf).

## Hosted checks

Use the matching exported SDK for the xmake targets `pc-devices-test`,
`hid-report-test` and `usb-hotplug-test`. The Python wrappers use
`OK_TEST_KERNEL_SDK`. The two PC models in `tests/tools/test_desktop_drivers.py`
cover class transports and the HDA controller. Check the launcher separately
with `tests/tools/test_qemu_desktop.py`.

- The hub model runs real host rings with two children, translates full-speed
  traffic through a high-speed hub, trips overcurrent and pulls the parent.
  Other cases disconnect during root setup and keep broken descriptors on
  the port past the retry limit.
- The class model mutates configuration bytes and exercises BOT, UAS with
  and without streams, capacity, read, write, sync, eject and a pull on
  each exchange. The ring model retains a disk reference over a pull and
  reconnect, then refuses the final flush and checks the controller stops.
  Separate cases exercise HID report layouts and USB audio completions.
- The codec model covers cycles, invalid lists, disconnection during verbs,
  amplifier commands and a jack changing state. The controller model
  checks DMA addresses, consumption and capture, bogus position, wrong
  response source, missed responses and reset refusal.

## Guest procedure

Build and stage the driver modules for each profile. Check SDK mismatch
rejection, module import validation, distribution linkage and rescue and
product boot archives. Include `intel-hda.okmod` in those archives and
omit it from SimpleFS. Use a maintenance root with `/bin/audio-probe` and
the serial `oksh` prompt. Set `OUT` to a new directory in ObfuscationEvidence.

```sh
python3 scripts/test_pc_devices_guest.py --arch "$ARCH" --qemu "$QEMU" \
    --kernel "$KERNEL" --rootfs "$ROOTFS" --device usb-audio --out "$OUT"
```

`--backend wav` captures what was played and compares it with the probe's
tone. QEMU's `intel-hda` keeps its registers in the target's byte order,
where the hardware is little-endian, so the HDA guests cannot run on ppc,
mips and mips64. The `usb-audio` guest passes on ppc.

Repeat with `hda-output` and `hda-duplex` and a fresh output directory on
each PCI board. The launcher uses snapshot drives. Check two disk-ready
messages, the configured device count, the input publication, the audio
attachment and the probe's 24,000 frames with drain and release. The four
MMIO boards run the absence case. Playback completion does not measure
the analog signal. The guest gate does not verify filesystem writes or
microphone samples.

For desktop integration also run the existing USB hotplug and tablet
guests. With the desktop launcher's PC options, use QMP to unplug the
tablet, a disk and then the whole hub during activity. Check held keys
and buttons are released and a new generation takes over. Check the UAS
disk remains independent. Test warm reboot, shutdown during playback,
and physical USB 2 single and multi-TT hubs and USB 3 hubs. Exercise speaker,
headphone and microphone transitions on real codecs. Use a loopback or
an external recorder to check channel order and long-running clock drift.

## Boundaries to join

- Boot acquires `ModuleDeviceClass::block` names `usb-block0` through
  `usb-block3` using `os.driver.block.v4` and lists them as `usb0` to
  `usb3` behind the other disks (`modules/boot/driver_modules.cpp`). A disk
  with sectors over 512 bytes is left out, and one plugged in later has no
  name in this boot. On installed systems the [Disks bridge](../STORAGE.md#removable-media)
  can use idle secondary disks in that initial inventory. The boot references last, so a pulled disk keeps its publication
  and fails, and its replacement gets another one. Hotplug still needs node
  notifications, mounts and a drain of the filesystem before the eject
  (flush, `stop_shutdown()`, then release the reference).
  A withdrawn generation cannot be reused while held. Verify old handles
  fail after a pull and cannot write a replacement. LUN zero is used,
  one command at a time. A ready disk gets 30 seconds per transfer, discovery
  one. A root on a USB disk keeps the controller running after the producers
  stopped, until the filesystem seal has ended the disk. UAS uses stream 1 at SuperSpeed. Transfers
  use 512 to 4096 byte power-of-two sectors and 4096 byte chunks.
- ABI 107 exposes one fixed playback format. The distribution controls
  `hda-controls` and `usb-audio` use `os.audio.controls.v1`. Serialize
  calls with the audio service. Capture needs a permission-checked
  user interface and routing in the sound service before applications
  can use it. HDA accepts `auto`, `speaker`, `headphones` or `line-out`
  with fallback to a present route. USB selection occurs at prepare.
  Late creation of a first playback node requires a kernel service join.
- USB service runs on seat polls. A system without a seat poller needs
  another serialized service source. Hotplug waits while no one polls.
  Hub and storage setup can hold the gate for bounded synchronous waits.
  At most eight slots, 12 interface records, 15 ports per hub and five
  downstream hops are represented. Up to eight scratchpad pages are
  available. A lost command completion can require a controller reset.
- The report driver publishes one keyboard, one relative pointer and
  one absolute pointer. It accepts eight report IDs, up to 64 bytes per
  input report and 60 simultaneous mapped keys. Touchpads require a
  relative mouse report. Native multitouch gestures are outside this path.
- USB audio supports 48 kHz mono or stereo 16-bit Type I PCM with up to
  one millisecond between packets. UAC2 requires a direct clock source.
  Packet scheduling uses the nominal rate. Explicit feedback clock
  tracking, complex clock selectors and vendor-specific codec initialization
  still require work.
