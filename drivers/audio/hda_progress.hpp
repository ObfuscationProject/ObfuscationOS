#pragma once
#include <ok/audio/device.hpp>

namespace os::drivers::hda
{
using ok::u32;
using ok::u64;
constexpr u32 cycle_bytes = ok::audio::periods * ok::audio::period_bytes;

struct Progress
{
    u32 offset{}, partial{}, index{}, queued{};
    u64 last{}, moved{};

    bool advance(u32 next, u64 now)
    {
        // A second lap cannot be distinguished from a short advance.
        if (next >= cycle_bytes || now < last || now - last >= 120000000 || now - moved >= 120000000)
        {
            return false;
        }
        if (next != offset)
        {
            moved = now;
        }
        partial += (next + cycle_bytes - offset) % cycle_bytes;
        offset = next;
        last = now;
        return true;
    }
};

} // namespace os::drivers::hda
