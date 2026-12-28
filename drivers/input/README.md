# OS input drivers (WT2.6)

Input drivers are native modules exposed to user space only through the
kernel's input UAPI (`ok/uapi/input.h`, `/dev/input/eventN`, read by the seat
lease holder). Each implements the kernel's `ok::display::InputDevice`
(`ok/display/device.hpp`) and publishes it with `ModuleDeviceClass::input` and
`ok.input.device.v2`; the kernel drains it into a bounded per-device queue
(512 events, drops counted) during seat service and reads.

At activation Virtio discards staged input, a snapshot of device-side
completions, pending loss and any undelivered marker under the queue lock.
A zero poll confirms an empty backlog and ends the seat's discard of input
from before the lease. Virtio checks the used ring even with an interrupt
pending. Exhausting every posted buffer can hide missed releases, so the
driver discards that batch and the backlog before reposting. This can cancel
a burst even if no event was lost. An invalid event or staging overflow
discards the backlog too. The next poll reports the loss to the seat and
returns zero. The following polls deliver SYN_DROPPED and modifier releases
before the input that came after the loss.

The PS/2 controller reads up to 128 bytes per interrupt. A poll can read a
second batch when only the other port has delivered input. If the controller
still has data and the requested port has produced no records, an empty
SYN_REPORT yields the lock without signalling an empty backlog.

On USB disconnect, HID drops undelivered records. It reports the loss
to the seat first, so native windows can cancel the device's grabs. The next
poll delivers the loss marker and releases of that device's held codes
before input from a replacement.

| Module | Source | Device | Profiles |
| --- | --- | --- | --- |
| `virtio-input` | `virtio_input.cpp` | up to four unclaimed Virtio input devices, absolute axes included (`virtio-tablet`) | all ten |
| `ps2` | `ps2.cpp` | i8042 keyboard (set 1 to evdev codes) and mouse | i386, x86_64 (lent by the kernel during a lease), mips, mips64 (Malta) |
| `usb-hid` | `../usb/usb_hid.cpp` | USB boot keyboard and mouse, and a tablet (absolute X and Y from its report descriptor), through the `xhci` host module | i386, x86_64, loongarch64, mips, mips64, ppc |

On xHCI, HID reserves persistent input nodes within the remaining seat
capacity, even for initially absent devices. While a lease is held, polling
detects root-port replacement. A loss marker lets the compositor release
keys and cancel presses that have no remaining owner. An open node can
receive another device of the same kind. The current SDK cannot
detach a seat node. See [USB input hotplug](../../docs/DRIVER_MODULES.md#usb-input-hotplug)
for the limits and required kernel interface.

Rules: the kernel rescue console keeps a kernel-side keyboard path so
diagnostics work without user space: the PC's i8042 (lent to `ps2` only while
a lease holder reads input) and the first Virtio keyboard and mouse of the
Arm, RISC-V and LoongArch virt boards (claimed at boot; `virtio-input` skips
devices whose status is set). The kernel's PS/2 and USB HID *model* drivers
in `src/driver` never drove hardware and remain model coverage there.
Ctrl+Alt+Backspace on any seat device is the kernel's rescue chord: it
revokes the lease and gives the displays and the lent i8042 back to the
rescue console.

Every staged record carries its poll or interrupt origin through short
reads, including SYN records and loss recovery. USB reports are polled.
The kernel posts the counts returned by the handler after it releases
the queue lock.

Virtio input reposts every consumed buffer. The kernel enables notifications
and checks the ring again under the same lock. Seat polling recovers up to
one ring of missed completions without acknowledging a bound interrupt. Its IRQ binding reports only
records successfully staged during that callback. Polling, lease changes,
empty shared interrupts and dropped events add no wake records.

On i386 and x86_64 the first PC lease borrows the rescue controller with
its IRQ enables and three- or four-byte mouse protocol intact. The module
shares both firmware-routed ISA lines 1 and 12 across leases. Either line
can drain both ports under one lock. The callback reports the surviving
keyboard and pointer records separately through its binding. Polling covers
an unavailable pair. Returning the last loan leaves pending bytes for
rescue, even if no interrupt arrived. Each handoff carries the remaining
mouse payload and E0 or Pause tail lengths. The next owner skips those
bytes on the corresponding port, even across another short loan. Malta uses polling only and configures
its own three-byte stream. It saves the firmware configuration byte before
changing the controller and restores it on failed setup, stop or unload.
Virtio input resets every claimed device on failed startup, including a
failure to publish a later input. Each reset waits for status zero. If any
device fails to stop, the loader retains the module and each uncertain queue.
Exit resets every device before withdrawing any names. Failed IRQ removal,
reset or PCI restoration blocks unload. A retry skips already withdrawn names.

After observing used-index progress the harvester orders DMA reads before
loading the element or its eight-byte event. Each harvest covers one snapshot
within the posted credits. Short or long events signal loss. Excess
progress, duplicate IDs in a batch and unknown IDs signal loss and
retire the queue without publishing any reposts from that batch.
