#pragma once

#include <ok/arch/pci_config.hpp>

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
};
} // namespace os::drivers::pci
