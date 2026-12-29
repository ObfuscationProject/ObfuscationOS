# PCI Ethernet on Astra 4

These are native ELF driver modules. The evidence here is hosted only.
Run the guest and board checks below before claiming device support.

## Selection and scope

Configure xmake with `--wired_nics=all` or one of the module names below.
`none` is the default. It builds and stages no wired objects and performs
no additional PCI scan. An all-family archive pays for all four files
but loads only the matching module. The scan uses the SDK's bus 0
configuration accessors in slot and function order, class 02:00:00.
Both boot and module probe use `drivers/net/wired/cards.hpp`.
Only one Ethernet device can supply the current network service.

| Module | Vendor | PCI device IDs in hex | Programming path |
| --- | --- | --- | --- |
| e1000 | 8086 | 100e | 82540EM, legacy descriptors, EERD fallback if RAR0 was not loaded |
| e1000e | 8086 | 10d3 | 82574L, legacy descriptors and PCIe master drain |
| e1000e | 8086 | 153a, 153b | I217 LM/V, PCH host MAC |
| e1000e | 8086 | 1559, 155a, 15a0 through 15a3 | I218 LP, H and Wildcat Point, PCH host MAC |
| e1000e | 8086 | 156f, 1570, 15b7, 15b8 | I219 LP and H, PCH host MAC |
| igb | 8086 | 1533, 1539, 10c9 | I210 copper, I211 and 82576, queue zero and advanced descriptors |
| rtl8168 | 10ec | 8168 | RTL8111B/8168B only, revision 01 and TCR bits 29, 28, 26, 23 equal to 1, 1, 0, 0 |

The drivers need a D0 function with usable memory BARs in the SDK slot
window, a valid station address and firmware-configured copper PHY
autonegotiation. The 82576 is the one exception: if its link is down after
the MAC reset, the driver takes the PHY semaphore shared with firmware and
restarts copper autonegotiation. It leaves the PHY alone in SerDes mode,
while management blocks PHY resets, or if firmware holds the semaphore.
The integrated rows share the documented host reset,
SLU, DRV_LOAD and RAR0 path. They skip discrete PCIe master-disable and
MSI-X programming. The driver declines LCD power-down and leaves shared
receive addresses, PHY reset, management ownership and flash untouched.
There is no wake from ultra-low power, PHY patching, ME handoff, SerDes,
SR-IOV VF or blank-NVM provisioning. Later I219 IDs and Realtek steppings
requiring other PHY or MAC initialization remain unsupported. Do not
substitute RTL8139, which uses another descriptor protocol.

With no match, or an unsupported probe with a clean rollback, boot keeps
`virtio-net`. An actual wired probe failure is reported before disk root
selection. Boot retains the published device through shutdown and uses
the same module name for inventory. There is no live migration between
NICs. Existing static-peer, routed probe and netd DHCP policy still apply.

## Ownership and progress

- A charged coherent allocation holds 32 RX descriptors, 16 TX descriptors
  and one 2048-byte buffer per descriptor. CPU alignment, bus alignment,
  length and the inclusive end of the address range are checked before
  programming either ring. The SDK provides the uncached alias on Malta.
  Both controller protocols have high address words. Buffer pointers are
  derived only from the CPU ledger, never from device writeback.
- The network service gate is the only ring writer. TX copies 14 through
  1514 bytes into a free slot. At most eight are outstanding, matching
  the kernel executor and leaving Intel head and tail distinguishable.
  Intel TX publishes through TDT. Intel RX holds back the RDT slot.
  Realtek publishes OWN last and wraps only at EOR. Aligned volatile
  32-bit little-endian words avoid torn 64-bit ownership accesses.
  `ok::arch::dma_barrier()` orders data and descriptor fields before OWN,
  fields and OWN before the doorbell, and DD or cleared OWN before CPU
  consumption. RX finishes copying before reposting. A short caller
  buffer retains the packet. Errored frames and whole fragment chains
  are discarded. Realtek lengths include the four-byte FCS. Intel strips it.
- Station unicast, broadcast and multicast for IPv6 are enabled. No
  promiscuous unicast, VLAN stripping, IP or transport checksum offload,
  or segmentation is requested. Ethernet v4 exchanges complete frames
  without checksum or segmentation metadata. The stack owns these operations.
