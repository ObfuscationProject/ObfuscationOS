#pragma once

#include <ok/arch/direct.hpp>
#include <ok/arch/pci_config.hpp>
#include "window.hpp"

#include <array>
#include <type_traits>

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
        if (pending_)
        {
            return ok::Status::busy("PCI rollback pending");
        }
        const auto window = slot_window(slot_, function_, [this](u16 offset) { return config32(offset); });
        if (!window)
        {
            return window.status();
        }
        command_ = static_cast<u16>(config32(4));
        for (u16 index = 0; index < saved_.size(); ++index)
        {
            saved_[index] = config32(16 + index * 4);
        }
        pending_ = true;
        update_command(7, 0);
        auto status =
            (config32(4) & 7) ? ok::Status::fault("PCI decoding still enabled") : attach(BarWindow{window.value()});
        if (!status)
        {
            if (auto restored = restore_window(); !restored)
            {
                return restored;
            }
        }
        return status;
    }

    bool pending_window() const
    {
        return pending_;
    }

    ok::Status command(u16 value)
    {
        update_command(0x407, value);
        const auto current = config32(4);
        return current != ~u32{} && (current & 0x407) == value ? ok::Status{}
                                                               : ok::Status::fault("PCI command rejected");
    }

    ok::Status disable_bus_master()
    {
        // A failed halt rules out restoring firmware's DMA permission.
        command_ &= ~u16{4};
        update_command(4, 0);
        return config32(4) & 4 ? ok::Status::fault("PCI bus master still active") : ok::Status{};
    }

    ok::Status restore_window()
    {
        if (!pending_)
        {
            return {};
        }
        // Never decode a partially restored 64-bit address.
        update_command(7, 0);
        if (config32(4) & 7)
        {
            return ok::Status::fault("PCI rollback still decoding");
        }
        for (u16 index = 0; index < saved_.size(); ++index)
        {
            config32(16 + index * 4, saved_[index]);
        }
        for (u16 index = 0; index < saved_.size(); ++index)
        {
            if (config32(16 + index * 4) != saved_[index])
            {
                return ok::Status::fault("PCI BAR restore failed");
            }
        }
        if (auto status = command(command_ & 0x407); !status)
        {
            return status;
        }
        pending_ = false;
        return {};
    }

    ok::Status place_bars(BarWindow space, std::array<ok::uptr, 6>& bars, std::array<u32, 6>& sizes)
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
            if (wide && bar == 5)
            {
                return ok::Status::unsupported("PCI 64-bit BAR at the last slot");
            }
            const auto high = static_cast<u16>(offset + 4);
            config32(offset, ~u32{});
            if (wide)
            {
                config32(high, ~u32{});
            }
            const auto mask = config32(offset) & ~u32{15};
            if (wide && (!mask || config32(high) != ~u32{}))
            {
                return ok::Status::unsupported("PCI BAR exceeds the 32-bit window");
            }
            if (!mask)
            {
                config32(offset, original);
                continue;
            }
            const u32 size = ~mask + 1;
            const auto address = space.place(size);
            if (!address)
            {
                return ok::Status::unsupported("PCI BARs exceed the platform window");
            }
            const auto value = static_cast<u32>(address) | (original & 15);
            config32(offset, value);
            if (wide)
            {
                config32(high, 0);
            }
            if (config32(offset) != value || (wide && config32(high) != 0))
            {
                return ok::Status::fault("PCI BAR programming rejected");
            }
            bars[bar] = map(address);
            sizes[bar] = size;
            if (wide)
            {
                ++bar;
            }
        }
        return {};
    }

    // Where the CPU reaches a BAR of the driver windows.
    static ok::uptr map(ok::uptr address)
    {
#if defined(__mips__)
        return static_cast<ok::uptr>(static_cast<ok::i32>(address | 0xa0000000u));
#else
        return ok::arch::pc_device_offset + address;
#endif
    }

private:
    std::array<u32, 6> saved_{};
    u16 command_{};
    bool pending_{};
};

template <class Transport>
bool pending(const Transport& transport)
{
    if constexpr (requires { transport.pending_window(); })
    {
        return transport.pending_window();
    }
    return false;
}

template <class Transport>
ok::Result<bool> rollback_probe(Transport& transport)
{
    if constexpr (requires { transport.restore_window(); })
    {
        if (pending(transport))
        {
            if (auto status = transport.restore_window(); !status)
            {
                return status;
            }
            transport = {};
            return true;
        }
    }
    return false;
}
} // namespace os::drivers::pci
