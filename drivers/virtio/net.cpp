#include "net.hpp"

#include <ok/arch/clock.hpp>
#include <ok/interrupt/platform.hpp>
#include <ok/smp/lock.hpp>
#include "net_events.hpp"
#include "net_queue.hpp"
#include "net_receive.hpp"
#include "net_shutdown.hpp"
#include "probe.hpp"
#include "traffic.hpp"
#include "transport.hpp"

#include <atomic>
#include <utility>

namespace os::drivers
{
namespace
{
using namespace ok;
using namespace net_detail;
constexpr usize header_size = 12, frame_capacity = 1514;
constexpr u32 mac_feature = 1u << 5, status_feature = 1u << 16;
// Reset handshakes poll a register a live device updates at once. Transmit
// completions wait for the host network backend and use
// detail::request_deadline_ns.
constexpr u64 reset_timeout_ns = 2'000'000'000;

using virtio::barrier;
using virtio::physical;
using MmioTransport = virtio::StaticTransport<virtio::MmioTransport, 1>;
using PciTransport = virtio::StaticTransport<virtio::PciTransport, 1>;
#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
using NativeTransport = MmioTransport;
#else
using NativeTransport = PciTransport;
#endif
NativeTransport transport{};

struct Queue
{
    Ring ring{};
    Ownership ownership{};
    alignas(16) std::array<std::array<std::byte, header_size + frame_capacity>, queue_size> buffers{};
};

// One supported device, static DMA lifetime. A failed reset quarantines storage.
alignas(4096) Queue rx{}, tx{};
ReceivedPackets received{};
VirtioNetDevice* owner{};
// Once the kernel's interrupt service runs, RX and TX completions raise the
// device's line: its bottom half acknowledges the device, signals a waiting
// transmit and posts the kernel's network event source, whose loop then
// serves the TX ledger and RX queue; it no longer polls them. An interrupt
// another device raised on a shared line does neither.
constinit NetworkEvents network_events{};
constinit detail::DeviceSignal signalled{};
// A configuration change not yet read. Acknowledging the device forgets its cause.
constinit std::atomic<u32> configuration_changed{};
// The driver's rings (kernel rank device, class A): the TX and RX ledgers and
// the copied RX queue. A ring operation holds it for memory work and device
// register access only, never across a wait; bottom halves take nothing here.
constinit smp::RankedSpinLock<smp::LockRank::device> device_lock{};
using DeviceGuard = smp::RankedSpinLock<smp::LockRank::device>::Guard;

u32 acknowledge()
{
    const auto cause = transport.acknowledge();
    if (cause & 2)
    {
        configuration_changed.store(1, std::memory_order_release);
    }
    return cause;
}

u16 used_index(Queue& queue)
{
    const auto value = *reinterpret_cast<volatile u16*>(&queue.ring.used.index);
    barrier();
    return little(value);
}

UsedElement used_element(Queue& queue, u16 index)
{
    auto& entry = queue.ring.used.ring[index % queue_size];
    const auto id = *reinterpret_cast<volatile u32*>(&entry.id);
    const auto length = *reinterpret_cast<volatile u32*>(&entry.length);
    barrier();
    return {little(id), little(length)};
}

Status inspect_transmit()
{
    // COMMIT already counted the remaining owners.
    auto snapshot = tx.ownership;
    return reap_transmit(snapshot, used_index(tx), queue_size, [](u16 index) { return used_element(tx, index); })
        .status();
}

Status publish(Queue& queue, u16 id, bool writable)
{
    const auto length =
        writable ? static_cast<u32>(queue.buffers[id].size()) : little(queue.ring.descriptors[id].length);
    if (auto status = queue.ownership.publish(id, length); !status)
    {
        return status;
    }
    queue.ring.descriptors[id].address = little(physical(queue.buffers[id].data()));
    queue.ring.descriptors[id].length = little(length);
    queue.ring.descriptors[id].flags = little(static_cast<u16>(writable ? 2 : 0));
    queue.ring.descriptors[id].next = 0;
    queue.ring.available.ring[static_cast<u16>(queue.ownership.published() - 1) % queue_size] = little(id);
    barrier();
    *reinterpret_cast<volatile u16*>(&queue.ring.available.index) = little(queue.ownership.published());
    barrier();
    return Status::success();
}
} // namespace

void VirtioNetDevice::serve_interrupt(void*, interrupt::IrqLine)
{
    if (!acknowledge())
    {
        return;
    }
    signalled.raise();
    network_events.post();
}

Status VirtioNetDevice::capability_locked() const
{
    const bool owned = owner == this;
    return net_shutdown_capability(
        {owned, active_, retired_ || (owner && !owned), owned && active_ && transport.status() == 15}
    );
}

Status VirtioNetDevice::shutdown_capability() const
{
    // The loader can ask while the network service is starting the link.
    return this == &virtio_net_device() ? Status{} : Status::unsupported();
}

Status VirtioNetDevice::shutdown_owner() const
{
    if (retired_ || (owner && owner != this) || active_ != (owner == this))
    {
        return Status::unsupported("Virtio net ownership unresolved");
    }
    return {};
}

Status VirtioNetDevice::shutdown_transmit_idle(usize& pending)
{
    const DeviceGuard guard(device_lock);
    if (!active_ || owner != this)
    {
        return transmit_sample(tx.ownership, capability_locked(), pending);
    }
    const auto reaped = poll_transmit_locked(queue_size);
    return transmit_sample(tx.ownership, reaped.status(), pending);
}

Status VirtioNetDevice::shutdown_preflight() const
{
    const DeviceGuard guard(device_lock);
    if (auto status = capability_locked(); !status || !active_)
    {
        return status;
    }
    return inspect_transmit();
}

Status VirtioNetDevice::start()
{
    if (active_ || retired_ || owner)
    {
        return Status::invalid_argument("Virtio net storage is active or quarantined");
    }
    bool claimed = false;
    auto status = detail::probe_device(
        transport,
        claimed,
        detail::network_reset,
        reset_timeout_ns,
        [&]() -> Status
        {
            // Device reset acknowledges DMA quiescence before queue memory reuse.
            rx = {};
            tx = {};
            received.reset();
            const auto features = virtio::negotiate_features(transport, mac_feature | status_feature, mac_feature);
            if (!features)
            {
                return features.status();
            }
            reports_carrier_ = features.value() & status_feature;
            carrier_ = true;
            configuration_changed.store(1, std::memory_order_relaxed);
            if (!transport.configuration().load(0, mac_) || (mac_[0] & 1) || mac_ == std::array<u8, 6>{})
            {
                return Status::fault("Virtio net MAC is unstable or invalid");
            }
            if (auto status = transport.setup(0, rx.ring); !status)
            {
                return status;
            }
            if (auto status = transport.setup(1, tx.ring); !status)
            {
                return status;
            }
            rx.ring.available.flags = little(u16{1});
            tx.ring.available.flags = little(u16{1});
            for (u16 id = 0; id < queue_size; ++id)
            {
                if (auto status = publish(rx, id, true); !status)
                {
                    return status;
                }
            }
            if (!virtio::start_device(transport))
            {
                return Status::fault("Virtio net failed DRIVER_OK");
            }
            if (!transport.notify(0))
            {
                return Status::fault("Virtio net RX notification unavailable");
            }
            return {};
        }
    );
    // A failed configuration rollback can outlive an acknowledged reset.
    restore_only_ = !claimed && pci::pending(transport);
    if (claimed || restore_only_)
    {
        owner = this;
    }
    if (!status)
    {
        retired_ = owner == this;
        return status;
    }
    active_ = true;
    attach_interrupt();
    return Status::success();
}

Status VirtioNetDevice::stop()
{
    if (owner != this)
    {
        return Status::not_initialized("Virtio net is not owned by this device");
    }
    if (!restore_only_)
    {
        if (auto status = detail::detach_device(irq_); !status)
        {
            return status;
        }
        network_events.clear();
        active_ = false;
        const auto status = detail::reset_device(transport, detail::network_reset, reset_timeout_ns);
        if (!status)
        {
            retired_ = true;
            return status;
        }
        restore_only_ = true;
    }
    // The ordered reset acknowledgement closes the last DMA race with preflight.
    const auto completion = inspect_transmit();
    // A partial restore may already have disabled decoding. Never touch MMIO again.
    const auto restored = pci::rollback_probe(transport);
    if (!restored)
    {
        retired_ = true;
        return restored.status();
    }
    if (restored.value())
    {
        mac_ = {};
    }
    rx = {};
    tx = {};
    received.reset();
    owner = nullptr;
    restore_only_ = retired_ = false;
    return completion;
}

Result<u16> VirtioNetDevice::submit_transmit(std::span<const std::byte> frame)
{
    const DeviceGuard guard(device_lock);
    return submit_transmit_locked(frame);
}

Result<u16> VirtioNetDevice::submit_transmit_locked(std::span<const std::byte> frame)
{
    if (!active_ || owner != this)
    {
        return Status::not_initialized("Virtio net is not active");
    }
    if (frame.size() < 14 || frame.size() > frame_capacity)
    {
        return Status::invalid_argument("invalid untagged Ethernet frame size");
    }
    if (transport.status() != 15)
    {
        active_ = false;
        retired_ = true;
        return Status::fault("Virtio net device needs reset");
    }
    const auto available = tx.ownership.free_descriptor();
    if (!available)
    {
        return available.status();
    }
    const auto id = available.value();
    for (usize i = 0; i < header_size; ++i)
    {
        tx.buffers[id][i] = std::byte{};
    }
    for (usize i = 0; i < frame.size(); ++i)
    {
        tx.buffers[id][header_size + i] = frame[i];
    }
    tx.ring.descriptors[id].length = little(static_cast<u32>(header_size + frame.size()));
    if (auto status = publish(tx, id, false); !status)
    {
        active_ = false;
        retired_ = true;
        return status;
    }
    if (!transport.notify(1))
    {
        active_ = false;
        retired_ = true;
        return Status::fault("Virtio net notification unavailable");
    }
    network_bytes.add(frame.size());
    return id;
}

Status VirtioNetDevice::try_transmit(std::span<const std::byte> frame)
{
    const auto submitted = submit_transmit(frame);
    return submitted ? Status::success() : submitted.status();
}

usize VirtioNetDevice::transmit_credit() const
{
    return active_ && owner == this ? queue_size - tx.ownership.count() : 0;
}

Result<usize> VirtioNetDevice::poll_transmit(usize budget)
{
    if (!budget || budget > queue_size)
    {
        return Status::invalid_argument("Virtio net TX reap budget must be between one and eight");
    }
    if (active_ && owner == this)
    {
        attach_interrupt();
    }
    const DeviceGuard guard(device_lock);
    auto result = poll_transmit_locked(budget);
    if (result && result.value() && !network_events.bound())
    {
        acknowledge();
    }
    if (result)
    {
        sample_carrier();
    }
    return result;
}

// Reading the configuration leaves the guest, so only after a change, or
// always where no interrupt could announce one.
void VirtioNetDevice::sample_carrier()
{
    if (!reports_carrier_ || (!configuration_changed.exchange(0, std::memory_order_acq_rel) && network_events.bound()))
    {
        return;
    }
    std::array<u16, 1> status{};
    if (transport.configuration().load(6, status))
    {
        carrier_ = status[0] & 1;
    }
    else
    {
        configuration_changed.store(1, std::memory_order_relaxed);
    }
}

Result<usize> VirtioNetDevice::poll_transmit_locked(usize budget)
{
    if (!active_ || owner != this)
    {
        return Status::not_initialized("Virtio net is not active");
    }
    if (transport.status() != 15)
    {
        active_ = false;
        retired_ = true;
        return Status::fault("Virtio net device needs reset");
    }
    auto result =
        reap_transmit(tx.ownership, used_index(tx), budget, [](u16 index) { return used_element(tx, index); });
    if (!result)
    {
        active_ = false;
        retired_ = true;
    }
    return result;
}

void VirtioNetDevice::attach_interrupt()
{
    if (!detail::attach_device(irq_, transport))
    {
        return;
    }
    rx.ring.available.flags = 0;
    tx.ring.available.flags = 0;
    barrier();
    network_events.publish();
}

Status VirtioNetDevice::transmit(std::span<const std::byte> frame)
{
    if (!active_ || owner != this)
    {
        return Status::not_initialized("Virtio net is not active");
    }
    if (transport.status() != 15)
    {
        active_ = false;
        retired_ = true;
        return Status::fault("Virtio net device needs reset");
    }
    if (frame.size() < 14 || frame.size() > frame_capacity)
    {
        return Status::invalid_argument("invalid untagged Ethernet frame size");
    }
    const auto started = arch::monotonic_nanoseconds();
    if (!started)
    {
        return started.status();
    }
    attach_interrupt();
    const auto submitted = submit_transmit(frame);
    if (!submitted)
    {
        return submitted.status();
    }
    const auto id = submitted.value();
    Status completion_status{};
    const auto ready = [&]
    {
        const auto completed = poll_transmit();
        if (!completed)
        {
            completion_status = completed.status();
            return true;
        }
        return !tx.ownership.owns(id);
    };
    const auto clock = [] { return arch::monotonic_nanoseconds(); };
    const auto signalled_now = [] { return signalled.take(); };
    interrupt::DeviceCompletion completion_wait{irq_};
    const auto wait = [&] { return completion_wait.wait(); };
    auto status =
        completion_wait.interrupt_mode()
            ? detail::wait_until(
                  detail::network_transmit,
                  ready,
                  signalled_now,
                  clock,
                  started.value(),
                  detail::request_deadline_ns,
                  wait
              )
            : detail::poll_until(detail::network_transmit, ready, clock, started.value(), detail::request_deadline_ns);
    if (!completion_status)
    {
        return completion_status;
    }
    // A missed deadline leaves the link up. The TX ledger still owns the
    // descriptor and its copied frame, so a late completion is reaped by a
    // later poll_transmit() exactly as on the kernel's asynchronous path, and a
    // device that has stopped fills the queue (would_block) without exposing a
    // buffer the device may still read. Faults and a device that needs reset
    // still retire the link.
    if (status)
    {
        interrupt::count_device_wait(completion_wait);
    }
    return status;
}

usize VirtioNetDevice::receive_pending() const
{
    return active_ && owner == this ? received.count() : 0;
}

usize VirtioNetDevice::receive_credit() const
{
    return active_ && owner == this ? rx.ownership.count() : 0;
}

Result<usize> VirtioNetDevice::poll_receive(usize budget)
{
    if (!budget || budget > queue_size)
    {
        return Status::invalid_argument("Virtio net RX poll budget must be between one and eight");
    }
    // Bound outside the device lock: binding takes the kernel's own locks.
    if (active_ && owner == this)
    {
        attach_interrupt();
    }
    const DeviceGuard guard(device_lock);
    return poll_receive_locked(budget);
}

Result<usize> VirtioNetDevice::poll_receive_locked(usize budget)
{
    if (!active_ || owner != this)
    {
        return Status::not_initialized("Virtio net is not active");
    }
    if (transport.status() != 15)
    {
        active_ = false;
        retired_ = true;
        return Status::fault("Virtio net device needs reset");
    }
    if (!received.credit())
    {
        return Status::would_block("Virtio net copied RX queue is full");
    }
    const auto index = used_index(rx);
    usize adopted{};
    while (adopted < budget && received.credit() && index != rx.ownership.consumed())
    {
        const auto used = used_element(rx, rx.ownership.consumed());
        if (used.id >= queue_size || used.length > header_size + frame_capacity || used.length < header_size + 14)
        {
            active_ = false;
            retired_ = true;
            return Status::fault("Virtio net RX completion is invalid");
        }
        if (auto status = rx.ownership.validate(index, used.id, used.length); !status)
        {
            active_ = false;
            retired_ = true;
            return status;
        }
        const auto id = static_cast<u16>(used.id);
        // Preserve the admitted no-offload rules. The VERSION_1 num_buffers
        // field is not meaningful because mergeable RX buffers are unnegotiated.
        for (usize i = 0; i < 10; ++i)
        {
            if (rx.buffers[id][i] != std::byte{})
            {
                active_ = false;
                retired_ = true;
                return Status::fault("Virtio net RX uses unnegotiated offloads");
            }
        }
        const auto size = static_cast<usize>(used.length - header_size);
        if (auto status = received.push(id, std::span{rx.buffers[id]}.subspan(header_size, size)); !status)
        {
            active_ = false;
            retired_ = true;
            return status;
        }
        auto completed = rx.ownership.complete(index, id, used.length);
        if (!completed)
        {
            active_ = false;
            retired_ = true;
            return completed.status();
        }
        network_bytes.add(size);
        ++adopted;
    }
    if (adopted && !network_events.bound())
    {
        acknowledge();
    }
    return adopted;
}

Result<usize> VirtioNetDevice::receive(std::span<std::byte> frame)
{
    if (active_ && owner == this)
    {
        attach_interrupt();
    }
    const DeviceGuard guard(device_lock);
    if (!active_ || owner != this)
    {
        return Status::not_initialized("Virtio net is not active");
    }
    if (transport.status() != 15)
    {
        active_ = false;
        retired_ = true;
        return Status::fault("Virtio net device needs reset");
    }
    if (!received.count())
    {
        const auto polled = poll_receive_locked(1);
        if (!polled)
        {
            return polled.status();
        }
        if (!polled.value())
        {
            return Status::not_found("Virtio net RX has no packet");
        }
    }
    const auto copied = received.copy_front(frame);
    if (!copied)
    {
        return copied.status();
    }
    const auto descriptor = received.front_descriptor();
    if (!descriptor)
    {
        active_ = false;
        retired_ = true;
        return descriptor.status();
    }
    const auto id = descriptor.value();
    if (auto status = publish(rx, id, true); !status)
    {
        active_ = false;
        retired_ = true;
        return status;
    }
    const auto released = received.release_front();
    if (!released || released.value() != id)
    {
        active_ = false;
        retired_ = true;
        return Status::fault("Virtio net copied RX release lost descriptor identity");
    }
    if (!transport.notify(0))
    {
        active_ = false;
        retired_ = true;
        return Status::fault("Virtio net notification unavailable");
    }
    return copied.value();
}

VirtioNetDevice& virtio_net_device()
{
    static VirtioNetDevice device;
    return device;
}
} // namespace os::drivers
