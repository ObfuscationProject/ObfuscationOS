#pragma once
#include "ok/core/types.hpp"
#include "ok/interrupt/platform.hpp"
#include "ok/smp/kernel_work.hpp"

#include <atomic>
#include <concepts>
#include <string_view>

namespace os::drivers::detail
{
// Polled completion is an explicit build choice (the virtio_polling option).
// Otherwise a driver polls only before the kernel's interrupt service starts
// or when its line cannot be bound, and the kernel counts every polled wait
// (OK_IRQ_COMPLETIONS).
#ifdef OS_VIRTIO_POLLING
inline constexpr bool polling_selected = true;
#else
inline constexpr bool polling_selected = false;
#endif
// How long a submitted request may stay with the device before the driver
// declares it lost: a block request, an entropy request or a network transmit
// completion. QEMU completes a request only when its host side returns (a
// block FLUSH is a host fdatasync; an entropy request reads the host's random
// backend; a transmit hands the frame to the host network backend), and on a
// loaded host that can stall for seconds while the guest's monotonic clock,
// host time under TCG, keeps running. This deadline must bound only a device
// that has stopped, not a slow one. A lost block or entropy request retires
// its device for good (its static queue cannot be reused while a late DMA may
// still land), and a mounted ext4 then refuses every write with EIO; the
// former 5 s block deadline failed the SMP stress probe whenever a host flush
// stalled past it. 120 s is the stall at which Linux's hung-task detector
// first reports a task blocked on I/O. Probe and reset handshakes poll
// registers a live device updates at once and keep their own short deadlines.
inline constexpr ok::u64 request_deadline_ns = 120'000'000'000;

// The device gate serializes attachment. Only a successful binding sticks.
template <class Transport>
bool attach_device(ok::interrupt::DeviceBinding& irq, Transport& transport)
{
    if (polling_selected || irq.bound() || !ok::interrupt::platform_irqs_started())
    {
        return false;
    }
    auto line = transport.interrupt_line();
    if (!line || !ok::interrupt::bind_device_irq(irq, line.value().line, line.value().trigger))
    {
        return false;
    }
    transport.enable_interrupts();
    return true;
}

inline ok::Status detach_device(ok::interrupt::DeviceBinding& irq)
{
    return irq.bound() ? ok::interrupt::unbind_device_irq(irq) : ok::Status{};
}

// PREPARE shares PID 1's retirement deadline with service teardown.
template <class Probe>
ok::Status request_capability(ok::interrupt::DeviceBinding::RequestGate& gate, Probe probe)
{
    if (!gate.try_enter())
    {
        return ok::Status::busy("Virtio request in progress");
    }
    const auto result = probe();
    gate.leave();
    return result;
}

// What a failed wait reports, naming the device and the wait.
struct WaitSubject
{
    std::string_view regressed, timed_out;
};

inline constexpr WaitSubject block_request{
    "Virtio block monotonic clock regressed",
    "Virtio block completion timed out"
};
inline constexpr WaitSubject block_reset{"Virtio block monotonic clock regressed", "Virtio block reset timed out"};
inline constexpr WaitSubject entropy_request{"Virtio RNG monotonic clock regressed", "Virtio RNG completion timed out"};
inline constexpr WaitSubject entropy_reset{"Virtio RNG monotonic clock regressed", "Virtio RNG reset timed out"};
inline constexpr WaitSubject network_transmit{
    "Virtio net monotonic clock regressed",
    "Virtio net transmit completion timed out"
};
inline constexpr WaitSubject network_reset{"Virtio net monotonic clock regressed", "Virtio net reset timed out"};

// A stalled clock must not strand the last CPU. Moving clocks keep the full host deadline.
struct PollLimit
{
    static constexpr ok::u32 max_stalled = 1u << 20;
    ok::u64 last;
    ok::u32 stalled{};

