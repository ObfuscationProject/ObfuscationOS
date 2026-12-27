#pragma once

#include <ok/interrupt/platform.hpp>

#include <atomic>

namespace os::drivers::net_detail
{
// A shared line can run the bottom half as soon as the bind succeeds.
class NetworkEvents
{
public:
    void publish()
    {
        ok::interrupt::drive_events(ok::interrupt::EventSource::network);
        bound_.store(1, std::memory_order_release);
        post(); // Covers completions acknowledged during binding.
    }

    [[nodiscard]] bool bound() const
    {
        return bound_.load(std::memory_order_acquire);
    }

    void clear()
    {
        bound_.store(0, std::memory_order_release);
    }

    void post() const
    {
        if (bound())
        {
            ok::interrupt::post_event(ok::interrupt::EventSource::network);
        }
    }

private:
    std::atomic<ok::u32> bound_{0};
};
} // namespace os::drivers::net_detail
