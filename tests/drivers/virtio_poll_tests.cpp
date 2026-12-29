#include <ok/net/service_gate.hpp>
#include "drivers/virtio/net_queue.hpp"
#include "drivers/virtio/poll.hpp"

#include <cassert>
#include <cstdio>
#include <string_view>
using namespace ok;
using namespace os::drivers::detail;

namespace ok::arch
{
Result<u64> monotonic_nanoseconds()
{
    return 100;
}
} // namespace ok::arch

namespace ok::interrupt
{
EventSequence progress;
bool sleep_allowed{}, retired{}, started{}, deny{}, draining{};

bool platform_irqs_started()
{
    return started;
}

usize drains{}, polled{}, driven{};

Status bind_device_irq(DeviceBinding& binding, IrqLine line, IrqTrigger)
{
    if (deny)
    {
        return Status::denied();
    }
    binding.line_ = line;
    binding.progress_ = &progress;
    binding.bound_ = true;
    return {};
}

Status unbind_device_irq(DeviceBinding& binding)
{
    if (draining)
    {
        return Status::busy();
    }
    binding.bound_ = false;
    return {};
}

bool wait_for_event(EventSequence& event, usize expected, u64 deadline, IrqLine line)
{
    assert(&event == &progress && expected == event.observe() && deadline == 10'000'100);
    assert(line == 7);
    return sleep_allowed && !retired;
}

usize drain_platform_irqs()
{
    return ++drains;
}

void count_device_wait(DeviceCompletion& completion)
{
    assert(!completion.counted_);
    ++(completion.interrupt_mode() && !retired ? driven : polled);
    completion.counted_ = true;
}
} // namespace ok::interrupt

template <interrupt::DeviceWait Kind>
void check_binding()
{
    using namespace ok::interrupt;

    struct Transport
    {
        unsigned enabled{};

        Result<PlatformLine> interrupt_line()
        {
            assert(!polling_selected);
            return PlatformLine{7, IrqTrigger::edge};
        }

        void enable_interrupts()
        {
            ++enabled;
        }
    } device;

    DeviceIrq<Kind> irq{device, [](void*, IrqLine) {}};
    auto& gate = [&]() -> auto&
    {
        if constexpr (Kind == DeviceWait::transmit)
        {
            return net::service_gate;
        }
        else
        {
            return irq.request_gate();
        }
    }();
    assert(gate.enter());
    started = false;
    assert(!attach_device(irq, device));
    started = deny = true;
    assert(!attach_device(irq, device) && !irq.bound() && !device.enabled);
    deny = false;
    if constexpr (polling_selected)
    {
        assert(!attach_device(irq, device) && !irq.bound() && !device.enabled);
        gate.leave();
        return;
    }
    assert(attach_device(irq, device) && irq.bound() && device.enabled == 1);
    assert(!attach_device(irq, device) && device.enabled == 1);
    draining = true;
    assert(!detach_device(irq) && irq.bound());
    draining = false;
    assert(detach_device(irq) && !irq.bound());
    gate.leave();
}

