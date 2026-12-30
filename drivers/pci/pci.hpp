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
        return find_class(base, sub, interface, instance, [](const Function&) { return true; });
    }

    [[nodiscard]] ok::arch::PciFunction selector() const
    {
        return {slot_, function_};
    }

    template <class Match>
    ok::Status find_class(u8 base, u8 sub, u8 interface, usize instance, Match match)
    {
        if constexpr (!available)
        {
            static_cast<void>(base);
            static_cast<void>(sub);
            static_cast<void>(interface);
            static_cast<void>(instance);
            return ok::Status::not_found("PCI is not used on this platform");
        }
        if (pending_window())
        {
            return ok::Status::busy("PCI function still claimed");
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
                if (match(*this) && seen++ == instance)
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
        if (pending_window())
        {
            return ok::Status::busy("PCI function still claimed");
        }
        bars_ = {};
        sizes_ = {};
        auto result = configure_window(
            [&](BarWindow space)
            {
                if (auto status = place_bars(space, bars_, sizes_); !status)
                {
                    return status;
                }
                // Decode registers first. The host enables DMA after charging the rings.
                if (auto status = command(0x402); !status)
                {
                    return status;
                }
                return probe();
            }
        );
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

    [[nodiscard]] u8 devfn() const
    {
        return static_cast<u8>(slot_ * 8 + function_);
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
    ok::Status disable()
    {
        return command(0x400);
    }

    using Configuration::command;
    using Configuration::config16;
    using Configuration::config32;
    using Configuration::disable_bus_master;
    using Configuration::pending_window;
    using Configuration::restore_window;
    using Configuration::update_command;

private:
    std::array<uptr, 6> bars_{};
    std::array<u32, 6> sizes_{};
};

} // namespace os::drivers::pci
