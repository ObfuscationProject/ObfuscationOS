#include "rng.hpp"

#include <ok/arch/clock.hpp>
#include <ok/interrupt/platform.hpp>
#include <ok/smp/gate.hpp>
#include "probe.hpp"
#include "transport.hpp"

#include <array>
#include <cstddef>
#include <new>
#include <utility>

namespace os::drivers
{
namespace
{
using namespace ok;

constexpr usize queue_size = 8;
constexpr usize request_bytes = 256;
// Reset handshakes poll a register a live device updates at once. Requests
// wait for the host's random backend and use detail::request_deadline_ns.
constexpr u64 io_timeout_ns = 5'000'000'000;

using virtio::barrier;
using virtio::little;
using virtio::physical;

struct Descriptor
{
    u64 address;
    u32 length;
    u16 flags;
    u16 next;
};

struct Available
{
    u16 flags;
    u16 index;
    u16 ring[queue_size];
    u16 used_event;
};

struct UsedElement
{
    u32 id;
    u32 length;
};

struct Used
{
    u16 flags;
    u16 index;
    UsedElement ring[queue_size];
    u16 available_event;
};

struct alignas(4096) Queue
{
    Descriptor descriptors[queue_size]{};
    Available available{};
    alignas(4096) Used used{};
    alignas(16) std::array<std::byte, request_bytes> dma[queue_size]{};
};

static_assert(offsetof(Queue, used) == 4096);

using MmioTransport = virtio::StaticTransport<virtio::MmioTransport, 4>;
using PciTransport = virtio::StaticTransport<virtio::PciTransport, 4>;
#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
using NativeTransport = MmioTransport;
#else
using NativeTransport = PciTransport;
#endif
class VirtioRng final : public driver::EntropySource
{
public:
    explicit VirtioRng(Queue& queue)
        : queue_(queue)
    {
    }

    Status initialize()
    {
        return detail::probe_device(
            transport_,
            claimed_,
            detail::entropy_reset,
            io_timeout_ns,
            [this] { return start(); }
        );
    }

    Status abort_probe()
    {
        ready_ = false;
        return detail::abort_probe(transport_, claimed_, detail::entropy_reset, io_timeout_ns);
    }

private:
    bool claimed_{};

