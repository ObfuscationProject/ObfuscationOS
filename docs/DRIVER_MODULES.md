# Driver modules

The distribution's device drivers are native kernel modules (WT2.5): ELF
relocatable objects built against the exported Kernel SDK, carried in the boot
archive and loaded at boot through the kernel's module loader
(`ObfuscationKernel/docs/modules/native-module-loader.md`). No driver is linked
into `distro_image` or the fixture images.

## Build

| Module | Sources | Device | Interface |
| --- | --- | --- | --- |
| `virtio-blk` | `drivers/virtio/block.cpp`, `block_module.cpp` | `virtio-blk0` (block) | `os.driver.block.v1` |
| `virtio-rng` | `drivers/virtio/rng.cpp`, `rng_module.cpp` | `virtio-rng0` (entropy) | `os.driver.entropy.v1` |
| `virtio-net` | `drivers/virtio/net.cpp`, `net_module.cpp` | `virtio-net0` (network) | `os.driver.ethernet.v1` |
| `virtio-gpu` | `drivers/display/virtio_gpu.cpp` | `virtio-gpu0` (display) | `ok.display.scanout.v1` |
| `ramfb` | `drivers/display/ramfb.cpp` | `ramfb0` (display) | `ok.display.scanout.v1` |
| `virtio-input` | `drivers/input/virtio_input.cpp` | `virtio-input0`, `virtio-input1` (input) | `ok.input.device.v1` |
| `ps2` | `drivers/input/ps2.cpp` | `ps2-keyboard0` (input) | `ok.input.device.v1` |

`module-<name>` object targets compile the sources with the SDK manifest's
`cxxflags`, `module_cxxflags` and `defines` (and `OS_VIRTIO_POLLING` when
configured). `driver-modules` calls `tools/kernel_sdk.py module`, which merges
each object set with `<triple>-ld -r` and the manifest's `module_ldflags`,
strips debug information, and refuses the module unless its `.ok_module`
descriptor carries the expected name and the SDK's ABI and every undefined
symbol is in the SDK's `module/exports.txt`. A driver that needs a kernel
function the kernel does not export fails here, at build time, not at boot.

The rescue tree stages the modules in `/lib/modules`, so the default boot
archive and every fixture archive built from that tree carry them. SimpleFS
images omit them.

## Interfaces

`drivers/module_interfaces.hpp` declares the interfaces the modules publish and
the boot glue consumes (`EntropyDriver`, `BlockDriver`, `EthernetDriver`).
The display and input modules implement the kernel's own driver interfaces
(`ok/display/device.hpp`, WT2.6) because the kernel, not the boot glue, calls
them; the glue only attaches their devices to seat0.
Both sides compile against the same SDK and these declarations; the kernel only
transports the object pointer and checks the interface name. They are virtual:
this is a runtime device boundary.

## Boot

1. The kernel mounts the boot archive as the root.
2. `ok_boot_filesystem` first calls `os::boot::preload_driver_modules()`: each
   module is loaded from `/lib/modules/<name>.okmod` and reported as
   `OK_DRIVER_MODULE name=<name> state=loaded|absent|failed`. A module whose
   init reports a missing device (`not_found`, `unsupported`) is unloaded by the
   kernel and reported `absent`; any other failure stops the boot.
3. The storage glue acquires `virtio-blk0` and mounts the root from it; the
   entropy glue acquires `virtio-rng0` and gives its source to POSIX; the
   System GUI runtime acquires `virtio-net0` when the network starts. Each
   reference is held for the rest of the boot, so the kernel refuses to unload
   those modules.
4. Debug images (kernel test points) also exercise the lifecycle on the real
   entropy device during preload: unload `virtio-rng` (its exit resets the
   device; the module's frames return), load it again (a fresh probe in fresh
   memory), and after the entropy glue holds the device, require the unload to
   be refused. The result is
   `OK_DRIVER_MODULE name=virtio-rng load=pass unload=pass reload=pass unload_refusal=pass`.

`scripts/qemu_distro.py --require-native` (`xmake qemu-distro --require-native`)
requires `virtio-blk` and `virtio-net` loaded, `virtio-rng` loaded or absent,
and on a debug kernel the virtio-rng cycle line; any `state=failed` or `=fail`
field fails the run.

## Display and input (WT2.6)

After the three Virtio drivers, `preload_driver_modules` loads `virtio-gpu`,
`ramfb`, `virtio-input` and `ps2` (a failure is reported `state=failed` but
does not stop the boot) and attaches `virtio-gpu0`, `ramfb0`,
`virtio-input0`, `virtio-input1` and `ps2-keyboard0` to the kernel's seat0
in that order, printing `OK_SEAT_DEVICE name=<device> node=<node>`. The
attach order numbers `/dev/displayN` and `/dev/input/eventN`. User space
reaches the devices only through the kernel UAPI (`ok/uapi/display.h`,
`ok/uapi/input.h`; kernel `docs/modules/display-input.md`): seat lease, dumb
buffers, present, vblank, input events. `apps/seatprobe` is the minimal
client.

