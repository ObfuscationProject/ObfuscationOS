#pragma once

namespace os::boot::raw
{
inline constexpr unsigned sector_size = 512;

template <typename Size>
constexpr bool fits(unsigned long long sectors)
{
    // Both seek and the transfer endpoint must fit a signed guest word.
    return sectors && sectors <= (static_cast<Size>(-1) >> 1) / sector_size;
}

// Callers bound the transfer by the representable, sector-aligned disk size.
constexpr unsigned long long end_sector(unsigned long long offset, unsigned long long count)
{
    return (offset + count + (sector_size - 1)) / sector_size;
}
} // namespace os::boot::raw
