// Hosted model of the PCI window check (drivers/pci/window.hpp) over a bus of
// recorded configuration registers. No hardware is touched.
#include "../../drivers/pci/pci.hpp"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <utility>

using ok::u16;
using ok::u32;
using ok::u64;
using ok::u8;

namespace ok::arch
{
unsigned reads, writes, updates;
u16 reg;
u32 data, cleared;

u32 pci_config_read(PciFunction f, u16 offset)
{
    assert(f.slot == 9 && f.function == 3 && offset == 0x3c);
    ++reads;
    return 0xabcdef12;
}

void pci_config_write(PciFunction f, u16 offset, u32 value)
{
    assert(f.slot == 9 && f.function == 3 && offset == 0x10 && value == 0xf8000000);
    ++writes;
}

void pci_config_update(PciFunction f, u16 offset, u32 clear, u32 set)
{
    assert(f.slot == 9 && f.function == 3);
    ++updates;
    reg = offset;
    cleared = clear;
    data = set;
}
} // namespace ok::arch

namespace
{
struct Probe : os::drivers::pci::Configuration
{
    void exercise()
    {
        using namespace ok::arch;
        slot_ = 9;
        function_ = 3;
        assert(config_byte(0x3d) == 0xef && config_byte(0x3f) == 0xab);
        config32(0x10, 0xf8000000);
        config16(4, 0x406);
        assert(reg == 4 && cleared == 0xffff && data == 0x406);
        config16(0x42, 0x8765);
        assert(reg == 0x40 && cleared == 0xffff0000 && data == 0x87650000);
        update_command(0x400, 0);
        assert(reg == 4 && cleared == 0x400 && !data);
        assert(reads == 2 && writes == 1 && updates == 3);
    }
};

constexpr u64 window = 0xe0200000, mib = 0x100000; // The caller is slot 2 of a PC.

struct Bus
{
    struct Function
    {
        std::array<u32, 64> registers{};
    };

    std::map<std::pair<u8, u8>, Function> functions;
    u8 slot{2}, function{0};

    Function& add(u8 at, u8 number, u32 id, u32 header = 0)
    {
        auto& added = functions[{at, number}];
        added.registers[0] = id;
        added.registers[1] = 0x00100002; // Memory decoding on, capabilities bit set.
        added.registers[3] = header << 16;
        return added;
    }

    static void bar(Function& function, unsigned index, u32 base, u32 size, u32 type = 0)
    {
        function.registers[4 + index] = base | type;
        assert(!(base & (size - 1)));
    }

    u32 read(u16 offset)
    {
        const auto found = functions.find({slot, function});
        return found == functions.end() ? 0xffffffff : found->second.registers[offset / 4];
    }

    bool free()
    {
        const auto before = functions;
        const bool result =
            os::drivers::pci::range_is_free(slot, function, window, mib, [&](u16 offset) { return read(offset); });
        if (slot != 2 || function != 0)
        {
            std::puts("selectors not restored"), std::exit(1);
        }
        for (const auto& [at, one] : before)
        {
            if (functions.at(at).registers != one.registers)
            {
                std::puts("registers not restored"), std::exit(1);
            }
        }
        return result;
    }

    // Where slot 2's driver puts its BARs; 0 when it is refused.
    u64 place()
    {
        const auto chosen = os::drivers::pci::slot_window(slot, function, [&](u16 offset) { return read(offset); });
        if (!chosen && chosen.status().code() != os::drivers::pci::window_covered)
        {
            std::puts("wrong status"), std::exit(1);
        }
        return chosen ? chosen.value() : 0;
    }
};

int failures;

void expect(bool holds, const char* what)
{
    if (!holds)
    {
        std::printf("FAIL %s\n", what), ++failures;
    }
}

Bus board()
{
    Bus bus;
    bus.add(0, 0, 0x12378086);
    bus.add(1, 0, 0x70008086, 0x80);
    bus.add(1, 1, 0x70108086);
    // The caller's own BAR may already be in its window.
    Bus::bar(bus.add(2, 0, 0x10421af4), 1, window, 0x1000);
    Bus::bar(bus.add(3, 0, 0x11111234), 0, 0xfd000000, 0x1000000, 8);
    return bus;
}
} // namespace