    Status start()
    {
        transport_.status(1);
        if (transport_.status() != 1)
        {
            return fail("Virtio acknowledgement rejected");
        }
        transport_.status(3);
        if (transport_.status() != 3)
        {
            return fail("Virtio driver status rejected");
        }
        transport_.features(0, 0);
        if (!(transport_.features(1) & 1))
        {
            return fail("Virtio RNG does not offer VERSION_1");
        }
        transport_.features(1, 1);
        transport_.status(11);
        if (transport_.status() != 11)
        {
            return fail("Virtio RNG feature negotiation failed");
        }
        queue_.available.flags = little(u16{1}); // Polling, no device interrupt.
        if (auto status = transport_.setup(0, queue_); !status)
        {
            return fail(status.message());
        }
        if (!virtio::start_device(transport_))
        {
            return fail("Virtio rejected DRIVER_OK");
        }
        ready_ = true;
        return Status::success();
    }

public:
    Status fill(std::span<std::byte> out) override
    {
        // One request in flight (kernel rank block_request, a serving gate):
        // another CPU waits serving its interrupts; a re-entry on the holding
        // CPU would block.
        const RequestGate::Guard gate(irq_.request_gate());
        if (!gate.status())
        {
            return Status::would_block("Virtio RNG request is already active");
        }
        if (shutdown_started_)
        {
            return Status::would_block("Virtio RNG shutdown closed admission");
        }
        if (!ready_)
        {
            return Status::would_block("Virtio RNG is unavailable");
        }
        if (out.size() > request_bytes)
        {
            return Status::invalid_argument("Virtio RNG request exceeds staging buffer");
        }
        if (out.empty())
        {
            return Status::success();
        }
        if (busy_)
        {
            return Status::would_block("Virtio RNG request is already active");
        }
        if (detail::attach_device(irq_, transport_))
        {
            queue_.available.flags = 0;
            barrier();
        }
        std::array<std::byte, request_bytes> staging{};
        usize complete = 0;
        busy_ = true;
        while (complete < out.size())
        {
            auto started = arch::monotonic_nanoseconds();
            if (!started)
            {
                busy_ = false;
                return fail(started.status().message());
            }
            const usize remaining = out.size() - complete;
            const u16 head = available_ % queue_size;
            auto& buffer = queue_.dma[head];
            buffer.fill(std::byte{});
            queue_.descriptors[head] =
                {little(physical(buffer.data())), little(static_cast<u32>(remaining)), little(u16{2}), 0};
            barrier();
            if (available_ != used_ || little(*reinterpret_cast<volatile u16*>(&queue_.used.index)) != used_)
            {
                busy_ = false;
                return fail("unexpected Virtio RNG completion before submission");
            }
            queue_.available.ring[head] = little(head);
            barrier();
            *reinterpret_cast<volatile u16*>(&queue_.available.index) = little(++available_);
            barrier();
            transport_.notify(0);
            const auto ready = [&]
            {
                barrier();
                return little(*reinterpret_cast<volatile u16*>(&queue_.used.index)) != used_;
            };
            const auto clock = [] { return arch::monotonic_nanoseconds(); };
            const auto signalled = [&] { return signalled_.take(); };
            interrupt::DeviceCompletion completion_wait{irq_};
            const auto wait = [&] { return completion_wait.wait(); };
            auto waited = completion_wait.interrupt_mode() ? detail::wait_until(
                                                                 detail::entropy_request,
                                                                 ready,
                                                                 signalled,
                                                                 clock,
                                                                 started.value(),
                                                                 detail::request_deadline_ns,
                                                                 wait
                                                             )
                                                           : detail::poll_until(
                                                                 detail::entropy_request,
                                                                 ready,
                                                                 clock,
                                                                 started.value(),
                                                                 detail::request_deadline_ns
                                                             );
            barrier();
            // An unacknowledged request may still own its buffer.
            if (!waited)
            {
                busy_ = false;
                return fail(waited.message());
            }
            const u16 observed = little(*reinterpret_cast<volatile u16*>(&queue_.used.index));
            const UsedElement raw = queue_.used.ring[used_ % queue_size];
            const UsedElement element{little(raw.id), little(raw.length)};
            if (!irq_.bound())
            {
                transport_.acknowledge(); // Bound: the bottom half reads the ISR.
            }
            if (observed != available_ || element.id != head || element.length == 0 || element.length > remaining)
            {
                busy_ = false;
                return fail("invalid Virtio RNG completion");
            }
            ++used_;
            interrupt::count_device_wait(completion_wait);
            for (usize i = 0; i < element.length; ++i)
            {
                staging[complete + i] = buffer[i];
            }
            complete += element.length;
        }
        busy_ = false;
        for (usize i = 0; i < out.size(); ++i)
        {
            out[i] = staging[i];
        }
        return Status::success();
    }

    Status capability_shutdown()
    {
        return detail::request_capability(irq_.request_gate(), [&] { return capability_locked(); });
    }

    Status preflight_shutdown()
    {
        const RequestGate::Guard gate(irq_.request_gate());
        return gate.status() ? preflight_locked() : gate.status();
    }

private:
    Status capability_locked()
    {
        if (shutdown_started_)
        {
            return Status::unsupported("Virtio RNG shutdown owner is not active and qualified");
        }
        return {};
    }

