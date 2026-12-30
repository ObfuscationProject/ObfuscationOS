#pragma once

#include "hardware.hpp"

namespace os::drivers::wired
{
template <Family family, class Io>
class Intel
{
    static constexpr bool advanced = family == Family::igb;
    static constexpr bool legacy = family == Family::e1000;
    static constexpr u32 ctrl = 0, status = 8, ctrl_ext = 0x18, icr = 0xc0, ims = 0xd0, imc = 0xd8;
    static constexpr u32 rctl = 0x100, tctl = 0x400, ral = 0x5400, rah = 0x5404;
    static constexpr u32 rdbal = 0x2800, tdbal = 0x3800, rdt = 0x2818, tdt = 0x3818;
    static constexpr u32 reset_bit = 1u << 26, queue_enable = 1u << 25, driver_loaded = 1u << 28;
    static constexpr u32 causes = 0x000000d5;   // TX writeback, link, RX threshold, overrun and receive.
    static constexpr u32 extended = 0x01500000; // 82574 RxQ0, TxQ0, Other.
    static constexpr u32 interval = 256;        // 65.536 us.
public:
    static constexpr u32 extent = 0x5408;
    static constexpr u64 dma_mask = ~u64{};
    Io io{};

    bool supported(const Card& card) const
    {
        if (io.read(status) == ~u32{})
        {
            return false;
        }
        // Do not wake a powered-down management PHY behind firmware's back.
        if (card.integrated() && (io.read(ctrl) & (1u << 24)))
        {
            return false;
        }
        return true;
    }

    void mask()
    {
        io.write(imc, ~u32{});
        if constexpr (advanced)
        {
            io.write(0x1528, ~u32{}); // EIMC
        }
        io.read(status);
    }

    void enable(Mode mode)
    {
        if constexpr (advanced)
        {
            // Preserve unrelated causes on a shared line. Only MSI-X uses PBA and EIAME.
            io.write(0x1514, mode == Mode::msix ? 0xc0000001u : mode == Mode::msi ? 1u : 0u);
            io.write(0x1680, interval);
            io.write(0x1524, 1u << 31); // EIMS
        }
        else if (mode == Mode::msix)
        {
            io.write(ctrl_ext, io.read(ctrl_ext) | (1u << 31));
            io.write(0xe4, 0x80808); // IVAR, three valid entries point at vector zero.
            io.write(0xe8, interval);
        }
        else
        {
            io.write(0xc4, interval);
        }
        io.write(ims, causes | (!advanced && mode == Mode::msix ? extended : 0));
        io.read(status);
    }

    bool acknowledge(Mode mode)
    {
        const auto value = io.read(icr);
        if (value == ~u32{})
        {
            return false;
        }
        if (!advanced && mode == Mode::msix)
        {
            io.write(icr, value);
        }
        if constexpr (advanced)
        {
            io.read(0x1580); // EICR in single-vector mode
        }
        return value & (causes | (!advanced && mode == Mode::msix ? extended : 0));
    }

    Status reset(const Card& card)
    {
        mask();
        io.write(rctl, 0);
        io.write(tctl, 0);
        io.read(status);
        if (!legacy && !card.integrated())
        {
            io.write(ctrl, io.read(ctrl) | (1u << 2));
            if (auto s = wait_for(io, [&] { return !(io.read(status) & (1u << 19)); }); !s)
            {
                return s;
            }
        }
        io.write(ctrl, io.read(ctrl) | reset_bit);
        io.read(status);
        // Allow NVM autoload before touching the MAC or queue registers.
        auto start = io.now();
        if (!start)
        {
            return start.status();
        }
        auto result = wait_for(
            io,
            [&]
            {
                auto now = io.now();
                return now && now.value() >= start.value() && now.value() - start.value() >= 20'000'000
                       && !(io.read(ctrl) & reset_bit);
            }
        );
        if (!result)
        {
            return result;
        }
        mask();
        io.read(icr);
        if (!legacy)
        {
            io.write(ctrl_ext, io.read(ctrl_ext) & ~driver_loaded);
        }
        return {};
    }

    Result<Mac> address()
    {
        const auto low = io.read(ral), high = io.read(rah);
        if (high & (1u << 31))
        {
            return station(low, high);
        }
        if constexpr (legacy)
        {
            // The 82540 need not preload RAR0. Read the three individual NVM words.
            Mac mac{};
            for (u32 word = 0; word < 3; ++word)
            {
                io.write(0x14, 1 | (word << 8));
                if (auto s = wait_for(io, [&] { return io.read(0x14) & 16; }); !s)
                {
                    return s;
                }
                auto data = io.read(0x14);
                mac[2 * word] = static_cast<u8>(data >> 16);
                mac[2 * word + 1] = static_cast<u8>(data >> 24);
            }
            return mac;
        }
        return Status::unsupported("no provisioned receive address");
    }

