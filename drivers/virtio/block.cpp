#include "block.hpp"

#include "ok/arch/clock.hpp"
#include "ok/interrupt/platform.hpp"
#include "ok/smp/gate.hpp"
#include "probe.hpp"
#include "traffic.hpp"
#include "transport.hpp"

#include <array>
#include <new>
#include <utility>

namespace os::drivers
{
namespace
{
using namespace ok;
constexpr usize queue_size = 8;
constexpr usize transfer_size = 4096;
constexpr u32 feature_readonly = 1u << 5;
constexpr u32 feature_flush = 1u << 9;
// Probe and reset handshakes poll registers a live device updates at once.
// Requests wait for host I/O and use detail::request_deadline_ns.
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
    u32 id, length;
};

struct Used
{
    u16 flags;
    u16 index;
    UsedElement ring[queue_size];
    u16 available_event;
};

// Legacy MMIO requires the descriptor/available region followed by a 4 KiB
// aligned used ring. Modern transports can use the same physical arrangement.
struct Request
{
    u32 type, reserved;
    u64 sector;
};

struct alignas(4096) Queue
{
    Descriptor descriptors[queue_size]{};
    Available available{};
    alignas(4096) Used used{};
    alignas(16) Request request{};
    alignas(16) std::array<std::byte, transfer_size> buffer{};
    u8 completion{};
};

static_assert(offsetof(Queue, used) == 4096);

using MmioTransport = virtio::StaticTransport<virtio::MmioTransport, 2>;
using PciTransport = virtio::StaticTransport<virtio::PciTransport, 2>;

template <typename Transport>
class VirtioBlock final : public driver::BlockDevice
{
public:
    explicit VirtioBlock(Queue& queue)
        : queue_(queue)
    {
    }

    Status initialize()
    {
        if (shutdown_started_)
        {
            return Status::would_block("Virtio block shutdown closed admission");
        }
        return detail::probe_device(
            transport_,
            claimed_,
            detail::block_reset,
            io_timeout_ns,
            [this] { return start(); }
        );
    }

    Status abort_probe()
    {
        ready_ = false;
        return detail::abort_probe(transport_, claimed_, detail::block_reset, io_timeout_ns);
    }

private:
    bool claimed_{};

    Status start()
    {
        auto features =
            virtio::negotiate_features(transport_, feature_readonly | feature_flush, 0, transport_.legacy());
        if (!features)
        {
            return fail(features.status().message());
        }
        flush_ = features.value() & feature_flush;
        writable_ = !(features.value() & feature_readonly) && flush_;
        capacity_ = transport_.capacity();
        if (!capacity_)
        {
            return fail("Virtio block capacity is zero or unstable");
        }
        queue_.available.flags = little(u16{1}); // Polling, no device interrupt.
        if (auto result = transport_.setup(queue_); !result)
        {
            transport_.status(transport_.status() | 128);
            return result;
        }
        if (!virtio::start_device(transport_, transport_.legacy()))
        {
            return fail("Virtio rejected DRIVER_OK");
        }
        ready_ = true;
        return Status::success();
    }

public:
    driver::BlockGeometry geometry() const override
    {
        return {capacity_, 512, writable_ && ready_};
    }

    driver::BlockIoStats io_stats() const override
    {
        return stats_;
    }

    Status read_blocks(u64 first, std::span<std::byte> out) override
    {
        // The shared bounce buffer belongs to the whole transfer.
        const RequestGate::Guard gate(irq_.request_gate());
        if (!gate.status())
        {
            return gate.status();
        }
        if (auto result = validate(first, out.size()); !result)
        {
            return result;
        }
        const auto size = out.size();
        while (!out.empty())
        {
            const auto count = out.size() < transfer_size ? out.size() : transfer_size;
            if (auto result = request(0, first, count); !result)
            {
                return result;
            }
            for (usize i = 0; i < count; ++i)
            {
                out[i] = queue_.buffer[i];
            }
            first += count / 512;
            out = out.subspan(count);
        }
        ++stats_.read_operations;
        stats_.bytes_read += size;
        disk_bytes.add(size);
        return Status::success();
    }

    Status write_blocks(u64 first, std::span<const std::byte> in) override
    {
        const RequestGate::Guard gate(irq_.request_gate());
        if (!gate.status())
        {
            return gate.status();
        }
        if (!writable_)
        {
            return Status::denied("Virtio block is read-only or lacks FLUSH");
        }
        if (auto result = validate(first, in.size()); !result)
        {
            return result;
        }
        const auto size = in.size();
        while (!in.empty())
        {
            const auto count = in.size() < transfer_size ? in.size() : transfer_size;
            for (usize i = 0; i < count; ++i)
            {
                queue_.buffer[i] = in[i];
            }
            if (auto result = request(1, first, count); !result)
            {
                return result;
            }
            first += count / 512;
            in = in.subspan(count);
        }
        ++stats_.write_operations;
        stats_.bytes_written += size;
        disk_bytes.add(size);
        return Status::success();
    }