- Interrupts acknowledge causes and post the network event. A one-shot
  module timer also posts for lost interrupts. Intel uses ITR or EITR0.
  RTL8111B masks its causes after service until the next 1 ms interval.
  The service samples carrier, withholds TX credit while unplugged and
  reports the state to the kernel with each transmit poll (IFF_RUNNING).
  The driver logs changes and maintains frame, byte, error, drop, reset
  and carrier counters. Stop logs low 32 bits of frame and error totals.
- Only DD tells that an igb transmit is done: its writeback replaces the
  address and length. The other TX rings keep them, and the driver compares.
- A pending TX ledger with no progress for five seconds, or corrupt
  descriptor identity, triggers bounded recovery. Interrupts are masked
  and detached, the controller reset is acknowledged and PCI bus mastering
  is disabled before reuse. Outstanding frames count as abandoned.
  A reset or detach failure retains the DMA charge and refuses restart.
  Shutdown samples TX without recovery, checks the owner, stops production
  and releases the mapping and pool in the module stop phase. A failed
  BAR restore can be retried without touching a disabled register window.
  Debug reload occurs after a real hardware probe and before the service
  holds its boot-lifetime reference. ABI 107 has no user-space hot reload.

## SDK boundary

No kernel files change. All ten profiles keep the same module sources.
The ABI 107 SDK exposes PCI on i386, x86_64, loongarch64, mips, mips64
and ppc. It advertises no configuration access or PCI window on aarch64,
rv64, rv32 or arm32. Those builds use the existing Virtio fallback.
For boards with a PCI host the smallest change is to implement the
existing contracts below for that platform.

1. In `ok/arch/pci_config.hpp`, return true from
   `ok::arch::pci_config_available()` and implement the exported
   `pci_config_read(PciFunction,u16)`, `pci_config_write(PciFunction,u16,u32)`
   and `pci_config_update(PciFunction,u16,u32,u32)` for bus 0.
   Serialize configuration transactions and return CPU-order words.
2. In `ok/arch/pci_window.hpp`, provide the mapped, uncached identity
   aperture in `pci_driver_window<Architecture>()` so `pci_driver_slot(u8,bool)`
   can assign 1 MiB per slot. In `ok/interrupt/platform.hpp`, provide
   `ok::interrupt::pci_intx_line(u8 device,u8 pin,u8 line)` returning the
   routed platform line and trigger, or a failure for polling.
3. For a NIC behind a bridge, the current two-field `PciFunction` cannot
   name the bus. Extend it with trailing `u8 bus{0}` and provide
   `ok::arch::pci_driver_slot(PciFunction,bool)` for a collision-free
   forwarded aperture and `ok::interrupt::pci_intx_line(arch::PciFunction,u8,u8)`
   for swizzled routing. This needs coordinated SDK and OS bridge enumeration.
   The current scanner cannot qualify add-in cards behind a root port.

ABI 107 has no safe vector allocator. The OS implements single-vector
MSI-X table setup, 32/64-bit MSI and INTx fallback in `interrupts.hpp`.
With this SDK the vector requests return unsupported and use INTx or
polling. To enable them, add one hashed header `ok/interrupt/pci_message.hpp`
and export the following function through the SDK module table.

```cpp
#include <ok/arch/pci_config.hpp>
#include <ok/interrupt/platform.hpp>
namespace ok::interrupt
{
struct PciMessage { u64 address; u16 data; };
Result<PciMessage> bind_pci_message(DeviceBinding& binding, arch::PciFunction function, bool wide);
}
```

Allocate one routable edge vector for this requester, subject to the
same gate and handler lifetime checks as `bind_device_irq`. Return the
bus address and data to write, below 4 GiB when `wide` is false. Do no
device configuration. Failure leaves the binding untouched. Once the OS
has disabled messages, existing `unbind_device_irq(DeviceBinding&)` must
drain pending delivery and callbacks before recycling the vector. A busy
return retains ownership. Rebuild and admit a matching SDK and modules
together. The include guard will enable the allocator.

## Checks for the caller

Run hosted tests with `OK_TEST_KERNEL_SDK` set to a validated export.
From `tests/tools` run

