// Titles come from programs: every byte sequence decodes to something.
#pragma once

#include <cstdint>

namespace ok::screen
{
// The next character of a text that ends with a zero, which is not passed. A
// byte that starts nothing valid is U+FFFD.
constexpr std::uint32_t next_character(const char*& at)
{
    constexpr std::uint32_t replacement = 0xfffd;
    const auto byte = [&](int index) { return static_cast<std::uint32_t>(static_cast<unsigned char>(at[index])); };
    const std::uint32_t first = byte(0);
    if (first < 0x80)
    {
        at += first != 0;
        return first;
    }
    const int more = first >= 0xc2 && first < 0xe0   ? 1
                     : first >= 0xe0 && first < 0xf0 ? 2
                     : first >= 0xf0 && first < 0xf5 ? 3
                                                     : 0;
    std::uint32_t value = first & (0x3fu >> more);
    for (int index = 1; index <= more; ++index)
    {
        if ((byte(index) & 0xc0) != 0x80)
        {
            ++at;
            return replacement;
        }
        value = value << 6 | (byte(index) & 0x3f);
    }
    if (more == 0 || (more == 2 && (value < 0x800 || (value >= 0xd800 && value < 0xe000)))
        || (more == 3 && (value < 0x10000 || value > 0x10ffff)))
    {
        ++at;
        return replacement;
    }
    at += more + 1;
    return value;
}
} // namespace ok::screen
