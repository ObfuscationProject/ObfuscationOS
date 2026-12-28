#pragma once

// Whether the MiB of bus address space the kernel gives a PCI slot
// (ok/arch/pci_window.hpp) is free. Firmware may have put a large BAR, a
// bridge window or the PCIe configuration window there: SeaBIOS places a
// 256 MiB VGA BAR at 0xe0000000. Two decoders of one address are undefined on
// real hardware, so a driver asks before it programs its BARs.
//
// The scan covers bus 0 and, through their bridge windows, the buses behind
// it. Only the owner may disable decoding and size a BAR.

#include <ok/arch/pci_window.hpp>
#include <ok/core/types.hpp>

namespace os::drivers::pci
{

// `slot` and `function` are the caller's selectors: `read` accesses
// the function they name. They hold their own values again on return.
template <typename Read>
[[nodiscard]] bool range_is_free(ok::u8& slot, ok::u8& function, ok::u64 first, ok::u64 size, Read&& read)
{
    using ok::u16;
    using ok::u32;
    using ok::u64;
    using ok::u8;
    const u8 own_slot = slot, own_function = function;
    const u64 end = first + size;
    const auto overlaps = [&](u64 base, u64 bytes) { return base < end && first < base + bytes; };
    const auto bar_overlaps = [&](u8 count)
    {
        if (!(read(u16{4}) & 2))
        {
            return false; // Decodes no memory.
        }
        for (u8 bar = 0; bar < count; ++bar)
        {
            const auto offset = static_cast<u16>(0x10 + bar * 4);
            const u32 value = read(offset);
            if (value & 1)
            {
                continue;
            }
            const bool wide = (value & 6) == 4 && bar + 1 < count;
            const bool high = wide && read(static_cast<u16>(offset + 4)) != 0;
            bar = static_cast<u8>(bar + (wide ? 1 : 0));
            const u64 base = value & ~u32{15};
            if (!base || high || base >= end)
            {
                continue;
            }
            if (base >= first)
            {
                return true;
            }
            // A BAR is aligned to its size, which bounds how far it can reach.
            u64 bound = base & (~base + 1);
            // A PC firmware BAR cannot span the fixed APIC and boot ROM mappings.
            if constexpr (
                ok::arch::configured_architecture() == ok::arch::Architecture::i386
                || ok::arch::configured_architecture() == ok::arch::Architecture::x86_64
            )
            {
                if (base + bound == (u64{1} << 32))
                {
                    bound /= 2;
                }
            }
            if (overlaps(base, bound))
            {
                return true;
            }
        }
        return false;
    };
    const auto taken = [&]
    {
        for (slot = 0; slot < 32; ++slot)
        {
            for (function = 0; function < 8; ++function)
            {
                const u32 id = read(u16{0});
                if ((id & 0xffff) == 0xffff)
                {
                    if (!function)
                    {
                        break;
                    }
                    continue;
                }
                const u32 header = read(u16{0x0c}) >> 16;
                if (slot != own_slot || function != own_function)
                {
                    const bool bridge = (header & 0x7f) == 1;
                    if (bar_overlaps(bridge ? 2 : (header & 0x7f) == 0 ? 6 : 0))
                    {
                        return true;
                    }
                    if (bridge && (read(u16{4}) & 2))
                    {
                        for (const u16 offset : {u16{0x20}, u16{0x24}}) // Memory, then prefetchable memory.
                        {
                            const u32 window = read(offset);
                            const u64 base = (window & 0xfff0) << 16, limit = (window & 0xfff00000) | 0xfffff;
                            const bool high = offset == 0x24 && (window & 15) == 1 && read(u16{0x28}) != 0;
                            if (!high && base <= limit && overlaps(base, limit + 1 - base))
                            {
                                return true;
                            }
                        }
                    }
                    // The Q35 host bridge's PCIe configuration window (PCIEXBAR).
                    if (id == 0x29c08086)
                    {
                        if (const u32 window = read(u16{0x60}); (window & 1) && !read(u16{0x64}))
                        {
                            const u64 bytes =
                                0x10000000u >> ((window >> 1) & 3); // 32 bits: modules have no 64-bit shift.
                            if (overlaps(window & 0xfc000000 & ~(bytes - 1), bytes))
                            {
                                return true;
                            }
                        }
                    }
                }
                if (!function && !(header & 0x80))
                {
                    break; // One function.
                }
            }
        }
        return false;
    }();
    slot = own_slot;
    function = own_function;
    return !taken;
}

// Pack downwards so small BARs need not start at a slot boundary.
// Other modules can then bound their extent by alignment alone.
class BarWindow
{
public:
    explicit BarWindow(ok::uptr base)
        : base_(base)
        , next_(base + ok::arch::pci_driver_slot_size)
    {
    }

    [[nodiscard]] ok::uptr place(ok::u32 size)
    {
        if (!size || (size & (size - 1)) || size > next_ - base_)
        {
            return 0;
        }
        next_ = (next_ - size) & ~ok::uptr(size - 1);
        return next_;
    }

private:
    ok::uptr base_, next_;
};

// The status code is no_space and nothing else a load can fail with: a module's
// message goes away with its image, so the boot glue names the reason by code
// (modules/boot/driver_modules.cpp).
inline constexpr auto window_covered = ok::StatusCode::no_space;

// The MiB in which a driver may place its BARs, with the selectors and
// accessors above: the slot's own one, or its spare where the profile has one
// and something else decodes the first. 0 on a profile without a PCI window.
template <typename Read>
[[nodiscard]] ok::Result<ok::uptr> slot_window(ok::u8& slot, ok::u8& function, Read&& read)
{
    const ok::uptr first = ok::arch::pci_driver_slot(slot);
    if (!first)
    {
        return first;
    }
    for (const ok::uptr window : {first, ok::arch::pci_driver_slot(slot, true)})
    {
        if (window && range_is_free(slot, function, window, ok::arch::pci_driver_slot_size, read))
        {
            return window;
        }
    }
    return ok::Status{window_covered, "other PCI devices or PCIe configuration space cover this slot's driver windows"};
}

} // namespace os::drivers::pci