    Status configure(const Card& card, Mac mac, u64 bus)
    {
        auto control = io.read(ctrl);
        control &= ~((3u << 11) | (3u << 27) | (1u << 30)); // PHY speed and duplex, no pause or VLAN insertion.
        if (!legacy && !card.integrated())
        {
            control &= ~(1u << 2);
        }
        if (legacy)
        {
            control |= 1u << 5; // ASDE
        }
        io.write(ctrl, control | (1u << 6));
        if (!legacy)
        {
            io.write(ctrl_ext, io.read(ctrl_ext) | driver_loaded);
        }
        const u32 low = mac[0] | u32{mac[1]} << 8 | u32{mac[2]} << 16 | u32{mac[3]} << 24;
        io.write(ral, low);
        io.write(rah, (1u << 31) | mac[4] | u32{mac[5]} << 8);
        io.write(0x5000, 0); // RXCSUM
        if constexpr (advanced)
        {
            io.write(0x2828, 0);
            io.write(0x3828, 0);
            if (auto s = queues(false); !s)
            {
                return s;
            }
            io.write(0x280c, (1u << 25) | 2); // One advanced packet buffer of 2 KiB.
        }
        base_address(io, rdbal, bus + offsetof(Pool, rx));
        io.write(rdbal + 8, sizeof(Pool::rx));
        io.write(rdbal + 16, 0);
        io.write(rdt, 0);
        base_address(io, tdbal, bus + offsetof(Pool, tx));
        io.write(tdbal + 8, sizeof(Pool::tx));
        io.write(tdbal + 16, 0);
        io.write(tdt, 0);
        if constexpr (advanced)
        {
            // One descriptor per writeback, no batching dependency at low load.
            io.write(0x2828, queue_enable | (1u << 16) | 8);
            io.write(0x3828, queue_enable | (1u << 16) | 8);
            if (auto s = queues(true); !s)
            {
                return s;
            }
        }
        else
        {
            io.write(0x3828, (1u << 24) | (1u << 16));    // descriptor granularity
            io.write(0x410, 8 | (8u << 10) | (6u << 20)); // copper inter-packet gap
        }
        // RAR0, broadcast and multicast for neighbour discovery. Strip FCS.
        io.write(rctl, (1u << 26) | (1u << 15) | (1u << 4) | 2);
        io.write(rdt, rx_count - 1);
        io.write(tctl, (64u << 12) | (15u << 4) | (1u << 3) | 2);
        if constexpr (advanced)
        {
            if (card.chip == Chip::eb && !link())
            {
                negotiate();
            }
        }
        return io.read(status) == ~u32{} ? Status::no_device() : Status{};
    }

    bool link() const
    {
        const auto value = io.read(status);
        return value != ~u32{} && (value & 2);
    }

    void kick(u32 tail)
    {
        io.write(tdt, tail);
    }

    void release(u32 index)
    {
        io.write(rdt, index);
    }

private:
    // The 82576 may come out of a MAC reset with its copper PHY idle. Ask for
    // a new negotiation under the PHY ownership that firmware also honors.
    // Without that ownership the PHY stays as it is: the link may still come
    // up by itself, and the periodic service reports it.
    void negotiate()
    {
        constexpr u32 mdic = 0x20, swsm = 0x5b50, sync = 0x5b5c, manc = 0x5820;
        constexpr u64 patience = 10'000'000;
        // Only the copper link mode, and not while management forbids it.
        if ((io.read(ctrl_ext) & (3u << 22)) || (io.read(manc) & (1u << 18)))
        {
            return;
        }
        const u32 port = (io.read(status) >> 2) & 3;
        if (port > 1)
        {
            return;
        }
        const u32 software = 2u << port, firmware = software << 16;
        // Reading SWSM takes its first bit; the second one is granted against firmware.
        const auto guarded = [&](auto action)
        {
            if (!wait_for(io, [&] { return !(io.read(swsm) & 1); }, patience))
            {
                return false;
            }
            const auto granted = [&]
            {
                io.write(swsm, io.read(swsm) | 2);
                return (io.read(swsm) & 2) != 0;
            };
            const bool done = wait_for(io, granted, patience) && action();
            io.write(swsm, io.read(swsm) & ~3u);
            return done;
        };
        const bool owned = guarded(
            [&]
            {
                const auto value = io.read(sync);
                if (value & firmware)
                {
                    return false;
                }
                io.write(sync, value | software);
                return true;
            }
        );
        if (!owned)
        {
            return;
        }
        // Clause 22 control register of PHY 1: enable and restart negotiation.
        io.write(mdic, (1u << 26) | (1u << 21) | 0x1200);
        static_cast<void>(wait_for(io, [&] { return (io.read(mdic) & (1u << 28)) != 0; }, patience));
        static_cast<void>(guarded(
            [&]
            {
                io.write(sync, io.read(sync) & ~software);
                return true;
            }
        ));
    }

    Status queues(bool enabled)
    {
        return wait_for(
            io,
            [&]
            {
                const auto rx = io.read(0x2828), tx = io.read(0x3828);
                return rx != ~u32{} && tx != ~u32{} && bool(rx & queue_enable) == enabled
                       && bool(tx & queue_enable) == enabled;
            }
        );
    }
};
} // namespace os::drivers::wired
