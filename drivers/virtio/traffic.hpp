#pragma once

#include <ok/core/types.hpp>

#include <atomic>

namespace os::drivers
{
// Writers hold the queue lock. Keep the read path independent of that lock
// without requiring a 64-bit atomic runtime on 32-bit machines.
struct Traffic
{
    std::atomic<ok::u32> sequence{}, low{}, high{};

    void add(ok::u64 bytes)
    {
        sequence.fetch_add(1);
        bytes += low.load();
        low.store(static_cast<ok::u32>(bytes));
        high.store(high.load() + static_cast<ok::u32>(bytes >> 32));
        sequence.fetch_add(1);
    }

    bool snapshot(ok::u64& bytes) const
    {
        for (unsigned i = 0; i < 8; ++i)
        {
            auto before = sequence.load();
            bytes = (static_cast<ok::u64>(high.load()) << 32) | low.load();
            if (!(before & 1) && before == sequence.load())
            {
                return true;
            }
        }
        return false;
    }
};

inline constinit Traffic network_bytes{}, disk_bytes{};
} // namespace os::drivers
