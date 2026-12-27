#pragma once
#include <ok/display/device.hpp>
#include <ok/uapi/input.h>
#include "loss.h"

namespace os::drivers::input_detail
{
// The rescue chord sees only KEY records. Drain its modifiers before
// passing on any surviving input, even across short polls.
struct Loss
{
    ok::u32 reported{};
    unsigned next{};

    void clear(ok::u32 dropped)
    {
        reported = dropped;
        next = 0;
    }

    ok::usize emit(ok::u32 dropped, std::span<ok::display::InputRecord> out)
    {
        ok::usize count = 0;
        if (dropped != reported && !out.empty())
        {
            reported = dropped;
            out[count++] = {OK_INPUT_TYPE_SYN, OS_INPUT_SYN_DROPPED, static_cast<ok::i32>(dropped)};
            next = 1;
        }
        constexpr ok::u16 modifiers[]{29, 97, 56, 100};
        while (next && count < out.size())
        {
            out[count++] = {OK_INPUT_TYPE_KEY, modifiers[next - 1], OK_INPUT_KEY_RELEASED};
            next = (next + 1) % 5;
        }
        return count;
    }
};
} // namespace os::drivers::input_detail
