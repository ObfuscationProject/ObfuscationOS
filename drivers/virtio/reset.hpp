#pragma once

#include <ok/arch/clock.hpp>
#include <ok/core/module_services.hpp>
#include "poll.hpp"

namespace os::drivers::virtio
{
// Issue the reset even if the clock that timed out the request has failed.
template <typename Device>
ok::Status reset_device(
    Device& device,
    const detail::WaitSubject& subject = {"Virtio reset clock regressed", "Virtio reset timed out"},
    ok::u64 timeout = 5'000'000'000
)
{
    device.status(0);
    auto stopped = [&] { return device.status() == 0; };
    if (stopped())
    {
        return ok::Status::success();
    }
    auto clock = [] { return ok::arch::monotonic_nanoseconds(); };
    auto start = clock();
    if (!start)
    {
        return stopped() ? ok::Status::success() : start.status();
    }
    return detail::poll_until(subject, stopped, clock, start.value(), timeout);
}

} // namespace os::drivers::virtio
