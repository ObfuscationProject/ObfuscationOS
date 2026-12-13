# OS input drivers (WT2.6)

Input drivers are native modules exposed to user space only through the
kernel's input UAPI (`ok/uapi/input.h`, `/dev/input/eventN`, read by the seat
lease holder). Each implements the kernel's `ok::display::InputDevice`
(`ok/display/device.hpp`) and publishes it with `ModuleDeviceClass::input` and
`ok.input.device.v1`; the kernel drains it into a bounded per-device queue
(64 events, drops counted) when seat0 reads it.

| Module | Source | Device | Profiles |
| --- | --- | --- | --- |
| `virtio-input` | `virtio_input.cpp` | up to two unclaimed Virtio input devices | all ten |
| `ps2` | `ps2.cpp` | i8042 keyboard (set 1 to evdev codes) | i386, x86_64 (lent by the kernel during a lease), mips, mips64 (Malta) |
| USB HID | none yet | needs an xHCI driver module | none |

Rules: the kernel rescue console keeps a kernel-side keyboard path so
diagnostics work without user space: the PC's i8042 (lent to `ps2` only while
a lease holder reads input) and the first Virtio keyboard and mouse of the
Arm, RISC-V and LoongArch virt boards (claimed at boot; `virtio-input` skips
devices whose status is set). The kernel's PS/2 and USB HID *model* drivers
in `src/driver` never drove hardware and remain model coverage there.