```sh
python3 -B -m unittest test_desktop_drivers.DesktopDrivers.test_wired \
  test_desktop_drivers.DesktopDrivers.test_wired_boot \
  test_desktop_drivers.DesktopDrivers.test_wired_irq \
  test_desktop_drivers.DesktopDrivers.test_wired_order test_wired_guest \
  test_rootfs_profiles.RootfsProfileTests.test_wired_modules_follow_boot_selection
```

The PCI model drives production init, publish, queue programming, control
and teardown. It injects bad lengths and addresses, missing interrupts,
out-of-order completions, a stopped queue, failed reset, frozen clock,
unplug/replug, DMA range errors, unbind and BAR rollback failures. A
second model forces the big-endian conversion path and defers payload
visibility until the acquire fence. These checks cannot measure physical
ordering, PHY negotiation, cache behavior or real interrupt routing.

For each architecture, supply its debug SDK, matching SysToolchain and
[static net-services build](NET_SERVICES.md). Keep its pinned musl
sysroot and compiler available to build the fixture-only listener.
Use a fresh external evidence directory and a writable TMPDIR.

```sh
xmake f -y -a "$ARCH" -m debug --kernel_sdk="$SDK" --systoolchain_dir="$TOOLS" \
  --wired_nics=all --net_services_build="$SERVICES" --net_services_manifest_sha256="$PIN" \
  --net_services_supervised=n
xmake -y -b driver-modules
xmake -y -b rootfs-simplefs
xmake -y -b net-services-dhcp-fixture-image
b="build/$ARCH/debug"
for nic in e1000 e1000e igb rtl8139
do
  python3 -B scripts/test_wired_net.py --arch "$ARCH" --model "$nic" --qemu "$QEMU" \
    --kernel "$b/fixtures/net-services-dhcp/distro/kernel.bin" \
    --package "$b/fixtures/net-services/package" --rootfs "$b/rootfs.simplefs.img" \
    --output "$EVIDENCE/$ARCH-$nic" || exit 1
done
```

Run the guest loop on PCI-capable SDK boards with those QEMU models.
It requires the requested PCI identity, debug unload/reload, selected
module, an applied DHCP lease, checked ICMP echo, guest-initiated HTTP
with SHA-256, QMP unplug and reconnect with carrier markers and ping,
a host-initiated TCP challenge to the musl listener and IPv6 HTTP.
It verifies TCP checksums in both directions. The RTL8139 run only
checks PCI identity and Virtio fallback with the RTL8168 module present.
QEMU lacks RTL8168. Use physical 8111B/8168B, PCH, I210 and I211 boards
for bring-up, cable changes, sustained transfers, power transitions and
shutdown. Check the selected module's owner and loss counts at shutdown.
On each release profile also build the distribution, verify the rescue
and product archive inventories, inspect image linkage, and run desktop
and default Virtio regression gates. Keep receipts in ObfuscationEvidence.

## Public programming references

The implementation uses the register descriptions and descriptor layouts
in the [Intel 8254x software developer’s manual](https://device.report/m/fdaea0677b998eaab154159288ef2ab8957a219af447762ac97a04436914b4aa),
[82574 datasheet](https://www.mouser.com/pdfdocs/82574datasheet.pdf),
[82576EB datasheet](https://www.intel.de/content/dam/www/public/us/en/documents/datasheets/82576eb-gigabit-ethernet-controller-datasheet.pdf),
[I210 datasheet](https://cdrdv2-public.intel.com/333016/333016%20-%20I210_Datasheet_v_3_7.pdf)
and [I211 datasheet](https://www.intel.com/content/www/us/en/content-details/333017/intel-ethernet-controller-i211-datasheet.html).
For integrated controllers see [I217](https://www.mouser.com/pdfdocs/i217datasheet.pdf),
[I218](https://www.mouser.com/datasheet/2/612/i218-ethernet-connection-datasheet-275854.pdf)
and [I219](https://cdrdv2-public.intel.com/612523/ethernet-connection-i219-datasheet.pdf).
The [Realtek RTL8111B/8168B register sheet](https://people.freebsd.org/~wpaul/RealTek/RTL8111B_8168B_Registers_DataSheet_1.0.pdf)
covers PCI configuration, registers, command/status descriptors and the
initialization sequence in appendix A. [QEMU’s igb model](https://www.qemu.org/docs/master/system/devices/igb.html)
represents 82576.