int main()
{
    check_binding<interrupt::DeviceWait::block>();
    check_binding<interrupt::DeviceWait::entropy>();
    check_binding<interrupt::DeviceWait::transmit>();
    {
        interrupt::DeviceBinding::RequestGate gate;
        const auto probe = [&]
        {
            assert(gate.owned_by_current_cpu());
            return Status::fault();
        };
        assert(gate.enter());
        {
            smp::ScopedHostedCpu other(1);
            assert(request_capability(gate, probe).code() == StatusCode::busy);
        }
        gate.leave();
        assert(request_capability(gate, probe).code() == StatusCode::fault && !gate.held());
    }
    u64 count = 0;
    auto healthy = [&]() -> Result<u64> { return ++count; };
    assert(poll_until(block_request, [] { return true; }, healthy, 0, 10));
    assert(count == 0);
    assert(poll_until(block_request, [&] { return count == 5; }, healthy, 0, 10));
    count = 0;
    auto failure = poll_until(block_request, [] { return false; }, healthy, 0, 10);
    assert(!failure && count == 10);
    count = 0;
    assert(poll_until(block_request, [&] { return count == 10; }, healthy, 0, 10));
    auto bad = []() -> Result<u64> { return Status::io_error("clock failed"); };
    assert(poll_until(block_request, [] { return false; }, bad, 0, 10).code() == StatusCode::io_error);
    auto regressed = []() -> Result<u64> { return 8; };
    assert(!poll_until(block_request, [] { return false; }, regressed, 9, 10));
    count = ~u64{0} - 4;
    const u64 start = count;
    assert(!poll_until(block_request, [] { return false; }, healthy, start, 3));
    assert(count == start + 3);
    count = 0;
    auto slow = [&]() -> Result<u64>
    {
        ++count;
        return count / 1000;
    };
    assert(poll_until(block_request, [&] { return count == 5000; }, slow, 0, 10));
    auto frozen = [&]() -> Result<u64>
    {
        assert(++count <= PollLimit::max_stalled);
        return 0;
    };
    // wait_until: readiness wins before any wait; afterwards the device is
    // checked on its own line or a recovery pass; a waiter that cannot sleep
    // falls back to polling the same deadline.
    count = 0;
    u64 waits = 0, checks = 0;
    auto sleeper = [&]
    {
        ++waits;
        return true;
    };
    auto always = [] { return true; };
    auto never = [] { return false; };
    assert(!wait_until(block_request, never, never, frozen, 0, 10, sleeper));
    count = waits = 0;
    assert(wait_until(block_request, [&] { return waits >= 1; }, never, healthy, 0, 100, sleeper));
    assert(waits == 16);
    count = waits = 0;
    assert(wait_until(block_request, [] { return true; }, always, healthy, 0, 10, sleeper) && waits == 0);
    assert(wait_until(block_request, [&] { return waits == 3; }, always, healthy, 0, 10, sleeper) && waits == 3);
    // The device completed after two wakes but signalled on the fourth: the
    // tick wakes in between never touch it.
    waits = 0;
    count = 0;
    assert(wait_until(
        block_request,
        [&]
        {
            ++checks;
            return waits >= 2;
        },
        [&] { return waits == 4; },
        healthy,
        0,
        10,
        sleeper
    ));
    assert(waits == 4 && checks == 2);
    waits = 0;
    count = 0;
    assert(!wait_until(block_request, [] { return false; }, always, healthy, 0, 10, sleeper) && waits == 9);
    // A short wait ends before the periodic check.
    waits = 0;
    count = 0;
    checks = 0;
    assert(
        !wait_until(
            block_request,
            [&]
            {
                ++checks;
                return false;
            },
            never,
            healthy,
            0,
            10,
            sleeper
        )
        && waits == 9 && checks == 2
    );
    count = 0;
    waits = 0;
    assert(wait_until(entropy_request, [&] { return waits >= 2; }, never, healthy, 0, 100, sleeper) && waits == 16);
    count = 0;
    assert(poll_until(block_request, never, frozen, 0, request_deadline_ns).message() == block_request.timed_out);
    count = 0;
    assert(
        wait_until(entropy_request, never, never, frozen, 0, request_deadline_ns, sleeper).message()
        == entropy_request.timed_out
    );
    count = 0;
    auto awake = [] { return false; };
    assert(wait_until(block_request, [&] { return count == 6; }, always, healthy, 0, 10, awake));
    assert(wait_until(block_request, [] { return false; }, always, bad, 0, 10, sleeper).code() == StatusCode::io_error);
    {
        using namespace ok::interrupt;
        int device{};
        DeviceIrq<DeviceWait::block> irq{device, [](void*, IrqLine) {}};
        const auto complete = [&](u64 at)
        {
            count = 0;
            DeviceCompletion token{irq};
            const auto ready = [&] { return count >= at; };
            const auto result =
                token.interrupt_mode()
                    ? wait_until(block_request, ready, always, healthy, 0, 10, [&] { return token.wait(); })
                    : poll_until(block_request, ready, healthy, 0, 10);
            if (result)
            {
                count_device_wait(token);
            }
            return result.ok();
        };
        assert(complete(0) && polled == 1);
        assert(bind_device_irq(irq, 7, IrqTrigger::edge));
        assert(complete(0) && driven == 1);
        assert(!complete(11) && count == 10);
        assert(complete(4) && polled == 2 && drains == 0 && irq.bound());
        sleep_allowed = true;
        assert(complete(1) && driven == 2 && drains == 1);
        retired = true;
        assert(complete(0) && polled == 3 && irq.bound());
    }
    // A clock can regress while remaining ahead of the start.
    count = 0;
    auto backwards = [&]() -> Result<u64> { return ++count == 1 ? 5
                                                   : count == 2 ? 4
                                                                : 10; };
    assert(poll_until(block_request, never, backwards, 0, 10).message() == block_request.regressed);
    count = 0;
    assert(wait_until(block_request, never, never, backwards, 0, 10, awake).message() == block_request.regressed);
    count = 0;
    assert(!poll_until(block_request, never, frozen, 0, 10));
    const auto limit = count;
    count = 0;
    assert(poll_until(block_request, [&] { return count == limit; }, frozen, 0, 10));
    count = 0;
    assert(!wait_until(block_request, never, never, frozen, 0, 10, sleeper));
    // A host stall: QEMU waits on a host fdatasync while the guest clock
    // (host time under TCG) runs on, and the vCPU resumes before the device
    // completes. The block request deadline outlasts the stall, which the
    // former 5 s deadline turned into a retired device and EIO from ext4; a
    // device that never completes still fails once the deadline passes.
    {
        constexpr u64 second = 1'000'000'000, tick = 10'000'000;
        static_assert(request_deadline_ns >= 60 * second);
        u64 now = 0, wakes = 0;
        auto host_clock = [&]() -> Result<u64> { return now; };
        // The third wake comes after a 6 s stall; the flush completes a tick later.
        auto stalled_wake = [&]
        {
            now += ++wakes == 3 ? 6 * second : tick;
            return true;
        };
        auto flushed = [&] { return now >= 6 * second + 3 * tick; };
        assert(
            wait_until(block_request, flushed, always, host_clock, 0, request_deadline_ns, stalled_wake) && wakes == 4
        );
        now = wakes = 0;
        assert(!wait_until(block_request, flushed, always, host_clock, 0, 5 * second, stalled_wake) && wakes == 3);
        // Polling: the third clock read follows a 30 s stall.
        now = 0;
        u64 reads = 0;
        auto stalled_clock = [&]() -> Result<u64>
        {
            now += ++reads == 3 ? 30 * second : tick;
            return now;
        };
        auto written = [&] { return now >= 30 * second + 3 * tick; };
        assert(poll_until(block_request, written, stalled_clock, 0, request_deadline_ns) && reads == 4);
        now = reads = 0;
        assert(!poll_until(block_request, written, stalled_clock, 0, 5 * second) && reads == 3);
        // A device that never completes: bounded by the deadline.
        now = 0;
        auto second_wake = [&]
        {
            now += second;
            return true;
        };
        assert(!wait_until(block_request, never, always, host_clock, 0, request_deadline_ns, second_wake));
        assert(now == request_deadline_ns);
    }
    // A failed wait names the device and the wait it was serving, on both
    // the polled and the interrupt path (including a waiter that cannot
    // sleep and falls back to polling).
    {
        struct Named
        {
            const WaitSubject& subject;
            std::string_view device;
            bool reset;
        };

        const Named subjects[] = {
            {block_request, "Virtio block ", false},
            {block_reset, "Virtio block ", true},
            {entropy_request, "Virtio RNG ", false},
            {entropy_reset, "Virtio RNG ", true},
            {network_transmit, "Virtio net ", false},
            {network_reset, "Virtio net ", true},
        };
        for (const auto& named : subjects)
        {
            const auto& subject = named.subject;
            assert(subject.timed_out.starts_with(named.device) && subject.regressed.starts_with(named.device));
            assert(subject.timed_out.contains("reset") == named.reset);
            count = 0;
            assert(poll_until(subject, never, frozen, 0, 10).message() == subject.timed_out);
            count = 0;
            auto timed_out = poll_until(subject, never, healthy, 0, 10);
            assert(timed_out.code() == StatusCode::fault && timed_out.message() == subject.timed_out);
            count = 0;
            assert(wait_until(subject, never, always, healthy, 0, 10, sleeper).message() == subject.timed_out);
            count = 0;
            assert(wait_until(subject, never, always, healthy, 0, 10, awake).message() == subject.timed_out);
            assert(poll_until(subject, never, regressed, 9, 10).message() == subject.regressed);
            assert(wait_until(subject, never, always, regressed, 9, 10, sleeper).message() == subject.regressed);
        }
    }
    // Entropy and transmit requests also wait on the host (its random backend,
    // its network backend), so they share the request deadline: a stall that
    // the former RNG (5 s) and net TX (2 s) deadlines turned into a retired
    // device completes, and a device that never completes is still bounded.
    {
        constexpr u64 second = 1'000'000'000, tick = 10'000'000;
        u64 now = 0, wakes = 0;
        auto host_clock = [&]() -> Result<u64> { return now; };
        auto stalled_wake = [&]
        {
            now += ++wakes == 2 ? 7 * second : tick;
            return true;
        };
        auto filled = [&] { return now >= 7 * second + 2 * tick; };
        assert(wait_until(entropy_request, filled, always, host_clock, 0, request_deadline_ns, stalled_wake));
        now = wakes = 0;
        auto lost = wait_until(entropy_request, filled, always, host_clock, 0, 5 * second, stalled_wake);
        assert(!lost && lost.message() == "Virtio RNG completion timed out");
        // The RNG polls until the kernel's interrupt service starts.
        now = 0;
        u64 reads = 0;
        auto stalled_clock = [&]() -> Result<u64>
        {
            now += ++reads == 2 ? 7 * second : tick;
            return now;
        };
        assert(poll_until(entropy_request, filled, stalled_clock, 0, request_deadline_ns) && reads == 3);
        // Transmit: the backend takes the frame after a 3 s stall.
        now = wakes = 0;
        auto stalled_backend = [&]
        {
            now += ++wakes == 2 ? 3 * second : tick;
            return true;
        };
        auto sent = [&] { return now >= 3 * second + 2 * tick; };
        assert(wait_until(network_transmit, sent, always, host_clock, 0, request_deadline_ns, stalled_backend));
        now = wakes = 0;
        lost = wait_until(network_transmit, sent, always, host_clock, 0, 2 * second, stalled_backend);
        assert(!lost && lost.message() == "Virtio net transmit completion timed out");
        now = 0;
        auto second_wake = [&]
        {
            now += second;
            return true;
        };
        assert(!wait_until(entropy_request, never, always, host_clock, 0, request_deadline_ns, second_wake));
        assert(now == request_deadline_ns);
        now = 0;
        assert(!wait_until(network_transmit, never, always, host_clock, 0, request_deadline_ns, second_wake));
        assert(now == request_deadline_ns);
    }
    // A transmit that misses its deadline keeps the link: the TX ledger still
    // owns the descriptor (its copied frame is not reused), a later reap
    // releases it when the late completion arrives, and a device that has
    // stopped only fills the queue (would_block) with every frame still owned.
    {
        os::drivers::net_detail::Ownership tx;
        assert(tx.publish(0, 72));
        u64 now = 0;
        auto host_clock = [&]() -> Result<u64> { return now; };
        auto stalled = [&]
        {
            now += 1'000'000'000;
            return true;
        };
        u16 device_index = 0;
        auto reap = [&]
        {
            if (device_index != tx.consumed())
            {
                assert(tx.complete_transmit(device_index, 0, 0));
            }
            return !tx.owns(0);
        };
        assert(!wait_until(network_transmit, reap, always, host_clock, 0, 2'000'000'000, stalled));
        assert(tx.owns(0) && tx.count() == 1);
        device_index = 1; // The late completion.
        assert(reap() && tx.count() == 0);
        for (u16 id = 0; id < os::drivers::net_detail::queue_size; ++id)
        {
            const auto free = tx.free_descriptor();
            assert(free && tx.publish(free.value(), 72));
        }
        assert(tx.free_descriptor().status().code() == StatusCode::would_block);
        for (u16 id = 0; id < os::drivers::net_detail::queue_size; ++id)
        {
            assert(tx.owns(id));
        }
    }
    puts(
        "VIRTIO_POLL_PASS scope=model elapsed=pass deadline_tie=pass clock_error=pass overflow=pass "
        "interrupt_wait=pass "
        "signalled_wait=pass host_stall=pass wait_subject=pass entropy_stall=pass transmit_stall=pass "
        "transmit_outstanding=pass"
    );
}