- `virtio-gpu`: 2D, control queue polled; a 640x480 resource whose backing
  is module memory; `set_scanout` on activate, transfer and flush per
  present, scanout disabled on deactivate. No hardware vblank.
- `ramfb`: fw_cfg `etc/ramfb` (PC I/O ports; Arm, RISC-V and LoongArch virt
  MMIO); activate points the firmware at the module's 640x480 framebuffer.
  The kernel rescue console scans out through the same device and points it
  back when the lease ends.
- `virtio-input`: up to two Virtio input devices that nobody has claimed;
  the kernel rescue console keeps the first keyboard and mouse of a virt
  board (a claimed device has a nonzero status). Events are evdev numbered
  and pass through.
- `ps2`: the i8042 keyboard (scan code set 1 to evdev codes; mouse bytes are
  discarded). On the PC the kernel lends it the controller only while a lease
  holder reads input (`ok::display::lend_rescue_input`); Malta's i8042 is not
  used by the kernel.

Device coverage per profile in QEMU (`scripts/test_display_input.py` adds a
`virtio-gpu` and a seat keyboard bound to the GPU console to the usual
`qemu_distro.py` machine; scope=hardware means emulated devices):

| Profile | Machine | Displays the client presents on | Input devices it reads |
| --- | --- | --- | --- |
| i386, x86_64 | pc | `virtio-gpu0` (virtio-gpu-pci), `ramfb0` | `virtio-input0` (seat virtio-keyboard-pci), `ps2-keyboard0` (i8042, lent by the kernel) |
| aarch64, arm32 | virt | `virtio-gpu0` (virtio-gpu-device), `ramfb0` | `virtio-input0` (seat virtio-keyboard-device; the kernel keeps the first keyboard and mouse) |
| rv64, rv32 | virt | `virtio-gpu0` (virtio-gpu-device), `ramfb0` | `virtio-input0` (seat virtio-keyboard-device; the kernel keeps the first keyboard and mouse) |
| loongarch64 | virt | `virtio-gpu0` (virtio-gpu-pci), `ramfb0` | `virtio-input0` (seat virtio-keyboard-pci; the kernel keeps the first keyboard and mouse) |
| mips, mips64 | malta | `virtio-gpu0` (virtio-gpu-pci); no fw_cfg, so no ramfb | `virtio-input0` (seat virtio-keyboard-pci), `ps2-keyboard0` (Malta i8042) |
| ppc | ppce500 (`--native-profile`) | `virtio-gpu0` (virtio-gpu-pci); no fw_cfg, so no ramfb | `virtio-input0` (seat virtio-keyboard-pci); no i8042 |

Not covered, and why: ramfb needs fw_cfg, which Malta and ppce500 lack;
ppce500 has no i8042; no profile has a USB HID driver because there is no
xHCI driver module yet (USB HID stays a kernel model only, see below).

`scripts/test_display_input.py` runs `seatprobe` on the serial shell and
requires, per profile: the client presenting on every expected display with
`present=pass vblank=pass event=pass`, the isolation line (a child without
the lease is refused the lease, presenting and the parent's buffer), a QMP
screendump of each display showing the pattern's four quadrant colours,
KEY_A (code 30) read from the seat keyboard after a QMP key on the GPU
console and, where there is an i8042, KEY_B (48) from `ps2-keyboard0` after
an unbound QMP key, and ramfb showing the rescue console again after the
client released the lease.

## Shutdown

The clean-shutdown paths ask the published drivers: the storage owner checks
that the journalled root's device is the published `virtio-blk0` before its
preflight and reset; the entropy preflight and stop go through the published
`EntropyDriver` and require it to own the source POSIX holds; the network
preflight runs only when `virtio-net` was acquired.

## Limits

- Display and input modules are never unloaded at run time: seat0 holds
  their devices for the rest of the boot. There is no USB HID module (no xHCI
  driver), no PS/2 mouse device and no interrupt-driven input (devices are
  drained when seat0 reads them).

- `virtio-blk` has no exit (the root lives on it); `virtio-net`'s exit refuses
  while its link is active; neither is unloaded at run time.
- An entropy driver that bound its interrupt line can no longer be unloaded:
  the kernel refuses an unload while a bound handler lies in module memory.
- There is no user-space unload request. `kmodload` issues the
  `load_module` system call, whose kernel handler now routes ELF images to
  the native loader; that path is not part of the evidence for this
  worktree.
