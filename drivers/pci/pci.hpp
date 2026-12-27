#pragma once

// PCI class discovery and BAR placement for driver modules.

#include <ok/interrupt/platform.hpp>
#include "config.hpp"

#include <array>

namespace os::drivers::pci
{
using ok::usize;

using ok::uptr;
inline constexpr bool available = ok::arch::pci_config_available();

class Function : private pci::Configuration
{
public:
    // The `instance`-th function with this class code (base, sub, interface).
    ok::Status find_class(u8 base, u8 sub, u8 interface, usize instance)
    {
        if constexpr (!available)
        {
            static_cast<void>(base);
            static_cast<void>(sub);
            static_cast<void>(interface);
            static_cast<void>(instance);
            return ok::Status::not_found("PCI is not used on this platform");
        }
        usize seen = 0;
        for (u8 slot = 0; slot < 32; ++slot)
        {
            for (u8 function = 0; function < 8; ++function)
            {
                slot_ = slot;
                function_ = function;
                if ((config32(0) & 0xffff) == 0xffff)
                {
                    continue;
                }
                const auto code = config32(8) >> 8;
                if (code != (u32{base} << 16 | u32{sub} << 8 | interface))
                {
                    continue;
                }
                if ((config32(4) & 0x406) == 0x406)
                {
                    continue; // Claimed by a driver of this distribution.
                }
                if (seen++ == instance)
                {
                    return ok::Status::success();
                }
            }
        }
        return ok::Status::not_found("no PCI function of this class");
    }

    // Places the memory BARs in the platform window of this slot.
    template <class Probe>
    ok::Status configure_bars(Probe probe)
    {
        bars_ = {};
        sizes_ = {};
        auto result = configure_window(
            [&](BarWindow space)
            {
                if (auto status = place_bars(space); !status)
                {
                    return status;
                }
                // Decode registers first. The host enables DMA after charging the rings.
                update_command(0, 0x402);
                return probe();
            }
        );
        commit_window();
        if (!result)
        {
            bars_ = {};
            sizes_ = {};
        }
        return result;
    }

    ok::Status configure_bars()
    {
        return configure_bars([] { return ok::Status{}; });
    }

    [[nodiscard]] uptr bar(u8 index) const
    {
        return index < 6 ? bars_[index] : 0;
    }

    [[nodiscard]] u32 bar_size(u8 index) const
    {
        return index < 6 ? sizes_[index] : 0;
    }

    [[nodiscard]] u16 vendor() const
    {
        return static_cast<u16>(config32(0));
    }

    [[nodiscard]] u16 device() const
    {
        return static_cast<u16>(config32(0) >> 16);
    }

    [[nodiscard]] ok::Result<ok::interrupt::PlatformLine> interrupt_line() const
    {
        const auto value = config32(0x3c);
        return ok::interrupt::pci_intx_line(slot_, static_cast<u8>(value >> 8), static_cast<u8>(value));
    }

    void enable_interrupts()
    {
        update_command(0x400, 0);
    }

    // Flush posted writes before releasing the controller's memory.
    void disable()
    {
        update_command(7, 0x400);
        static_cast<void>(config32(4));
    }

    using Configuration::config16;
    using Configuration::config32;
    using Configuration::disable_bus_master;
    using Configuration::update_command;

private:
    ok::Status place_bars(BarWindow space)
    {
        for (u8 bar = 0; bar < 6; ++bar)
        {
            const auto offset = static_cast<u16>(16 + bar * 4);
            const auto original = config32(offset);
            if (original & 1)
            {
                continue;
            }
            const bool wide = (original & 6) == 4;
            if ((original & 6) != 0 && !wide)
            {
                return ok::Status::unsupported("unsupported PCI BAR type");
            }
            u32 high_mask = 0xffffffff;
            if (wide)
            {
                if (bar == 5)
                {
                    return ok::Status::unsupported("PCI 64-bit BAR at the last slot");
                }
                config32(static_cast<u16>(offset + 4), 0xffffffff);
                high_mask = config32(static_cast<u16>(offset + 4));
                config32(static_cast<u16>(offset + 4), 0);
            }
            config32(offset, 0xffffffff);
            const auto mask = config32(offset) & ~u32(15);
            config32(offset, original);
            if (high_mask != 0xffffffff)
            {
                return ok::Status::unsupported("PCI BAR exceeds the 32-bit window");
            }
            if (!mask)
            {
                if (wide)
                {
                    ++bar;
                }
                continue;
            }
            const u32 size = ~mask + 1;
            const auto address = space.place(size);
            if (!address)
            {
                return ok::Status::unsupported("PCI BARs exceed the platform window");
            }
            bars_[bar] = map(address);
            sizes_[bar] = size;
            config32(offset, static_cast<u32>(address) | (original & 15));
            if (wide)
            {
                config32(static_cast<u16>(16 + (++bar) * 4), 0);
            }
        }
        return {};
    }

    static uptr map(uptr address)
    {
#if defined(__mips__)
        return static_cast<uptr>(static_cast<ok::i32>(address | 0xa0000000u));
#else
        return address;
#endif
    }

    std::array<uptr, 6> bars_{};
    std::array<u32, 6> sizes_{};
};

} // namespace os::drivers::pci