    Status flush() override
    {
        const RequestGate::Guard gate(irq_.request_gate());
        if (!gate.status())
        {
            return gate.status();
        }
        if (!flush_)
        {
            return Status::unsupported("Virtio block FLUSH is unavailable");
        }
        return request(4, 0, 0);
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
            return Status::would_block("Virtio block shutdown already consumed its transport");
        }
        if (transport_.legacy())
        {
            return Status::unsupported("clean shutdown has no qualified legacy Virtio block transport");
        }
        if (!writable_ || !flush_ || !capacity_)
        {
            return Status::unsupported("Virtio block shutdown requires a writable FLUSH transport");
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
        if ((status & 15) != 15 || (status & (64 | 128)) || transport_.capacity() != capacity_ || stats_.errors)
        {
            return Status::unsupported("Virtio block shutdown transport state is not qualified");
        }
        if (busy_ || available_ != used_)
        {
            return Status::busy("Virtio block shutdown has an outstanding request");
        }
        barrier();
        if (little(*reinterpret_cast<volatile u16*>(&queue_.available.index)) != available_
            || little(*reinterpret_cast<volatile u16*>(&queue_.used.index)) != used_)
        {
            return Status::busy("Virtio block shutdown queue ownership differs");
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
            return shutdown_finished_ ? shutdown_status_ : Status::busy("Virtio block shutdown is active");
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
        ready_ = false;
        shutdown_status_ = abort_probe();
        shutdown_finished_ = true;
        return shutdown_status_;
    }

private:
    Status fail(std::string_view message)
    {
        ready_ = false;
        transport_.status(transport_.status() | 128);
        ++stats_.errors;
        return Status::fault(message);
    }

    Status validate(u64 first, usize size) const
    {
        if (shutdown_started_)
        {
            return Status::would_block("Virtio block shutdown closed admission");
        }
        if (!ready_)
        {
            return Status::not_initialized("Virtio block is not ready");
        }
        if (size % 512 || first > capacity_ || size / 512 > capacity_ - first)
        {
            return Status::invalid_argument("Virtio block transfer is out of range");
        }
        return Status::success();
    }

    Status request(u32 type, u64 sector, usize size)
    {
        if (shutdown_started_)
        {
            return Status::would_block("Virtio block shutdown closed admission");
        }
        if (!ready_)
        {
            return Status::not_initialized("Virtio block is not ready");
        }
        if (busy_)
        {
            return Status::busy("Virtio block request is already active");
        }
        if (detail::attach_device(irq_, transport_))
        {
            queue_.available.flags = 0;
            barrier();
        }
        auto started = arch::monotonic_nanoseconds();
        if (!started)
        {
            return started.status();
        }
        busy_ = true;
        queue_.request = {little(type), 0, little(sector)};
        queue_.completion = 0xff;
        queue_.descriptors[0] =
            {little(physical(&queue_.request)), little(u32{sizeof(queue_.request)}), little(u16{1}), little(u16{1})};
        const u16 tail = size ? 2 : 1;
        if (size)
        {
            queue_.descriptors[1] = {
                little(physical(queue_.buffer.data())),
                little(static_cast<u32>(size)),
                little(static_cast<u16>(type == 0 ? 3 : 1)),
                little(u16{2})
            };
        }
        queue_.descriptors[tail] = {little(physical(&queue_.completion)), little(u32{1}), little(u16{2}), 0};
        queue_.available.ring[available_ % queue_size] = 0;
        barrier();
        *reinterpret_cast<volatile u16*>(&queue_.available.index) = little(++available_);
        barrier();
        if (!transport_.notify())
        {
            busy_ = false;
            return fail("Virtio notification unavailable");
        }
        const auto ready = [&]
        {
            barrier();
            return little(*reinterpret_cast<volatile u16*>(&queue_.used.index)) != used_;
        };
        const auto clock = [] { return arch::monotonic_nanoseconds(); };
        const auto signalled = [&] { return signalled_.take(); };
        interrupt::DeviceCompletion completion_wait{irq_};
        const auto wait = [&] { return completion_wait.wait(); };
        const auto completed =
            completion_wait.interrupt_mode()
                ? detail::wait_until(
                      detail::block_request,
                      ready,
                      signalled,
                      clock,
                      started.value(),
                      detail::request_deadline_ns,
                      wait
                  )
                : detail::poll_until(detail::block_request, ready, clock, started.value(), detail::request_deadline_ns);
        barrier();
        busy_ = false;
        // A failed wait retires this device. Queue memory remains static and
        // cannot be reused while a late DMA completion may still arrive.
        if (!completed)
        {
            return fail(completed.message());
        }
        interrupt::count_device_wait(completion_wait);
        const auto observed = little(*reinterpret_cast<volatile u16*>(&queue_.used.index));
        const auto element = queue_.used.ring[used_ % queue_size];
        ++used_;
        // With the line bound only the bottom half reads the ISR: a read here
        // drops INTx under an interrupt the CPU has not taken yet, and the
        // 8259 then delivers it as spurious.
        if (!irq_.bound())
        {
            transport_.acknowledge();
        }
        const auto length = little(element.length);
        const auto expected = type == 0 ? size + 1 : 1;
        if (observed != used_ || little(element.id) != 0 || length == 0 || length > expected)
        {
            return fail("invalid Virtio block completion");
        }
        const auto completion = *reinterpret_cast<volatile u8*>(&queue_.completion);
        if (completion == 1 || completion == 2)
        {
            ++stats_.errors;
            return completion == 2 ? Status::unsupported("Virtio block request is unsupported")
                                   : Status::fault("Virtio block request failed");
        }
        if (completion != 0 || length != expected)
        {
            return fail("invalid Virtio block success status or length");
        }
        return Status::success();
    }

    static void serve_interrupt(void* context, interrupt::IrqLine)
    {
        auto& device = *static_cast<VirtioBlock*>(context);
        if (device.transport_.acknowledge())
        {
            device.signalled_.raise();
        }
    }

    Transport transport_{};
    Queue& queue_;
    detail::DeviceSignal signalled_{};
    using RequestGate = smp::ServingGate<smp::LockRank::block_request>;
    interrupt::DeviceIrq<interrupt::DeviceWait::block> irq_{*this, &VirtioBlock::serve_interrupt};
    u16 available_{}, used_{};
    u64 capacity_{};
    bool writable_{}, flush_{}, ready_{}, busy_{}, shutdown_started_{}, shutdown_finished_{};
    Status shutdown_status_{};
    driver::BlockIoStats stats_{};
};

#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
using NativeDisk = VirtioBlock<MmioTransport>;
#else
using NativeDisk = VirtioBlock<PciTransport>;
#endif
alignas(NativeDisk) std::byte peer_storage[sizeof(NativeDisk)];
Queue peer_queue{};
NativeDisk* peer{};
bool peer_attempted{};
NativeDisk* candidate{};
alignas(NativeDisk) std::byte disk_storage[sizeof(NativeDisk)];
NativeDisk* disk{};
Queue native_queue{};
bool disk_probe_attempted{};
Status disk_probe_result{};
} // namespace

Result<driver::BlockDevice*> probe_virtio_block()
{
    if (disk)
    {
        return static_cast<driver::BlockDevice*>(disk);
    }
    if (disk_probe_attempted)
    {
        return disk_probe_result;
    }
    disk_probe_attempted = true;
    disk_probe_result = Status::busy("original Virtio block probe is active");
    candidate = new (disk_storage) NativeDisk(native_queue);
    disk_probe_result = candidate->initialize();
    if (!disk_probe_result)
    {
        return disk_probe_result;
    }
    disk = candidate;
    return static_cast<driver::BlockDevice*>(disk);
}

Result<driver::BlockDevice*> probe_installation_peer()
{
    // Discovery skips claimed transports. Only the live image asks for a second disk.
    if (!disk || peer_attempted)
    {
        return Status::busy("second Virtio probe");
    }
    peer_attempted = true;
    auto* next = new (peer_storage) NativeDisk(peer_queue);
    if (auto status = next->initialize(); !status)
    {
        return status;
    }
    peer = next;
    return static_cast<driver::BlockDevice*>(peer);
}

Status abort_virtio_block_probe()
{
    return candidate ? candidate->abort_probe() : Status{};
}

static Status check_block_owner(const driver::BlockDevice& device)
{
    if (!disk || static_cast<const driver::BlockDevice*>(disk) != &device)
    {
        return Status::unsupported("shutdown block device is not the original published Virtio transport");
    }
    return {};
}

Status capability_virtio_block_shutdown(const driver::BlockDevice& device)
{
    if (auto status = check_block_owner(device); !status)
    {
        return status;
    }
    if (peer)
    {
        if (auto status = peer->capability_shutdown(); !status)
        {
            return status;
        }
    }
    return disk->capability_shutdown();
}

Status preflight_virtio_block_shutdown(const driver::BlockDevice& device)
{
    if (auto status = check_block_owner(device); !status)
    {
        return status;
    }
    if (peer)
    {
        if (auto status = peer->preflight_shutdown(); !status)
        {
            return status;
        }
    }
    return disk->preflight_shutdown();
}

Status stop_virtio_block_shutdown(const driver::BlockDevice& device)
{
    if (!disk || &device != disk)
    {
        return Status::unsupported("Virtio block shutdown requires the original published transport");
    }
    if (peer)
    {
        if (auto status = peer->stop_shutdown(); !status)
        {
            return status;
        }
    }
    return disk->stop_shutdown();
}
} // namespace os::drivers
