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

void configuration()
{
    alignas(8) u8 registers[512]{};
    const auto base = reinterpret_cast<uptr>(registers);
    std::array<u32, 64> space{};
    space[1] = 1u << 20;
    space[0x34 / 4] = 0x40;
    auto capability = [&](u8 at, u8 next, u8 type, u32 offset, u32 bytes)
    {
        space[at / 4] = 9 | (u32{next} << 8) | (20u << 16) | (u32{type} << 24);
        space[at / 4 + 2] = offset;
        space[at / 4 + 3] = bytes;
    };
    capability(0x40, 0x54, 1, 0, 56);
    capability(0x54, 0x68, 2, 64, 8);
    capability(0x68, 0, 3, 72, 1);
    PciTransport pci;
    pci.bars_[0] = base;
    pci.bar_sizes_[0] = sizeof(registers);
    auto load = [&] { return pci.load_caps([&](u16 offset) { return space.at(offset / 4); }); };
    std::array<u32, 3> values{};
    assert(load());
    assert(!pci.configuration().load(0, values) && !pci.configuration().write8(0, 1));
    capability(0x68, 0x7c, 3, 72, 1);
    capability(0x7c, 0, 4, 256, 11);
    assert(load() && !pci.configuration().load(0, values));
    capability(0x7c, 0, 4, 256, 12);
    assert(load());
    auto config = pci.configuration();
    assert(config.write8(11, 0xaa) && !config.write8(12, 0xbb));
    assert(!config.load(1, values) && !config.load(0xfffffffc, values));
    write<u32>(base + 256, 0x12345678);
    write<u32>(base + 260, 9);
    assert(config.load(0, values) && values[0] == 0x12345678 && values[1] == 9 && values[2] == 0xaa000000);
    for (u32 offset : {0, 52, 60, 64, 72})
    {
        capability(0x7c, 0, 4, offset, 12);
        assert(!load());
    }
    capability(0x7c, 0, 1, 256, 56);
    assert(!load());
    capability(0x7c, 0, 4, 256, 12);
    capability(0x54, 0x68, 2, 63, 8);
    assert(!load());
    capability(0x54, 0x68, 2, 64, 8);
    space[0x64 / 4] = 3;
    assert(!load());
    space[0x64 / 4] = 0;
    capability(0x7c, 0, 4, 504, 12);
    assert(!load());
    capability(0x7c, 0, 4, 256, 12);
    space[0x7c / 4] = 9 | (12u << 16) | (4u << 24);
    assert(!load());

    MmioTransport mmio;
    assert(!mmio.configuration().load(0, values));
    mmio.base_ = base;
    write<u32>(base + 4, 2);
    config = mmio.configuration();
    assert(config.load(0, values) && values[0] == 0x12345678);
    assert(config.load(244, values) && !config.load(248, values));
    assert(!config.write8(256, 1) && !config.write8(~u32{0}, 1));

    write<u32>(base + 4, 1);
    config = mmio.configuration();
    assert(config.generation == 0);
    assert(config.load(0, values) && values[0] == 0x12345678);

    write<u32>(base + 4, 3);
    assert(!mmio.configuration().load(0, values));
    u32 reads{}, previous = 42;
    assert(!read_legacy(previous, [&] { return ++reads; }));
    assert(reads == 16 && previous == 42);
    reads = 0;
    assert(read_legacy(previous, [&] { return ++reads < 3 ? reads : 7u; }));
    assert(reads == 4 && previous == 7);

    u32 generation{}, samples{}, output{};
    auto sample = [&]
    {
        if (!samples)
        {
            ++generation;
        }
        return ++samples;
    };
    assert(read_stable(output, [&] { return generation; }, sample) && output == 2);
    assert(!read_stable(output, [&] { return ++generation; }, sample));
    assert(samples == 10 && output == 2);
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
    constexpr u64 dma = 0x123456780000ull;
    assert(pci.setup_dma(2, 8, dma, dma + 128, dma + 4096));
    assert(read<u32>(base + 32) == 0x56780000 && read<u32>(base + 36) == 0x1234);
    assert(read<u32>(base + 40) == 0x56780080 && read<u32>(base + 44) == 0x1234);
    assert(read<u32>(base + 48) == 0x56781000 && read<u32>(base + 52) == 0x1234);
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
    write<u32>(base + 0x44, 0);
    assert(mmio.setup_dma(3, 8, dma, dma + 128, dma + 4096));
    assert(read<u32>(base + 0x80) == 0x56780000 && read<u32>(base + 0x84) == 0x1234);
    assert(read<u32>(base + 0x90) == 0x56780080 && read<u32>(base + 0x94) == 0x1234);
    assert(read<u32>(base + 0xa0) == 0x56781000 && read<u32>(base + 0xa4) == 0x1234);
}
} // namespace

int main()
{
    queues();
    configuration();
}
