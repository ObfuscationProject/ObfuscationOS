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

`module-<name>` object targets compile the sources with the SDK manifest's
`cxxflags`, `module_cxxflags` and `defines` (and `OS_VIRTIO_POLLING` when
configured). `driver-modules` calls `tools/kernel_sdk.py module`, which merges
each object set with `<triple>-ld -r` and the manifest's `module_ldflags`,
strips debug information, and refuses the module unless its `.ok_module`
descriptor carries the expected name and the SDK's ABI and every undefined
symbol is in the SDK's `module/exports.txt`. A driver that needs a kernel
function the kernel does not export fails here, at build time, not at boot.

The drivers take kernel locks since smp-scaling (the `block_request` gates and
the `device` locks), whose header-inline code keeps state in inline variables
(`ok::smp::lock_debug_cpus`, `check_cpus`, `spin_service` and others). Each
module object defines its own weak or unique copy; the kernel loader binds
those copies to the kernel's definitions when the kernel exports them, so a
driver's lock holds join the kernel's order checks and its serving gates serve
interrupts. Packaging therefore also refuses a module that defines an `ok::`
vague-linkage object (`nm` type `V` or `u`) missing from `module/exports.txt`:
such a copy would stay private to the module.

The rescue tree stages the modules in `/lib/modules`, so the default boot
archive and every fixture archive built from that tree carry them. SimpleFS
images omit them.

## Interfaces

`drivers/module_interfaces.hpp` declares the interfaces the modules publish and
the boot glue consumes (`EntropyDriver`, `BlockDriver`, `EthernetDriver`).
Both sides compile against the same SDK and these declarations; the kernel only
transports the object pointer and checks the interface name. They are virtual:
this is a runtime device boundary.

## Boot

1. The kernel mounts the boot archive as the root.
2. `ok_boot_filesystem` first calls `os::boot::preload_driver_modules()`: each
   module is loaded from `/lib/modules/<name>.okmod` and reported as
   `OK_DRIVER_MODULE name=<name> state=loaded|absent|failed`. A module whose
   init reports a missing device (`not_found`, `unsupported`) is unloaded by the
   kernel and reported `absent`; any other failure stops the boot. Preload then
   waits (bounded) until every online CPU has synchronized with the new module
   code (`arch::published_code_pending()`; on x86_64, aarch64 and rv64 the
   kernel's publication IPI makes the other CPUs synchronize) and reports
   `OK_DRIVER_MODULE code_sync=pass|fail online_cpus=<n>`.
   Preload also acquires the network device: its first user is a UDP or TCP
   call, which runs without the kernel lock, while the loader's device table
   is kernel-lock state (`check_bkl("module.acquire_device")`). Every driver
   is therefore acquired at boot under the lock, and the seams the free paths
   call (`block_driver()`, `entropy_driver()`, `ethernet_driver()`,
   `acquire_ethernet_driver()` after boot) only read the cached slot.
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

## Shutdown

The clean-shutdown paths ask the published drivers: the storage owner checks
that the journalled root's device is the published `virtio-blk0` before its
preflight and reset; the entropy preflight and stop go through the published
`EntropyDriver` and require it to own the source POSIX holds; the network
preflight runs only when `virtio-net` was acquired.

## Limits

- `virtio-blk` has no exit (the root lives on it); `virtio-net`'s exit refuses
  while its link is active; neither is unloaded at run time.
- An entropy driver that bound its interrupt line can no longer be unloaded:
  the kernel refuses an unload while a bound handler lies in module memory.
- There is no user-space unload request. `kmodload` issues the
  `load_module` system call, whose kernel handler now routes ELF images to
  the native loader; that path is not part of the evidence for this
  worktree.
