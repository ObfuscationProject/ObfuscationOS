// A register window that can ignore the block driver's queue-enable write.
#include "drivers/virtio/io.hpp"

#include <cassert>

namespace os::drivers::virtio
{
using namespace ok;
uptr refused{};

template <>
void write<u16>(uptr address, u16 value)
{
    if (address != refused)
    {
        *reinterpret_cast<volatile u16*>(address) = virtio::little(value);
    }
}

template <>
void write<u32>(uptr address, u32 value)
{
    if (address != refused)
    {
        *reinterpret_cast<volatile u32*>(address) = virtio::little(value);
    }
}
} // namespace os::drivers::virtio

#include "drivers/virtio/block.cpp"

int main()
{
    using namespace os::drivers;
    using virtio::refused;
    using virtio::write;
    virtio::Ring<queue_size> queue{};
    alignas(8) ok::u8 registers[256]{};
    const auto base = reinterpret_cast<ok::uptr>(registers);
    MmioTransport mmio;
    mmio.base_ = base;
    write<ok::u32>(base + 0x34, queue_size);
    assert(mmio.queue_limit(0) == queue_size);
    refused = base + 0x44;
    assert(!mmio.setup(queue));
    mmio.legacy_ = true;
    assert(mmio.setup(queue));
    mmio.status(0);
    mmio.legacy_ = false;
    refused = 0;
    assert(mmio.setup(queue));
    assert(!mmio.setup(queue));

    PciTransport pci;
    pci.common_ = base;
    pci.notify_ = base + 128;
    pci.notify_length_ = 2;
    write<ok::u16>(base + 18, 1);
    write<ok::u16>(base + 24, queue_size);
    assert(pci.queue_limit(0) == queue_size && !pci.queue_limit(1));
    refused = base + 28;
    assert(!pci.setup(queue));
    refused = 0;
    assert(pci.setup(queue));
}
