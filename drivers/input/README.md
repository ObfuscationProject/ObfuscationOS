# OS input drivers (WT2.6)

Input drivers are native modules exposed to user space only through the
kernel's input UAPI (`ok/uapi/input.h`, `/dev/input/eventN`, read by the seat
lease holder). Each implements the kernel's `ok::display::InputDevice`
(`ok/display/device.hpp`) and publishes it with `ModuleDeviceClass::input` and
`ok.input.device.v1`; the kernel drains it into a bounded per-device queue
(512 events, drops counted) when seat0 reads it.

A zero poll confirms an empty backlog and ends the discard of input from
before the lease. Virtio checks the used ring even with an interrupt pending.
The PS/2 controller looks past batches of bytes for the other port. A USB
disconnect discards the device's staged records and previous state and reports
loss to the seat once, so the seat can release that device's held keys and
buttons. Empty polls and ordinary transfer errors leave held input alone.

| Module | Source | Device | Profiles |
| --- | --- | --- | --- |
| `virtio-input` | `virtio_input.cpp` | up to four unclaimed Virtio input devices, absolute axes included (`virtio-tablet`) | all ten |
| `ps2` | `ps2.cpp` | i8042 keyboard (set 1 to evdev codes) and mouse | i386, x86_64 (lent by the kernel during a lease), mips, mips64 (Malta) |
| `usb-hid` | `../usb/usb_hid.cpp` | USB boot keyboard and mouse, and a tablet (absolute X and Y from its report descriptor), through the `xhci` host module | i386, x86_64, loongarch64, mips, mips64, ppc |

Rules: the kernel rescue console keeps a kernel-side keyboard path so
diagnostics work without user space: the PC's i8042 (lent to `ps2` only while
a lease holder reads input) and the first Virtio keyboard and mouse of the
Arm, RISC-V and LoongArch virt boards (claimed at boot; `virtio-input` skips
devices whose status is set). The kernel's PS/2 and USB HID *model* drivers
in `src/driver` never drove hardware and remain model coverage there.
Ctrl+Alt+Backspace on any seat device is the kernel's rescue chord: it
revokes the lease and gives the displays and the lent i8042 back to the
rescue console.
