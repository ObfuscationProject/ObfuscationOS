// Register-backed model. Substitute RAM for the windows normally found at boot.
#include "drivers/pci/window.hpp"
#include "drivers/virtio/reset.hpp"

#include <array>
#include <cassert>

#define private public
#include "drivers/virtio/transport.hpp"
#undef private

using namespace os::drivers::virtio;

namespace
{
Ring<8> ring;

template <typename Bus>
ok::Status setup(Bus& bus, u16 queue, u16 count = 8)
{
    return bus.setup(queue, count, ring.descriptors, &ring.available, &ring.used);
}

void queues()
{
    alignas(8) u8 registers[512]{};
    u16 doorbells[4]{};
    const auto base = reinterpret_cast<uptr>(registers);
    PciTransport pci;
    pci.common_ = base;
    pci.notify_ = reinterpret_cast<uptr>(doorbells);
    pci.notify_length_ = sizeof(doorbells);
    pci.notify_multiplier_ = 2;
    write<u16>(base + 18, 4);
    write<u16>(base + 24, 8);
    write<u16>(base + 30, 2);
    assert(!pci.notify(2) && !pci.notify(4) && !pci.notify(65535));
    assert(!setup(pci, 4) && !setup(pci, 2, 0) && !setup(pci, 2, 3));
    write<u16>(base + 18, 2);
    assert(!setup(pci, 2));
    write<u16>(base + 18, 4);
    pci.notify_multiplier_ = 0xffffffff;
    assert(!setup(pci, 2) && !pci.notify(2));
    pci.notify_multiplier_ = 2;
    assert(setup(pci, 2));
    assert(!setup(pci, 2));
    for (u16 number : {0, 1, 3})
    {
        // Selecting a new queue exposes its own ready bit and notification offset.
        write<u16>(base + 28, 0);
        write<u16>(base + 30, number);
        assert(setup(pci, number));
    }
    for (u16 number = 0; number < 4; ++number)
    {
        doorbells[number] = 0xffff;
        assert(pci.notify(number));
        assert(little(doorbells[number]) == number);
    }
    pci.status(0);
    assert(!pci.notify(2));
    write<u16>(base + 28, 0);
    write<u16>(base + 30, 4);
    assert(!setup(pci, 1) && !pci.notify(1));
    write<u16>(base + 30, 1);
    assert(setup(pci, 1) && pci.notify(1));

    MmioTransport mmio;
    mmio.base_ = base;
    write<u32>(base + 0x34, 8);
    assert(!setup(mmio, 4) && !mmio.notify(4) && !mmio.notify(2));
    for (u16 number = 0; number < 4; ++number)
    {
        write<u32>(base + 0x44, 0);
        assert(setup(mmio, number) && mmio.notify(number));
        assert(read<u32>(base + 0x50) == number);
    }
    mmio.status(0);
    assert(!mmio.notify(3));
}
} // namespace

int main()
{
    queues();
}
