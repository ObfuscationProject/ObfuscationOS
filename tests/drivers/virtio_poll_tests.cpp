#include "drivers/virtio/poll.hpp"
#include <cassert>
#include <cstdio>
using namespace ok;
int main()
{
    u64 count = 0;
    auto healthy = [&]() -> Result<u64> { return ++count; };
    assert(os::drivers::detail::poll_until([] { return true; }, healthy, 0, 10));
    assert(count == 0);
    assert(os::drivers::detail::poll_until([&] { return count == 5; }, healthy, 0, 10));
    count = 0;
    auto failure = os::drivers::detail::poll_until([] { return false; }, healthy, 0, 10);
    assert(!failure && count == 10);
    count = 0;
    assert(os::drivers::detail::poll_until([&] { return count == 10; }, healthy, 0, 10));
    auto bad = []() -> Result<u64> { return Status::io_error("clock failed"); };
    assert(os::drivers::detail::poll_until([] { return false; }, bad, 0, 10).code() == StatusCode::io_error);
    auto regressed = []() -> Result<u64> { return 8; };
    assert(!os::drivers::detail::poll_until([] { return false; }, regressed, 9, 10));
    count = ~u64{0} - 4;
    const u64 start = count;
    assert(!os::drivers::detail::poll_until([] { return false; }, healthy, start, 3));
    assert(count == start + 3);
    count = 0;
    auto slow = [&]() -> Result<u64> {
        ++count;
        return count / 1000;
    };
    assert(os::drivers::detail::poll_until([&] { return count == 5000; }, slow, 0, 10));
    // wait_until: readiness wins before any wait; afterwards the device is
    // checked only when its own line signalled; a waiter that cannot sleep
    // falls back to polling the same deadline.
    using os::drivers::detail::wait_until;
    count = 0;
    u64 waits = 0, checks = 0;
    auto sleeper = [&] { ++waits; return true; };
    auto always = [] { return true; };
    auto never = [] { return false; };
    assert(wait_until([] { return true; }, always, healthy, 0, 10, sleeper) && waits == 0);
    assert(wait_until([&] { return waits == 3; }, always, healthy, 0, 10, sleeper) && waits == 3);
    // The device completed after two wakes but signalled on the fourth: the
    // tick wakes in between never touch it.
    waits = 0;
    count = 0;
    assert(wait_until([&] { ++checks; return waits >= 2; }, [&] { return waits == 4; }, healthy, 0, 10, sleeper));
    assert(waits == 4 && checks == 2);
    waits = 0;
    count = 0;
    assert(!wait_until([] { return false; }, always, healthy, 0, 10, sleeper) && waits == 9);
    // Never signalled: the first check and the deadline's final one only.
    waits = 0;
    count = 0;
    checks = 0;
    assert(!wait_until([&] { ++checks; return false; }, never, healthy, 0, 10, sleeper) && waits == 9 && checks == 2);
    count = 0;
    auto awake = [] { return false; };
    assert(wait_until([&] { return count == 6; }, always, healthy, 0, 10, awake));
    assert(wait_until([] { return false; }, always, bad, 0, 10, sleeper).code() == StatusCode::io_error);
    // A host stall: QEMU waits on a host fdatasync while the guest clock
    // (host time under TCG) runs on, and the vCPU resumes before the device
    // completes. The block request deadline outlasts the stall, which the
    // former 5 s deadline turned into a retired device and EIO from ext4; a
    // device that never completes still fails once the deadline passes.
    {
        using os::drivers::detail::block_request_deadline_ns;
        constexpr u64 second = 1'000'000'000, tick = 10'000'000;
        static_assert(block_request_deadline_ns >= 60 * second);
        u64 now = 0, wakes = 0;
        auto host_clock = [&]() -> Result<u64> { return now; };
        // The third wake comes after a 6 s stall; the flush completes a tick later.
        auto stalled_wake = [&] { now += ++wakes == 3 ? 6 * second : tick; return true; };
        auto flushed = [&] { return now >= 6 * second + 3 * tick; };
        assert(wait_until(flushed, always, host_clock, 0, block_request_deadline_ns, stalled_wake) && wakes == 4);
        now = wakes = 0;
        assert(!wait_until(flushed, always, host_clock, 0, 5 * second, stalled_wake) && wakes == 3);
        // Polling: the third clock read follows a 30 s stall.
        now = 0;
        u64 reads = 0;
        auto stalled_clock = [&]() -> Result<u64> { now += ++reads == 3 ? 30 * second : tick; return now; };
        auto written = [&] { return now >= 30 * second + 3 * tick; };
        assert(os::drivers::detail::poll_until(written, stalled_clock, 0, block_request_deadline_ns) && reads == 4);
        now = reads = 0;
        assert(!os::drivers::detail::poll_until(written, stalled_clock, 0, 5 * second) && reads == 3);
        // A device that never completes: bounded by the deadline.
        now = 0;
        auto second_wake = [&] { now += second; return true; };
        assert(!wait_until(never, always, host_clock, 0, block_request_deadline_ns, second_wake));
        assert(now == block_request_deadline_ns);
    }
    puts("VIRTIO_POLL_PASS scope=model elapsed=pass deadline_tie=pass clock_error=pass overflow=pass interrupt_wait=pass signalled_wait=pass host_stall=pass");
}
