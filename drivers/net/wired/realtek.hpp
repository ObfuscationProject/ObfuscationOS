#pragma once

#include "hardware.hpp"

namespace os::drivers::wired
{
template <class Io>
class Realtek
{
    static constexpr u32 command = 0x37, imr = 0x3c, isr = 0x3e, tcr = 0x40, rcr = 0x44;
    static constexpr u16 causes = 0x3f; // RX, TX, errors, descriptor starvation and link.
public:
    static constexpr u32 extent = 0xed;
    static constexpr u64 dma_mask = ~u64{};
    Io io{};

    bool supported(const Card&) const
    {
        return (io.read(tcr) & 0x34800000) == 0x30000000; // RTL8111B/8168B HWVERID
    }

    void mask()
    {
        io.write16(imr, 0);
        io.read16(imr);
    }

    void enable(Mode)
    {
        io.write16(imr, causes);
    }

    bool acknowledge(Mode)
    {
        const auto value = io.read16(isr);
        if (value == 0xffff || !(value & causes))
        {
            return false;
        }
        // The B register map has no interrupt throttle. Reopen after the service interval.
        mask();
        io.write16(isr, value & causes);
        return true;
    }

    Status reset(const Card&)
    {
        mask();
        io.write8(command, 0x10);
        if (auto s = wait_for(io, [&] { return !(io.read8(command) & 0x1c); }); !s)
        {
            return s;
        }
        mask();
        io.write16(isr, causes);
        return {};
    }

    Result<Mac> address()
    {
        return station(io.read(0), io.read(4));
    }

    Status configure(const Card&, Mac, u64 bus)
    {
        // Bus mastering stays off through the C+ / command / register sequence.
        io.write16(0xe0, io.read16(0xe0) & ~0x60);
        io.write8(command, 0x0c);
        base_address(io, 0x20, bus + offsetof(Pool, tx));
        base_address(io, 0xe4, bus + offsetof(Pool, rx));
        io.write16(0xda, max_frame + 4);
        io.write8(0xec, 12); // 128-byte units
        io.write(tcr, (3u << 24) | (4u << 8));
        io.write(8, ~u32{});
        io.write(12, ~u32{});
        io.write(rcr, (7u << 13) | (4u << 8) | 0xe); // station, multicast and broadcast
        return (io.read8(command) & 0x1c) == 0x0c ? Status{} : Status::fault("RTL engines disabled");
    }

    bool link() const
    {
        const auto value = io.read8(0x6c);
        return value != 0xff && (value & 2);
    }

    void kick(u32)
    {
        io.write8(0x38, 0x40);
    }

    void release(u32)
    {
    }
};
} // namespace os::drivers::wired
