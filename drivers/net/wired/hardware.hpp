#pragma once

#include <ok/arch/clock.hpp>
#include <ok/smp/kernel_work.hpp>
#include "rings.hpp"

namespace os::drivers::wired
{
enum class Mode
{
    poll,
    intx,
    msi,
    msix
};
using Mac = std::array<u8, 6>;

struct Registers
{
    uptr base{};

    u8 read8(u32 offset) const
    {
        return virtio::read<u8>(base + offset);
    }

    u16 read16(u32 offset) const
    {
        return virtio::read<u16>(base + offset);
    }

    u32 read(u32 offset) const
    {
        return virtio::read<u32>(base + offset);
    }

    void write8(u32 offset, u8 value)
    {
        virtio::write(base + offset, value);
    }

    void write16(u32 offset, u16 value)
    {
        virtio::write(base + offset, value);
    }

    void write(u32 offset, u32 value)
    {
        virtio::write(base + offset, value);
    }

    static Result<u64> now()
    {
        return arch::monotonic_nanoseconds();
    }

    static void pause()
    {
        smp::serve_while_polling();
    }
};

template <class Io, class Ready>
Status wait_for(Io& io, Ready ready, u64 limit = 100'000'000)
{
    auto start = io.now();
    if (!start)
    {
        return start.status();
    }
    for (u32 pass = 0; pass < (1u << 22); ++pass)
    {
        if (ready())
        {
            return {};
        }
        io.pause();
        auto now = io.now();
        if (!now)
        {
            return now.status();
        }
        if (now.value() - start.value() >= limit)
        {
            break;
        }
    }
    return Status::fault("NIC handshake timeout");
}

inline Mac station(u32 low, u32 high)
{
    return {
        static_cast<u8>(low),
        static_cast<u8>(low >> 8),
        static_cast<u8>(low >> 16),
        static_cast<u8>(low >> 24),
        static_cast<u8>(high),
        static_cast<u8>(high >> 8)
    };
}

template <class Io>
void base_address(Io& io, u32 offset, u64 bus)
{
    io.write(offset + 4, static_cast<u32>(bus >> 32));
    io.write(offset, static_cast<u32>(bus));
}
} // namespace os::drivers::wired
