// A register window that can ignore the block driver's queue-enable write.
#include "drivers/virtio/transport.hpp"

#include <cassert>

namespace os::drivers
{
namespace
{
using namespace ok;
uptr refused{};

template <typename T>
void write(uptr, T);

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
} // namespace
} // namespace os::drivers

#include "drivers/virtio/block.cpp"

int main()
{
    using namespace os::drivers;
    Queue queue{};
    alignas(8) ok::u8 registers[256]{};
    const auto base = reinterpret_cast<ok::uptr>(registers);
    MmioTransport mmio;
    mmio.base_ = base;
    write<ok::u32>(base + 0x34, queue_size);
    refused = base + 0x44;
    assert(!mmio.setup(queue));
    mmio.legacy_ = true;
    assert(mmio.setup(queue));
    mmio.legacy_ = false;
    refused = 0;
    assert(mmio.setup(queue));
    assert(!mmio.setup(queue));

    PciTransport pci;
    pci.common_ = base;
    pci.notify_ = base + 128;
    pci.notify_length_ = 2;
    write<ok::u16>(base + 24, queue_size);
    refused = base + 28;
    assert(!pci.setup(queue));
    refused = 0;
    assert(pci.setup(queue));
}
