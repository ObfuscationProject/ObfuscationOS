#pragma once

#include <ok/arch/pci_config.hpp>
#include "window.hpp"

#include <array>

namespace os::drivers::pci
{
using ok::u16;
using ok::u32;
using ok::u8;

// The kernel owns the selector and serializes updates across modules.
class Configuration
{
protected:
    u8 slot_{}, function_{};

    [[nodiscard]] u32 config32(u16 offset) const
    {
        return ok::arch::pci_config_read({slot_, function_}, offset);
    }

    void config32(u16 offset, u32 value)
    {
        ok::arch::pci_config_write({slot_, function_}, offset, value);
    }

    [[nodiscard]] u8 config_byte(u16 offset) const
    {
        return static_cast<u8>(config32(offset & 0xfc) >> ((offset & 3) * 8));
    }

    void config16(u16 offset, u16 value)
    {
        const auto shift = (offset & 2) * 8;
        ok::arch::pci_config_update({slot_, function_}, offset & 0xfc, 0xffffu << shift, u32{value} << shift);
    }

    void update_command(u16 clear, u16 set)
    {
        ok::arch::pci_config_update({slot_, function_}, 4, clear, set);
    }

    template <class Attach>
    ok::Status configure_window(Attach attach)
    {
        const auto window = slot_window(slot_, function_, [this](u16 offset) { return config32(offset); });
        if (!window)
        {
            return window.status();
        }
        const auto command = static_cast<u16>(config32(4));
        std::array<u32, 6> saved{};
        for (u16 index = 0; index < saved.size(); ++index)
        {
            saved[index] = config32(16 + index * 4);
        }
        update_command(7, 0);
        const auto status = attach(BarWindow{window.value()});
        if (!status)
        {
            // Never decode a partially restored 64-bit address.
            update_command(7, 0);
            for (u16 index = 0; index < saved.size(); ++index)
            {
                config32(16 + index * 4, saved[index]);
            }
            update_command(0x407, command & 0x407);
        }
        return status;
    }
};
} // namespace os::drivers::pci
