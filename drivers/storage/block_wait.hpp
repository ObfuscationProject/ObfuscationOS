#pragma once

#include <ok/arch/clock.hpp>
#include <ok/interrupt/platform.hpp>
#include <ok/smp/lock.hpp>
#if __STDC_HOSTED__
#include <thread>
#endif
// A boot extension must be able to progress parked filesystem requests.
// The native USB module shares no tagged slots. Standalone hosted models
// can also run against SDKs predating this registry.
#if !defined(OK_NATIVE_MODULE_BUILD) && (defined(OK_KERNEL_FREESTANDING) || __has_include(<ok/block/contention.hpp>))
#include <ok/block/contention.hpp>
#endif

namespace os::drivers
{
inline constexpr bool slot_refused(ok::Status status)
{
    return status.code() == ok::StatusCode::busy || status.code() == ok::StatusCode::would_block;
}

// A refusal of one synchronous request promises no transfer and no borrowed
// buffer. Never wrap a batch, an accepted tag, a VFS operation or a shutdown
// phase here. The attempt must drop the device/host gate before returning.
inline ok::Status wait_for_slot(auto request)
{
    using namespace ok;
    auto status = request();
    if (!slot_refused(status)) [[likely]]
    {
        return status;
    }
#if !defined(OK_NATIVE_MODULE_BUILD) && __has_include(<ok/block/contention.hpp>)
    const block::SlotWaiter waiter;
    const auto help = block::poll_holders;
#else
    const smp::SpinningScope waiter;
    const auto help = [] {};
#endif
    unsigned passes = 0;
    do
    {
        help();
        smp::serve_while_spinning();
        arch::ArchOperations::spin_pause();
        if (++passes == 16)
        {
            passes = 0;
#if __STDC_HOSTED__
            std::this_thread::yield();
#else
            // A gate release need not signal an interrupt. Sleep at most
            // one millisecond, then poll even if the owner has not run.
            if (interrupt::platform_irqs_started())
            {
                interrupt::EventSequence tick;
                constexpr u64 delay = 1'000'000;
                if (auto now = arch::monotonic_nanoseconds(); now && now.value() < ~u64{} - delay)
                {
                    (void)interrupt::wait_for_event(tick, tick.observe(), now.value() + delay);
                }
                (void)interrupt::drain_platform_irqs();
            }
#endif
        }
        status = request();
    } while (slot_refused(status));
    return status;
}
} // namespace os::drivers
