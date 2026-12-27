// Model the function's sizing masks and command register, without touching MMIO.
#include "drivers/pci/pci.hpp"
#if defined(TEST_NET)
#include "drivers/virtio/net.cpp"
#elif defined(TEST_BLOCK)
#include "drivers/virtio/block.cpp"
#elif defined(TEST_RNG)
#include "drivers/virtio/rng.cpp"
#elif defined(TEST_DISPLAY)
#include "drivers/virtio/transport.hpp"
#endif

#include <cassert>

namespace ok::arch
{
std::array<u32, 64> regs{};
std::array<u32, 6> masks{};
unsigned writes{};
u16 last{};

u32 pci_config_read(PciFunction f, u16 offset)
{
    if (f.slot != 2 || f.function)
    {
        return 0xffffffff;
    }
    const auto value = regs[offset / 4];
    if (offset >= 16 && offset < 40 && value == 0xffffffff)
    {
        return masks[offset / 4 - 4];
    }
    return value;
}

void pci_config_write(PciFunction f, u16 offset, u32 value)
{
    assert(f.slot == 2 && !f.function && offset >= 16 && offset < 40);
    assert(!(regs[1] & 7));
    ++writes;
    last = offset;
    regs[offset / 4] = value;
}

void pci_config_update(PciFunction f, u16 offset, u32 clear, u32 set)
{
    assert(f.slot == 2 && !f.function && offset == 4 && !((clear | set) >> 16));
    last = offset;
    regs[1] = (regs[1] & ~clear) | set;
}
} // namespace ok::arch

int main()
{
    using namespace ok;
    using namespace ok::arch;
#if defined(TEST_NET)
    constexpr u32 id = 0x1041;
#elif defined(TEST_BLOCK)
    constexpr u32 id = 0x1042;
#elif defined(TEST_RNG)
    constexpr u32 id = 0x1044;
#elif defined(TEST_DISPLAY)
    constexpr u32 id = 0x1050;
#else
    constexpr u32 id = 0x000d;
#endif
    regs[0] = (id << 16) | 0x1af4;
    regs[1] = 0x80100147;
    regs[2] = 0x0c033000;
    regs[4] = 0x80000004;
    regs[5] = 3;
    regs[6] = 0x90000000;
    regs[7] = 0xc001;
    masks = {0xfffff004, 0xffffffff, 0xffe00000};
    regs[0x34 / 4] = 0x40;
    regs[0x40 / 4] = 0x01100009;
    regs[0x4c / 4] = 64;

#if defined(TEST_DISPLAY)
    os::drivers::virtio::PciTransport device;
    auto attach = [&] { return device.discover(id, 0); };
#elif defined(TEST_NET) || defined(TEST_BLOCK) || defined(TEST_RNG)
    os::drivers::PciTransport device;
    auto attach = [&] { return device.discover(); };
#else
    os::drivers::pci::Function device;
    auto attach = [&]
    {
        assert(device.find_class(0x0c, 3, 0x30, 0));
        return device.configure_bars();
    };
#endif
    const auto original = regs;
    assert(!attach() && writes);
    assert(last == 4 && regs == original);
    masks[2] = 0xffffe000;
#if defined(TEST_NET) || defined(TEST_BLOCK) || defined(TEST_RNG) || defined(TEST_DISPLAY)
    // Common config is valid, but notification and ISR capabilities are missing.
    writes = 0;
    assert(!attach() && writes && last == 4 && regs == original);
    assert(!device.common_ && !device.bars_[0] && !device.bar_sizes_[2]);
    regs[0x40 / 4] |= 0x5000;
    regs[0x50 / 4] = 0x02146409;
    regs[0x58 / 4] = 64;
    regs[0x5c / 4] = 4;
    regs[0x64 / 4] = 0x03107409;
    regs[0x6c / 4] = 68;
    regs[0x70 / 4] = 1;
    regs[0x74 / 4] = 0x04100009;
    regs[0x7c / 4] = 72;
    regs[0x80 / 4] = 8;
    assert(attach() && (regs[1] & 0x407) == 0x406);
    assert(device.common_ == (regs[4] & ~15u));
#else
    assert(!device.bar(0) && !device.bar_size(0));
    const auto refused = device.configure_bars(
        [&]
        {
            assert((regs[1] & 0x407) == 0x402 && device.bar(0));
            return Status::fault();
        }
    );
    assert(refused.code() == StatusCode::fault);
    assert(last == 4 && regs == original && !device.bar(0) && !device.bar_size(0));
    assert(attach() && (regs[1] & 0x407) == 0x402);
    assert(device.bar(0) == (regs[4] & ~15u));
#endif
    const auto end = pci_driver_slot(2) + pci_driver_slot_size;
    assert((regs[4] & ~15u) == end - 0x1000 && regs[6] == end - 0x4000);
    assert(!regs[5] && regs[7] == original[7] && last == 4);
    assert((regs[1] & ~0x407u) == (original[1] & ~0x407u));
}
