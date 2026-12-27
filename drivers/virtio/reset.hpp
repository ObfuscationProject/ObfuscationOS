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

// The loader cannot see DMA into module .bss. Reserve a charge before exposing
// any queue so a failed rollback leaves the whole module defunct, even under OOM.
template <typename Start, typename Stop>
ok::Status start_module(const ok::NativeModuleContext& context, Start start, Stop stop)
{
    auto pin = ok::native_module_allocate(context, 1);
    if (!pin)
    {
        return pin.status();
    }
    auto status = start();
    if (!status)
    {
        if (auto reset = stop(); !reset)
        {
            return reset;
        }
    }
    if (auto released = ok::native_module_free(context, pin.value(), 1); !released)
    {
        if (status)
        {
            static_cast<void>(stop());
        }
        return released;
    }
    return status;
}
} // namespace os::drivers::virtio