int main()
{
    Probe{}.exercise();
    for (bool spare : {false, true})
    {
        const auto base = ok::arch::pci_driver_slot(2, spare);
        os::drivers::pci::BarWindow space{base};
        expect(space.place(0x1000) == base + mib - 0x1000, "small BAR avoids the slot boundary");
        expect(space.place(0x4000) == base + mib - 0x8000, "second BAR aligned below the first");
        expect(!space.place(mib), "oversized aggregate refused");
        expect(space.place(mib / 2) == base && !space.place(16), "last fitting BAR consumes the remaining space");
    }
    {
        auto bus = board();
        expect(bus.free(), "a default PC");
    }
    {
        auto bus = board();
        bus.slot = 3;
        auto& neighbour = bus.functions[{2, 0}];
        neighbour.registers[1] |= 0x406;
        Bus::bar(neighbour, 1, window, 2 * mib);
        expect(bus.place() == 0xf8300000, "slot 2 firmware BAR covers slot 3");
        Bus::bar(neighbour, 2, 0xf8200000, 2 * mib, 4);
        expect(!bus.place(), "a wide BAR also covers the spare");
        Bus::bar(neighbour, 1, window + mib / 2, mib / 2);
        expect(bus.place() == window + mib, "alignment bounds the neighbour to its own slot");
    }
    for (const u32 type : {u32{8}, u32{12}}) // 32-bit and 64-bit prefetchable.
    {
        auto bus = board();
        Bus::bar(bus.functions[{3, 0}], 0, 0xe0000000, 0x10000000, type);
        expect(!bus.free(), "a 256 MiB BAR over the whole window");
    }
    {
        auto bus = board();
        Bus::bar(bus.functions[{3, 0}], 0, 0xe0000000, 0x100000, 8);
        expect(!bus.free() && bus.place() == 0xf8200000, "a foreign BAR of unknown size forces the spare");
        Bus::bar(bus.functions[{3, 0}], 0, 0xc0000000, 0x1000000, 8);
        expect(bus.free(), "a BAR reaching this slot would also cover the boot ROM");
        Bus::bar(bus.functions[{3, 0}], 0, 0xe0280000, 0x1000);
        expect(!bus.free(), "a small BAR inside the slot's MiB");
        bus.functions[{3, 0}].registers[1] &= ~2u;
        expect(bus.free(), "a BAR that does not decode");
    }
    {
        auto bus = board();
        Bus::bar(bus.functions[{3, 0}], 0, 0xe0000000, 0x10000000, 12);
        bus.functions[{3, 0}].registers[5] = 0xc0; // Above 4 GiB.
        expect(bus.free(), "a 64-bit BAR above 4 GiB");
    }
    {
        // A running device of slot 1 is below slot 2 and must not be probed.
        auto bus = board();
        Bus::bar(bus.functions[{1, 1}], 0, 0xe0100000, 0x1000);
        expect(bus.free(), "a running neighbour is only read");
    }
    {
        auto bus = board();
        bus.functions[{2, 0}].registers[3] = 0x800000;
        Bus::bar(bus.add(2, 1, 0x10441af4), 1, window + 0x4000, 0x1000);
        expect(!bus.free(), "another function of the caller's slot");
    }
    {
        auto bus = board();
        auto& bridge = bus.add(4, 0, 0x00011b36, 1);
        bridge.registers[8] = 0xe010e000; // 0xe0000000..0xe01fffff.
        bridge.registers[9] = 0x0001fff1; // Closed prefetchable window.
        expect(bus.free(), "a bridge window below the slot");
        bridge.registers[8] = 0xe020e000; // ..0xe02fffff.
        expect(!bus.free(), "a bridge window over the slot");
    }
    {
        auto bus = board();
        auto& host = bus.functions[{0, 0}];
        host.registers[0] = 0x29c08086;
        host.registers[0x60 / 4] = 0xb0000001; // SeaBIOS.
        expect(bus.free(), "Q35 configuration space at 0xb0000000");
        host.registers[0x60 / 4] = 0xe0000001; // OVMF.
        expect(!bus.free(), "Q35 configuration space over the window");
        host.registers[0x60 / 4] = 0xe0000000;
        expect(bus.free(), "Q35 configuration space switched off");
    }
    {
        constexpr u64 spare = 0xf8200000;
        auto bus = board();
        expect(bus.place() == window, "the first window of a default PC");
        Bus::bar(bus.functions[{3, 0}], 0, 0xe0000000, 0x10000000, 12);
        expect(bus.place() == spare, "the second window beside a 256 MiB BAR");
        // Slot 1 went there as well and may be running.
        Bus::bar(bus.add(4, 0, 0x10441af4), 1, 0xf8400000, 0x1000);
        bus.slot = 2;
        expect(bus.place() == spare, "neighbours in the second window");
        Bus::bar(bus.add(5, 0, 0x11111234), 0, 0xf8000000, 0x8000000, 8);
        expect(bus.place() == 0, "both windows covered");
    }
    if (!failures)
    {
        std::puts("OK_HOST pci_window=pass scope=model");
    }
    return failures != 0;
}
