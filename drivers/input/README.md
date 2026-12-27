# OS input drivers (WT2.6)

Input drivers are native modules exposed to user space only through the
kernel's input UAPI (`ok/uapi/input.h`, `/dev/input/eventN`, read by the seat
lease holder). Each implements the kernel's `ok::display::InputDevice`
(`ok/display/device.hpp`) and publishes it with `ModuleDeviceClass::input` and
`ok.input.device.v1`; the kernel drains it into a bounded per-device queue
(512 events, drops counted) during seat service and reads.

At activation Virtio discards staged and device-side input, pending loss
and any undelivered marker under the queue lock. An ordinary zero poll
ends the seat's discard pass. Virtio checks the used ring even with an
interrupt pending. During a lease, staging overflow invalidates the
backlog. The driver reports loss to seat0 with a zero poll. A full
device queue can hide dropped releases, so the driver also discards that
batch and the backlog before reposting. This can cancel a burst even if
no event was lost. The next records start with SYN_DROPPED.

The PS/2 controller looks past batches of bytes for the other port. On USB
disconnect, HID drops undelivered records. With ABI 102 it reports the loss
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

Virtio input resets every claimed device on failed startup, including a
failure to publish a later input. Each reset waits for status zero. If any
device fails to stop, the loader retains the module and all its queues.
Exit refuses unload on an IRQ unbind or reset failure.

After observing used-index progress the harvester orders DMA reads before
loading the element or its eight-byte event. Each harvest covers one snapshot
within the posted credits. Short or long events signal loss. Excess
progress, duplicate IDs in a batch and unknown IDs signal loss and
retire the queue without publishing any reposts from that batch.
