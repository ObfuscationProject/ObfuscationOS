# OS display drivers (WT2.6)

Display drivers are native modules exposed to user space only through the
kernel's display UAPI (`ok/uapi/display.h`; kernel
`docs/modules/display-input.md`). Each implements the kernel's
`ok::display::ScanoutDevice` (`ok/display/device.hpp`) and publishes it with
`ModuleDeviceClass::display` and `ok.display.scanout.v1`; the boot glue
attaches it to seat0 (`docs/DRIVER_MODULES.md`).

| Module | Source | Device | Profiles |
| --- | --- | --- | --- |
| `virtio-gpu` | `virtio_gpu.cpp` | 2D virtio-gpu (virtio-mmio on Arm/RISC-V virt, virtio-pci elsewhere) | all ten |
| `ramfb` | `ramfb.cpp` | QEMU ramfb through fw_cfg | i386, x86_64, aarch64, arm32, rv64, rv32, loongarch64 |

The kernel keeps its text rescue console (ramfb console, VGA text) as a
kernel diagnostic; it is not a product display. A driver never parses
protocol bytes from user space and never owns scanout policy: the seat lease
holder presents, the kernel copies the buffer into the driver's framebuffer
and calls `flush`.

The kernel's former `VirtioGpuPciDisplayDriver` was a model that only counted
frames; it never drove a device. It remains in the kernel's debug suite as
model coverage; `virtio-gpu` here is the first driver that drives one.
