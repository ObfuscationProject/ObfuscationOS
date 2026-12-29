#pragma once

#include <ok/core/types.hpp>

#include <array>

namespace os::drivers::wired
{
using namespace ok;

enum class Family
{
    e1000,
    e1000e,
    igb,
    rtl8168
};

enum class Chip
{
    em,
    l,
    i217,
    i218,
    i219,
    i210,
    i211,
    eb,
    rtl_b
};

struct Card
{
    u16 vendor, device;
    Family family;
    Chip chip;

    constexpr bool integrated() const
    {
        return chip == Chip::i217 || chip == Chip::i218 || chip == Chip::i219;
    }

    constexpr u8 registers() const
    {
        return chip == Chip::rtl_b ? 2 : 0;
    }
};

// Only copper PFs. The PCH rows use the host MAC and leave the shared PHY to firmware.
inline constexpr Card cards[]{
    {0x8086, 0x100e, Family::e1000, Chip::em},
    {0x8086, 0x10d3, Family::e1000e, Chip::l},
    {0x8086, 0x153a, Family::e1000e, Chip::i217},
    {0x8086, 0x153b, Family::e1000e, Chip::i217},
    {0x8086, 0x1559, Family::e1000e, Chip::i218},
    {0x8086, 0x155a, Family::e1000e, Chip::i218},
    {0x8086, 0x15a0, Family::e1000e, Chip::i218},
    {0x8086, 0x15a1, Family::e1000e, Chip::i218},
    {0x8086, 0x15a2, Family::e1000e, Chip::i218},
    {0x8086, 0x15a3, Family::e1000e, Chip::i218},
    {0x8086, 0x156f, Family::e1000e, Chip::i219},
    {0x8086, 0x1570, Family::e1000e, Chip::i219},
    {0x8086, 0x15b7, Family::e1000e, Chip::i219},
    {0x8086, 0x15b8, Family::e1000e, Chip::i219},
    {0x8086, 0x1533, Family::igb, Chip::i210},
    {0x8086, 0x1539, Family::igb, Chip::i211},
    {0x8086, 0x10c9, Family::igb, Chip::eb},
    {0x10ec, 0x8168, Family::rtl8168, Chip::rtl_b}
};

constexpr const Card* identify(u16 vendor, u16 device, u8 revision)
{
    for (const auto& card : cards)
    {
        if (card.vendor == vendor && card.device == device && revision != 0xff
            && (card.chip != Chip::rtl_b || revision == 1))
        {
            return &card;
        }
    }
    return nullptr;
}

struct Names
{
    std::string_view module, device;
};

constexpr Names names(Family family)
{
    switch (family)
    {
        case Family::e1000:
            return {"e1000", "e1000-0"};
        case Family::e1000e:
            return {"e1000e", "e1000e-0"};
        case Family::igb:
            return {"igb", "igb0"};
        case Family::rtl8168:
            return {"rtl8168", "rtl8168-0"};
    }
    return {};
}

template <class Pci, class Accept>
const Card* discover(Pci& pci, Accept accept)
{
    const Card* selected = nullptr;
    auto status = pci.find_class(
        2,
        0,
        0,
        0,
        [&](const Pci& function)
        {
            auto candidate = identify(function.vendor(), function.device(), static_cast<u8>(function.config32(8)));
            if (!candidate || !accept(candidate->family))
            {
                return false;
            }
            selected = candidate;
            return true;
        }
    );
    return status ? selected : nullptr;
}

template <class Pci>
const Card* select(Pci& pci, std::string_view included)
{
    return discover(pci, [&](Family family) { return included == "all" || included == names(family).module; });
}
} // namespace os::drivers::wired