    Status preflight_locked()
    {
        if (auto status = capability_locked(); !status)
        {
            return status;
        }
        if (!ready_)
        {
            return Status::unsupported("Virtio device is no longer ready");
        }
        const auto status = transport_.status();
        if ((status & 15) != 15 || (status & (64 | 128)))
        {
            return Status::unsupported("Virtio RNG shutdown transport state is not qualified");
        }
        if (busy_ || available_ != used_)
        {
            return Status::busy("Virtio RNG shutdown has an outstanding request");
        }
        barrier();
        if (little(*reinterpret_cast<volatile const u16*>(&queue_.available.index)) != available_
            || little(*reinterpret_cast<volatile const u16*>(&queue_.used.index)) != used_)
        {
            return Status::busy("Virtio RNG shutdown queue ownership differs");
        }
        return {};
    }

public:
    Status stop_shutdown()
    {
        const RequestGate::Guard gate(irq_.request_gate());
        if (!gate.status())
        {
            return gate.status();
        }
        if (shutdown_started_)
        {
            return shutdown_finished_ ? shutdown_status_ : Status::busy("Virtio RNG shutdown is active");
        }
        if (auto status = preflight_locked(); !status)
        {
            return status;
        }
        if (auto status = detail::detach_device(irq_); !status)
        {
            return status;
        }
        shutdown_started_ = true;
        shutdown_status_ = detail::reset_device(transport_, detail::entropy_reset, io_timeout_ns);
        ready_ = false;
        if (shutdown_status_)
        {
            claimed_ = false;
            shutdown_status_ = pci::rollback_probe(transport_).status();
        }
        shutdown_finished_ = true;
        return shutdown_status_;
    }

private:
    Status fail(std::string_view reason)
    {
        ready_ = false;
        transport_.status(transport_.status() | 128);
        return Status::would_block(reason);
    }

    NativeTransport transport_{};

    static void serve_interrupt(void* context, interrupt::IrqLine)
    {
        auto& device = *static_cast<VirtioRng*>(context);
        if (device.transport_.acknowledge())
        {
            device.signalled_.raise();
        }
    }

    Queue& queue_;
    u16 available_{}, used_{};
    detail::DeviceSignal signalled_{};
    using RequestGate = smp::ServingGate<smp::LockRank::block_request>;
    interrupt::DeviceIrq<interrupt::DeviceWait::entropy> irq_{*this, &VirtioRng::serve_interrupt};
    bool ready_{}, busy_{}, shutdown_started_{}, shutdown_finished_{};
    Status shutdown_status_{};
};

Queue native_queue{};
VirtioRng* candidate{};
alignas(VirtioRng) std::byte rng_storage[sizeof(VirtioRng)];
VirtioRng* rng{};
bool rng_probe_attempted{};
Status rng_probe_result{};
} // namespace

Result<driver::EntropySource*> probe_virtio_rng()
{
    if (rng)
    {
        return static_cast<driver::EntropySource*>(rng);
    }
    if (rng_probe_attempted)
    {
        return rng_probe_result;
    }
    rng_probe_attempted = true;
    rng_probe_result = Status::busy("original Virtio RNG probe is active");
    candidate = new (rng_storage) VirtioRng(native_queue);
    rng_probe_result = candidate->initialize();
    if (!rng_probe_result)
    {
        return rng_probe_result;
    }
    rng = candidate;
    return static_cast<driver::EntropySource*>(rng);
}

Status abort_virtio_rng_probe()
{
    return candidate ? candidate->abort_probe() : Status{};
}

static Status check_rng_owner(const driver::EntropySource* source)
{
    if (!rng)
    {
        if (!source && (!rng_probe_attempted || rng_probe_result.code() == StatusCode::not_found))
        {
            return {};
        }
        return Status::unsupported("shutdown entropy owner is unknown or its initialization failed");
    }
    if (source != static_cast<const driver::EntropySource*>(rng))
    {
        return Status::unsupported("shutdown entropy source is not the original published Virtio owner");
    }
    return {};
}

Status capability_virtio_rng_shutdown(const driver::EntropySource* source)
{
    if (auto status = check_rng_owner(source); !status || !rng)
    {
        return status;
    }
    return rng->capability_shutdown();
}

Status preflight_virtio_rng_shutdown(const driver::EntropySource* source)
{
    if (auto status = check_rng_owner(source); !status || !rng)
    {
        return status;
    }
    return rng->preflight_shutdown();
}

Status stop_virtio_rng_shutdown(const driver::EntropySource* source)
{
    if (!rng)
    {
        return preflight_virtio_rng_shutdown(source);
    }
    if (source != static_cast<const driver::EntropySource*>(rng))
    {
        return Status::unsupported("shutdown entropy source is not the original published Virtio owner");
    }
    return rng->stop_shutdown();
}

} // namespace os::drivers
