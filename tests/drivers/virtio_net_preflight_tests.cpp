// Exercise the driver's final inspection with RAM in place of the status register.
#include "drivers/virtio/io.hpp"

namespace ok::arch
{
inline bool clock_ready{};
inline void (*at_reset)(){};
} // namespace ok::arch

namespace os::drivers::virtio
{
template <>
inline void write<ok::u8>(uptr address, ok::u8 value)
{
    if (!value && ok::arch::at_reset)
    {
        ok::arch::at_reset();
    }
    if (value || ok::arch::clock_ready)
    {
        *reinterpret_cast<volatile ok::u8*>(address) = value;
    }
}
} // namespace os::drivers::virtio

#include "drivers/virtio/net.cpp"

#include <cassert>

namespace ok::interrupt
{
void post_event(EventSource)
{
    assert(false);
}

bool platform_irqs_started()
{
    return false; // The carrier test polls without a line.
}

void drive_events(EventSource)
{
    assert(false);
}

Status bind_device_irq(DeviceBinding&, IrqLine, IrqTrigger)
{
    assert(false);
    return Status::fault();
}

Result<PlatformLine> pci_intx_line(u8, u8, u8)
{
    assert(false);
    return Status::fault();
}

Status unbind_device_irq(DeviceBinding&)
{
    assert(false);
    return Status::fault();
}
} // namespace ok::interrupt

namespace ok::arch
{
// This transport is already attached. Stop must not roll back its BARs.
void pci_config_update(PciFunction, u16, u32, u32)
{
    assert(false);
}

u32 pci_config_read(PciFunction, u16)
{
    assert(false);
    return 0;
}

void pci_config_write(PciFunction, u16, u32)
{
    assert(false);
}

Result<u64> monotonic_nanoseconds()
{
    if (!clock_ready)
    {
        return Status::fault();
    }

    return u64{1};
}
} // namespace ok::arch

int main()
{
    using namespace os::drivers;
    using namespace ok;

    u32 registers[64]{};
#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
    transport.base_ = reinterpret_cast<uptr>(registers);
#else
    transport.common_ = reinterpret_cast<uptr>(registers);
#endif
    transport.status(15);
    auto& device = virtio_net_device();
    owner = &device;
    device.active_ = true;
#if !defined(__aarch64__) && !defined(__arm__) && !defined(__riscv)
    // Offset 6 is the link status; ISR bit 1 announces a change of it.
    u32 configuration[2]{};
    u32 cause{};
    transport.device_ = reinterpret_cast<uptr>(configuration);
    transport.device_length_ = sizeof(configuration);
    transport.isr_ = reinterpret_cast<uptr>(&cause);
    const auto link = [&](bool up) { configuration[1] = little(up ? 1u << 16 : 0u); };
    assert(device.poll_transmit() && device.carrier());
    device.reports_carrier_ = true;
    assert(device.poll_transmit() && !device.carrier());
    link(true);
    assert(device.poll_transmit() && device.carrier());
    // With an interrupt, only a configuration change reads it again.
    network_events.bound_.store(1);
    link(false);
    assert(device.poll_transmit() && device.carrier());
    configuration_changed.store(0);
    cause = little(1u);
    assert(acknowledge() == 1 && device.poll_transmit() && device.carrier());
    cause = little(2u);
    assert(acknowledge() == 2 && device.poll_transmit() && !device.carrier());
    link(true);
    assert(device.poll_transmit() && !device.carrier());
    assert(acknowledge() == 2 && device.poll_transmit() && device.carrier());
    network_events.bound_.store(0);
    device.reports_carrier_ = false;
#endif
    assert(tx.ownership.publish(0, 72) && tx.ownership.publish(1, 72));
    usize pending{};
    for (unsigned i = 0; i < 65536; ++i)
    {
        assert(device.shutdown_transmit_idle(pending).code() == StatusCode::would_block && pending == 2);
    }
    assert(device.shutdown_preflight());

    assert(tx.ownership.owns(0) && tx.ownership.owns(1));
    auto& used = tx.ring.used;
    used.ring[0] = {little(u32{1}), 0};
    used.index = little(u16{1});
    assert(device.shutdown_preflight());
    used.index = little(u16{2});
    used.ring[1] = used.ring[0];
    assert(device.shutdown_preflight().code() == StatusCode::fault);
    used.ring[1] = {0, little(u32{1})};
    assert(device.shutdown_preflight().code() == StatusCode::fault);
    used.ring[1] = {};
    assert(device.shutdown_preflight());
    used.index = little(u16{3});
    assert(device.shutdown_preflight().code() == StatusCode::fault);
    used.index = 0;
    transport.status(79);
    assert(device.shutdown_capability());
    assert(!device.shutdown_preflight());
    transport.status(15);
    assert(tx.ownership.count() == 2 && !tx.ownership.consumed());

    // The live drain can return one credit before giving up the other.
    used.index = little(u16{1});
    assert(device.shutdown_transmit_idle(pending).code() == StatusCode::would_block && pending == 1);
    assert(device.shutdown_preflight() && tx.ownership.owns(0) && !tx.ownership.owns(1));
    used.index = little(u16{2});
    used.ring[1] = used.ring[0];
    assert(device.shutdown_preflight().code() == StatusCode::fault);
    used.ring[1] = {};
    assert(device.shutdown_preflight() && device.shutdown_preflight());
    assert(tx.ownership.consumed() == 1 && tx.ownership.owns(0));
    assert(!device.stop() && !device.shutdown_preflight());
    assert(tx.ownership.count() == 1 && tx.ownership.owns(0) && owner == &device);
    arch::clock_ready = true;
    assert(device.stop() && !transport.status() && !tx.ownership.count() && !owner);

    // A valid prefix followed by a bad ID arrives as stop starts its reset.
    transport.status(15);
    owner = &device;
    device.active_ = true;
    assert(tx.ownership.publish(0, 72) && tx.ownership.publish(1, 72));
    assert(device.shutdown_preflight() && device.shutdown_preflight());
    arch::at_reset = []
    {
        tx.ring.used.ring[0] = {little(u32{1}), 0};
        tx.ring.used.ring[1] = {little(u32{queue_size}), 0};
        tx.ring.used.index = little(u16{2});
    };
    assert(device.stop().code() == StatusCode::fault && !transport.status());
}
