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
    ok::u32 reported{}, announced{};
    unsigned next{};
    ok::display::InputOrigin origin{}, pending{};

    void note(ok::u32 dropped, ok::display::InputOrigin source)
    {
        if (reported == dropped)
        {
            pending = source;
        }
    }

    void clear(ok::u32 dropped)
    {
        reported = announced = dropped;
        next = 0;
    }

    // True once for each loss, before its marker: the poll calls
    // InputDevice::report_loss() and returns nothing.
    bool announce(ok::u32 dropped)
    {
        const bool fresh = announced != dropped;
        announced = dropped;
        return fresh;
    }

    bool can_report(ok::usize capacity) const
    {
        return capacity > (next ? 5 - next : 0);
    }

    ok::usize emit(ok::u32 dropped, std::span<ok::display::InputSample> out)
    {
        ok::usize count = 0;
        constexpr ok::u16 modifiers[]{29, 97, 56, 100};
        while (count < out.size() && (next || dropped != reported))
        {
            // Finish the previous releases even if another overflow intervened.
            if (!next)
            {
                reported = dropped;
                origin = pending;
                out[count++] = {{OK_INPUT_TYPE_SYN, OS_INPUT_SYN_DROPPED, static_cast<ok::i32>(dropped)}, origin};
            }
            else
            {
                out[count++] = {{OK_INPUT_TYPE_KEY, modifiers[next - 1], OK_INPUT_KEY_RELEASED}, origin};
            }
            next = (next + 1) % 5;
        }
        return count;
    }
};
} // namespace os::drivers::input_detail