    bool expired(ok::u64 now)
    {
        if (now <= last)
        {
            return now < last || ++stalled >= max_stalled;
        }
        last = now;
        stalled = 0;
        return false;
    }
};

// Bounded polling on the calling CPU. Completion wins a deadline tie; a clock error
// is explicit. Iteration count and CPU speed are not elapsed-time measures.
// Inside a free syscall (KERNEL_FREE: no kernel lock) every pass serves this
// CPU's pending top halves, so a kernel-lock holder waiting for a line routed
// here is not stalled behind the poll; elsewhere it is a no-op.
template <typename Ready, typename Clock>
requires requires(Ready ready, Clock clock) {
    { ready() } -> std::same_as<bool>;
    { clock() } -> std::same_as<ok::Result<ok::u64>>;
}
ok::Status poll_until(const WaitSubject& subject, Ready ready, Clock clock, ok::u64 start, ok::u64 timeout)
{
    PollLimit limit{start};
    for (;;)
    {
        if (ready())
        {
            return ok::Status::success();
        }
        ok::smp::serve_while_polling();
        auto now = clock();
        if (!now)
        {
            return now.status();
        }
        if (now.value() < limit.last)
        {
            return ok::Status::fault(subject.regressed);
        }
        if (now.value() - start >= timeout || limit.expired(now.value()))
        {
            return ready() ? ok::Status::success() : ok::Status::fault(subject.timed_out);
        }
    }
}

// Check the used ring every 16 wakes in case the device lost an interrupt.
// A refused sleep switches to polling for the rest of the original deadline.
//
// SMP: the caller may hold the kernel lock or run a free syscall without it
// (kernel smp-scaling WP7a), on any CPU. The device's line may be routed to
// another CPU, whose top half ends this CPU's wait with an IPI; the bottom
// halves then run here, with or without the lock (a line's handlers run on
// one CPU at a time). Inside a kernel section (off since kernel WP6) wait()
// refuses, and the rest of the deadline is polled.
template <typename Ready, typename Signalled, typename Clock, typename Wait>
requires requires(Ready ready, Signalled signalled, Clock clock, Wait wait) {
    { ready() } -> std::same_as<bool>;
    { signalled() } -> std::same_as<bool>;
    { clock() } -> std::same_as<ok::Result<ok::u64>>;
    { wait() } -> std::same_as<bool>;
}
ok::Status wait_until(
    const WaitSubject& subject,
    Ready ready,
    Signalled signalled,
    Clock clock,
    ok::u64 start,
    ok::u64 timeout,
    Wait wait
)
{
    PollLimit limit{start};
    ok::u32 wakes{};
    bool polling = false;
    for (bool check = true;; check = polling || signalled() || (++wakes % 16 == 0))
    {
        if (check && ready())
        {
            return ok::Status::success();
        }
        auto now = clock();
        if (!now)
        {
            return now.status();
        }
        if (now.value() < limit.last)
        {
            return ok::Status::fault(subject.regressed);
        }
        if (now.value() - start >= timeout || limit.expired(now.value()))
        {
            return ready() ? ok::Status::success() : ok::Status::fault(subject.timed_out);
        }
        if (polling)
        {
            ok::smp::serve_while_polling();
        }
        else if (!wait())
        {
            polling = true;
        }
    }
}

// A bottom half's "the device's line fired" flag for a waiter. A bottom half
// may run on another CPU than its waiter (kernel spec 4.13): on the profiles
// that start secondary CPUs take() is one word exchange, so a raise() between
// a load and a clearing store cannot be lost. Every profile has a word
// exchange, not every one a byte exchange; the one-CPU profiles keep a load
// and a store.
#if defined(__x86_64__) || defined(__aarch64__) || (defined(__riscv) && __riscv_xlen == 64)
inline constexpr bool device_signal_exchange = true;
#else
inline constexpr bool device_signal_exchange = false;
#endif
class DeviceSignal final
{
public:
    void raise() noexcept
    {
        raised_.store(1, std::memory_order_release);
    }

    [[nodiscard]] bool pending() const noexcept
    {
        return raised_.load(std::memory_order_acquire) != 0;
    }

    // Whether the line fired since the last take(); clears it.
    [[nodiscard]] bool take() noexcept
    {
        if constexpr (device_signal_exchange)
        {
            return raised_.exchange(0, std::memory_order_acq_rel) != 0;
        }
        if (!raised_.load(std::memory_order_acquire))
        {
            return false;
        }
        raised_.store(0, std::memory_order_relaxed);
        return true;
    }

private:
    std::atomic<ok::u32> raised_{0};
};

// The kernel's interrupt wait followed by the bottom halves it made pending.
// On a secondary CPU it halts until its own line, an IPI or its local tick;
// only an x86_64 boot left on the 8259 pair returns false there (polling).
inline bool wait_for_device_interrupt()
{
    if (!ok::interrupt::wait_for_interrupt())
    {
        return false;
    }
    static_cast<void>(ok::interrupt::drain_platform_irqs());
    return true;
}

} // namespace os::drivers::detail
