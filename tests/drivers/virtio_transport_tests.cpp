// Register-backed model. Substitute RAM for the windows normally found at boot.
#include "drivers/pci/window.hpp"
#include "drivers/virtio/reset.hpp"

#include <array>
#include <cassert>

#define private public
#include "drivers/virtio/transport.hpp"
#undef private

using namespace os::drivers::virtio;

namespace ok::arch
{
std::array<u32, 64> registers{};
bool ignore_mask{}, refuse_disable{}, huge{};
u16 refuse_bar{};
u32 refuse_value{};

u32 pci_config_read(PciFunction f, u16 offset)
{
    assert(!(offset % 4));
    if (f.slot != 2 || f.function)
    {
        return ~u32{};
    }
    const auto value = registers.at(offset / 4);
    if (offset >= 16 && offset < 40 && value == ~u32{})
    {
        return offset == 16 ? (huge ? 4u : 0xfffff004u) : offset == 20 ? ~u32{} : 0;
    }
    return value;
}

void pci_config_write(PciFunction f, u16 offset, u32 value)
{
    assert(f.slot == 2 && !f.function && offset >= 16 && offset < 40 && !(registers[1] & 7));
    if (offset != refuse_bar || value != refuse_value)
    {
        registers.at(offset / 4) = value;
    }
}

void pci_config_update(PciFunction f, u16 offset, u32 clear, u32 set)
{
    assert(f.slot == 2 && !f.function && offset == 4 && !(set >> 16));
    if (refuse_disable && clear == 7)
    {
        return;
    }
    registers[1] = (registers[1] & ~clear) | (ignore_mask ? set & ~0x400u : set);
}
} // namespace ok::arch

namespace
{
Ring<8> ring;

void rollback()
{
    using ok::arch::registers;
    PciTransport pci;
    registers[0] = 0x10591af4;
    registers[1] = 0x00100043;
    registers[4] = 0xabcdef04;
    registers[5] = 0x12345678;
    registers[1] |= 0x406;
    assert(pci.discover(0x1059, 0).code() == ok::StatusCode::unsupported);
    registers[0] = 0x10521af4;
    assert(pci.discover(0x1052, 0).code() == ok::StatusCode::not_found);
    registers[0] = 0x10591af4;
    registers[1] = 0x00100043;
    const auto before = registers;
    assert(!pci.discover(0x1059, 0) && registers == before);
    registers[0x34 / 4] = 0x40;
    for (u32 i = 0; i < 4; ++i)
    {
        const auto cap = (0x40 + i * 20) / 4;
        registers[cap] = 9 | ((i == 3 ? 0 : 0x54 + i * 20) << 8) | (20u << 16) | ((i + 1) << 24);
        registers[cap + 2] = i * 64;
        registers[cap + 3] = 64;
    }
    const auto original = registers;
    using namespace ok::arch;
    huge = true;
    assert(!pci.discover(0x1059, 0) && registers == original);
    huge = false;
    refuse_disable = true;
    assert(!pci.discover(0x1059, 0) && pci.pending_window());
    refuse_disable = false;
    assert(pci.restore_window() && registers == original);
    refuse_bar = 20;
    refuse_value = 0;
    assert(!pci.discover(0x1059, 0) && registers == original);
    refuse_bar = 16;
    refuse_value = pci_driver_slot(2) + pci_driver_slot_size - 4096 + 4;
    assert(!pci.discover(0x1059, 0) && registers == original);
    refuse_bar = 0;
    assert(pci.discover(0x1059, 0));
    refuse_bar = 20;
    refuse_value = original[5];
    assert(!pci.restore_window() && pci.pending_window() && !(registers[1] & 7));
    assert(!pci.discover(0x1059, 0));
    refuse_bar = 0;
    assert(pci.restore_window() && registers == original);
    ok::arch::ignore_mask = true;
    assert(!pci.discover(0x1059, 0) && registers == original);
    ok::arch::ignore_mask = false;
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
        assert(pci.discover(0x1059, 0) && !registers[5] && (registers[1] & 0x406) == 0x406);
        pci.enable_interrupts();
        ok::arch::ignore_mask = true;
        assert(!pci.mask_interrupts());
        ok::arch::ignore_mask = false;
        assert(pci.mask_interrupts());
        assert(pci.restore_window() && registers == original);
    }
}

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
    // A reserved BAR, an I/O representation and a second supported capability.
    space[0x34 / 4] = 0x90;
    capability(0x90, 0xa4, 2, 0, 4);
    space[0x94 / 4] = 7;
    capability(0xa4, 0x40, 2, 0, 4);
    space[0xa8 / 4] = 1;
    assert(load() && pci.notify_ == base + 64);
    space[0x34 / 4] = 0x40;
    capability(0x7c, 0, 4, 20, 12);
    assert(!load());
    capability(0x7c, 0, 4, 64, 4);
    assert(!load());
    capability(0x7c, 0, 4, 72, 4);
    assert(!load());
    capability(0x7c, 0, 4, 73, 4);
    assert(load() && !pci.configuration().write32(0, 1));
    capability(0x54, 0x68, 2, 54, 2);
    assert(!load());
    capability(0x54, 0x68, 2, 65, 2);
    assert(!load());
    capability(0x54, 0x68, 2, 64, 8);
    space[0x54 / 4 + 4] = 1;
    assert(!load());
    space[0x54 / 4 + 4] = 2;
    capability(0x40, 0x54, 1, 1, 56);
    assert(!load());
    capability(0x40, 0x54, 1, 0, 56);
    auto capacity = [&]
    {
        PciCapabilities caps;
        assert(caps.load([&](u16 offset) { return space.at(offset / 4); }, pci.bars_, pci.bar_sizes_));
        return caps.has_capacity();
    };
    capability(0x7c, 0, 4, 256, 7);
    assert(!capacity());
    assert(load() && !pci.configuration().write32(4, 1));
    capability(0x7c, 0, 4, 257, 8);
    assert(!capacity());
    capability(0x7c, 0, 4, 256, 8);
    assert(capacity());
    assert(load() && pci.configuration().write32(4, 1));
    assert(read<u32>(base + 260) == 1 && !pci.configuration().write32(0xfffffffc, 1));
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
    assert(load() && pci.common_ == base);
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
    assert(config.write32(4, 0x10203040) && read<u32>(base + 260) == 0x10203040);
    assert(!config.write32(2, 1) && !config.write32(256, 1));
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

void startup()
{
    struct Device
    {
        u8 state;
        u8 refused{};

        u8 status() const
        {
            return state;
        }

        void status(u8 value)
        {
            state = value ^ refused;
        }
    };

    for (bool legacy : {false, true})
    {
        const u8 negotiated = legacy ? 3 : 11;
        Device device{negotiated};
        assert(start_device(device, legacy) && device.state == (negotiated | 4));
        for (u8 mask : {1, 2, 4, 8, 64, 128})
        {
            Device refused{negotiated, mask};
            assert(!start_device(refused, legacy));
        }
        Device failed{static_cast<u8>(negotiated | 64)};
        assert(!start_device(failed, legacy) && failed.state == (negotiated | 64));
    }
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
    rollback();
    startup();
    queues();
    configuration();
}
