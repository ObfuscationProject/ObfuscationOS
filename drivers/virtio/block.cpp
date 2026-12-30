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

using detail::Kind;
using driver::BlockTransfer;
using virtio::barrier;
using virtio::little;
constexpr u32 feature_size = 1u << 1, feature_segments = 1u << 2, feature_mq = 1u << 12;
constexpr u32 feature_indirect = 1u << 28, feature_event = 1u << 29;
constexpr usize max_queues = virtio::queue_capacity;

// The installation peer has its own request gate but shares the counter.
constinit smp::RankedSpinLock<smp::LockRank::device> traffic_lock{};

struct Packet
{
    struct
    {
        u32 type, reserved;
        u64 sector;
    } header{};

    alignas(16) virtio::Descriptor indirect[3]{};
    alignas(16) std::byte buffer[transfer_size]{};
    u8 status{};
};

struct Queue
{
    union
    {
        virtio::Ring<queue_size> full{};
        virtio::Ring<4> small;
    };

    Packet packets[queue_size]{};
};

struct Lane
{
    Queue* queue{};
    u64 bus{};
    u16 available{}, used{}, depth{}, size{};
    detail::BlockSlot slots[queue_size]{};

    u64 address(const void* pointer) const
    {
        return bus + (reinterpret_cast<uptr>(pointer) - reinterpret_cast<uptr>(queue));
    }

    template <class F>
    auto ring(F fn) const
    {
        return size == queue_size ? fn(queue->full) : fn(queue->small);
    }
};

template <class T>
T load(const T& field)
{
    return little(*static_cast<const volatile T*>(&field));
}

template <class T>
void store(T& field, T value)
{
    *static_cast<volatile T*>(&field) = little(value);
}

using MmioTransport = virtio::StaticTransport<virtio::MmioTransport, 2>;
using PciTransport = virtio::StaticTransport<virtio::PciTransport, 2>;

template <typename Transport>
class VirtioBlock final
    : public driver::BlockDevice
    , public driver::BlockQueue
{
public:
    explicit VirtioBlock(Queue& queue)
        : queues_(&queue)
        , bus_(virtio::physical(&queue))
    {
    }

#if defined(OK_NATIVE_MODULE_BUILD)
    explicit VirtioBlock(const NativeModuleContext& context)
        : context_(context)
    {
    }

    const NativeModuleContext& owner() const
    {
        return context_;
    }
#endif

    Status initialize()
    {
        if (shutdown_started_)
        {
            return Status::not_initialized("Virtio block shutdown closed admission");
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
        auto status = detail::abort_probe(transport_, claimed_, detail::block_reset, io_timeout_ns);
#if defined(OK_NATIVE_MODULE_BUILD)
        if (status && allocation_.cpu && !shutdown_started_)
        {
            status = native_module_dma_free_coherent(allocation_);
            if (status)
            {
                allocation_ = {};
            }
        }
#endif
        return status;
    }

private:
    bool claimed_{};

    Status start()
    {
        auto features = virtio::negotiate_features(
            transport_,
            feature_readonly | feature_flush | feature_size | feature_segments | feature_mq | feature_indirect
                | feature_event,
            0,
            transport_.legacy()
        );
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
        indirect_ = features.value() & feature_indirect;
        event_ = features.value() & feature_event;
        std::array<u32, 1> word{};
        const auto config = transport_.configuration();
        if (features.value() & feature_size)
        {
            if (!config.load(8, word) || word[0] < 512)
            {
                return fail("Virtio segment too small");
            }
            if (word[0] < bytes_)
            {
                bytes_ = word[0] & ~511u;
            }
        }
        if ((features.value() & feature_segments) && (!config.load(12, word) || !word[0]))
        {
            return fail("Virtio has no data segments");
        }
        if (features.value() & feature_mq)
        {
            if (!config.load(32, word) || !(word[0] >> 16))
            {
                return fail("Virtio queue count unavailable");
            }
            count_ = (word[0] >> 16) > max_queues ? max_queues : word[0] >> 16;
        }
#if defined(OK_NATIVE_MODULE_BUILD)
        const auto size = sizeof(Queue) * count_;
        auto memory =
            native_module_dma_allocate_coherent(context_, size, native_module_dma_mask(transport_.legacy() ? 44 : 64));
        if (!memory)
        {
            return memory.status();
        }
        allocation_ = memory.value();
        bus_ = allocation_.bus;
        const auto mask = native_module_dma_mask(transport_.legacy() ? 44 : 64);
        if (!allocation_.cpu || allocation_.size < size || bus_ > mask || size - 1 > mask - bus_
            || ((bus_ | reinterpret_cast<uptr>(allocation_.cpu)) & 4095))
        {
            return fail("invalid Virtio queue allocation");
        }
        queues_ = static_cast<Queue*>(allocation_.cpu);
        for (usize i = 0; i < count_; ++i)
        {
            new (queues_ + i) Queue{};
        }
#endif
        for (u16 i = 0; i < count_; ++i)
        {
            auto& lane = lanes_[i];
            lane.queue = queues_ + i;
            lane.bus = bus_ + i * sizeof(Queue);
            const auto limit = transport_.queue_limit(i);
            if (limit < 4)
            {
                if (!i)
                {
                    return fail("Virtio block queue too small");
                }
                count_ = i;
                break;
            }
            lane.size = limit < queue_size ? 4 : queue_size;
            if (lane.size == 4)
            {
                new (&lane.queue->small) virtio::Ring<4>{};
            }
            lane.depth = indirect_ ? lane.size : lane.size / 3;
            depth_ += lane.depth;
            auto status = lane.ring(
                [&](auto& ring)
                {
                    if (event_)
                    {
                        ring.available.used_event = little(u16{0xffff});
                    }
                    else
                    {
                        ring.available.flags = little(u16{1});
                    }
                    return transport_.setup_dma(
                        i,
                        lane.size,
                        lane.address(ring.descriptors),
                        lane.address(&ring.available),
                        lane.address(&ring.used)
                    );
                }
            );
            if (!status)
            {
                return status;
            }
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

    driver::BlockQueue* block_queue() override
    {
        return this;
    }

    driver::BlockLimits limits() const override
    {
        return {depth_, bytes_, false};
    }

    Result<u64> submit(BlockTransfer request) override
    {
        Result<u64> tag{Status::busy()};
        auto status = detail::request_capability(
            irq_.request_gate(),
            [&]
            {
                if (auto valid = detail::validate_transfer(request, limits(), geometry()); !valid)
                {
                    return valid;
                }
                tag = enqueue(request);
                return Status{};
            }
        );
        return status ? tag : status;
    }

    Result<bool> poll_tag(u64 tag) override
    {
        Result<bool> result{false};
        static_cast<void>(detail::request_capability(
            irq_.request_gate(),
            [&]
            {
                auto* slot = lookup(tag);
                if (!slot)
                {
                    result = Status::invalid_argument("unknown Virtio block tag");
                    return Status{};
                }
                if (slot->pending)
                {
                    const bool driven = irq_.bound() && detail::service_block_irqs(irq_, signalled_);
                    const auto timeout = slot->expired(arch::monotonic_nanoseconds());
                    if (!driven || signalled_.take() || timeout)
                    {
                        harvest();
                    }
                    if (timeout && slot->pending)
                    {
                        retire(detail::block_request.timed_out);
                    }
                }
                result = take(tag, *slot);
                return Status{};
            }
        ));
        return result;
    }

    Status read_blocks(u64 first, std::span<std::byte> out) override
    {
        return transfer(Kind::read, first, out, {});
    }

    Status write_blocks(u64 first, std::span<const std::byte> in) override
    {
        return transfer(Kind::write, first, {}, in);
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
        return synchronous({Kind::flush});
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
            return Status::not_initialized("Virtio block shutdown already consumed its transport");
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
        if (outstanding_)
        {
            return Status::busy("Virtio block requests outstanding");
        }
        barrier();
        for (u16 i = 0; i < count_; ++i)
        {
            const auto& lane = lanes_[i];
            if (lane.available != lane.used
                || !lane.ring(
                    [&](auto& ring)
                    { return load(ring.available.index) == lane.available && load(ring.used.index) == lane.used; }
                ))
            {
                return Status::fault("Virtio block queue ownership differs");
            }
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
        if (auto status = preflight_locked(); !status && (!outstanding_ || status.code() != StatusCode::busy))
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
        cancel("Virtio block shutdown");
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
            return Status::not_initialized("Virtio block shutdown closed admission");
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

    Status transfer(Kind kind, u64 first, std::span<std::byte> out, std::span<const std::byte> in)
    {
        const RequestGate::Guard gate(irq_.request_gate());
        if (!gate.status())
        {
            return gate.status();
        }
        if (kind == Kind::write && !writable_)
        {
            return Status::denied("Virtio block is read-only or lacks FLUSH");
        }
        usize left = in.size() + out.size();
        if (auto status = validate(first, left); !status)
        {
            return status;
        }
        while (left)
        {
            const usize count = left < bytes_ ? left : bytes_;
            BlockTransfer request{kind, first};
            if (kind == Kind::read)
            {
                request.out = out.first(count);
                out = out.subspan(count);
            }
            else
            {
                request.in = in.first(count);
                in = in.subspan(count);
            }
            if (auto status = synchronous(request); !status)
            {
                return status;
            }
            first += count / 512;
            left -= count;
        }
        return {};
    }

    detail::BlockSlot* lookup(u64 tag)
    {
        const auto lane = (tag >> 3) & 3;
        auto& slot = lanes_[lane].slots[tag & 7];
        return tag && slot.tag == tag ? &slot : nullptr;
    }

    Result<bool> take(u64 tag, detail::BlockSlot& slot)
    {
        if (slot.pending)
        {
            return false;
        }
        if (slot.request.barrier())
        {
            fenced_ = false;
        }
        --outstanding_;
        if (slot.result && slot.request.kind != Kind::flush)
        {
            const decltype(traffic_lock)::Guard guard(traffic_lock);
            disk_bytes.add(slot.request.out.size() + slot.request.in.size());
        }
        if (slot.result && slot.request.kind == Kind::read)
        {
            ++stats_.read_operations;
            stats_.bytes_read += slot.request.out.size();
        }
        if (slot.result && slot.request.kind == Kind::write)
        {
            ++stats_.write_operations;
            stats_.bytes_written += slot.request.in.size();
        }
        return slot.take(lanes_[(tag >> 3) & 3].queue->packets[tag & 7].buffer);
    }

    void cancel(std::string_view reason)
    {
        for (auto& lane : lanes_)
        {
            for (auto& slot : lane.slots)
            {
                if (slot.pending)
                {
                    slot.finish(Status::fault(reason));
                }
            }
        }
    }

    void retire(std::string_view reason)
    {
        ready_ = false;
        ++stats_.errors;
        // Even a failed reset cannot expose caller memory or recycle a DMA slot.
        if (detail::detach_device(irq_))
        {
            static_cast<void>(detail::reset_device(transport_, detail::block_reset, io_timeout_ns));
        }
        cancel(reason);
    }

    Status synchronous(BlockTransfer request)
    {
        // Retired tags still have results to collect. They cannot make
        // a stopped or failed device usable again.
        if (auto status = validate(0, 0); !status)
        {
            return status;
        }
        if (outstanding_)
        {
            return Status::busy("Virtio tagged I/O active");
        }
        auto tag = enqueue(request);
        if (!tag)
        {
            return tag.status();
        }
        auto& slot = *lookup(tag.value());
        const auto ready = [&]
        {
            if (slot.pending)
            {
                harvest();
            }
            return !slot.pending;
        };
        const auto clock = [] { return arch::monotonic_nanoseconds(); };
        interrupt::DeviceCompletion completion{irq_};
        auto status =
            completion.interrupt_mode()
                ? detail::wait_until(
                      detail::block_request,
                      ready,
                      [&] { return signalled_.take(); },
                      clock,
                      slot.started,
                      detail::request_deadline_ns,
                      [&] { return signalled_.pending() || completion.wait(); }
                  )
                : detail::poll_until(detail::block_request, ready, clock, slot.started, detail::request_deadline_ns);
        if (!status)
        {
            retire(status.message());
        }
        else
        {
            interrupt::count_device_wait(completion);
        }
        return take(tag.value(), slot).status();
    }

    void arm(Lane& lane)
    {
        lane.ring(
            [&](auto& ring)
            {
                if (event_)
                {
                    store(ring.available.used_event, static_cast<u16>(lane.used - (irq_.bound() ? 0 : 1)));
                }
                else
                {
                    store(ring.available.flags, static_cast<u16>(!irq_.bound()));
                }
            }
        );
        barrier();
    }

    Result<u64> enqueue(BlockTransfer request)
    {
        if (auto status = validate(0, 0); !status)
        {
            return status;
        }
        if (generation_ == (~u64{} >> 5))
        {
            return Status::overflow("Virtio block tags exhausted");
        }
        if (fenced_ || (request.barrier() && outstanding_) || outstanding_ == depth_)
        {
            return Status::busy("Virtio block queue full or fenced");
        }
        const auto now = arch::monotonic_nanoseconds();
        if (!now)
        {
            return now.status();
        }
        if (detail::attach_device(irq_, transport_))
        {
            for (u16 i = 0; i < count_; ++i)
            {
                arm(lanes_[i]);
            }
            if (outstanding_)
            {
                signalled_.raise();
            }
        }
        u16 index = smp::current_cpu() % count_;
        for (u16 n = 0; n < count_; ++n)
        {
            auto& lane = lanes_[index];
            for (u16 slot = 0; slot < lane.depth; ++slot)
            {
                auto& item = lane.slots[slot];
                if (!item.tag)
                {
                    const u64 tag = (++generation_ << 5) | (index << 3) | slot;
                    item.begin(tag, request, now.value());
                    ++outstanding_;
                    fenced_ = request.barrier();
                    if (!publish(index, slot, request))
                    {
                        // The head is already visible. Its owner must still poll.
                        retire("Virtio notification unavailable");
                    }
                    return tag;
                }
            }
            if (++index == count_)
            {
                index = 0;
            }
        }
        return Status::busy("Virtio block queues full");
    }

    bool publish(u16 index, u16 slot, BlockTransfer request)
    {
        auto& lane = lanes_[index];
        auto& packet = lane.queue->packets[slot];
        const bool read = request.kind == Kind::read;
        const auto size = static_cast<u32>(request.out.size() + request.in.size());
        packet.header = {little(read ? 0u : size ? 1u : 4u), 0, little(size ? request.first_block : u64{})};
        packet.status = 0xff;
        if (!request.in.empty())
        {
            __builtin_memcpy(packet.buffer, request.in.data(), size);
        }
        const u16 head = indirect_ ? slot : slot * 3;
        const u16 tail = size ? 2 : 1;
        return lane.ring(
            [&](auto& ring)
            {
                auto* chain = indirect_ ? packet.indirect : ring.descriptors + head;
                const u16 first = indirect_ ? 0 : head;
                chain[0] = {
                    little(lane.address(&packet.header)),
                    little(u32{16}),
                    little(u16{1}),
                    little(static_cast<u16>(first + 1))
                };
                if (size)
                {
                    chain[1] = {
                        little(lane.address(packet.buffer)),
                        little(size),
                        little(static_cast<u16>(read ? 3 : 1)),
                        little(static_cast<u16>(first + 2))
                    };
                }
                chain[tail] = {little(lane.address(&packet.status)), little(u32{1}), little(u16{2}), 0};
                if (indirect_)
                {
                    ring.descriptors[head] = {
                        little(lane.address(chain)),
                        little(static_cast<u32>((tail + 1) * sizeof(*chain))),
                        little(u16{4}),
                        0
                    };
                }
                const auto previous = lane.available;
                ring.available.ring[previous % lane.size] = little(head);
                barrier();
                store(ring.available.index, ++lane.available);
                barrier();
                // Each publication advances by one, including 65535 -> 0.
                const bool kick = event_ ? load(ring.used.available_event) == previous : !(load(ring.used.flags) & 1);
                return !kick || transport_.notify(index);
            }
        );
    }

    void harvest()
    {
        bool consumed = false;
        for (u16 i = 0; i < count_; ++i)
        {
            auto& lane = lanes_[i];
            const bool valid = lane.ring(
                [&](auto& ring)
                {
                    for (;;)
                    {
                        const u16 end = load(ring.used.index);
                        barrier();
                        if (static_cast<u16>(end - lane.used) > static_cast<u16>(lane.available - lane.used))
                        {
                            return false;
                        }
                        while (lane.used != end)
                        {
                            consumed = true;
                            const auto& entry = ring.used.ring[lane.used % lane.size];
                            const auto head = load(entry.id);
                            const auto length = load(entry.length);
                            if (head >= lane.size || (!indirect_ && head % 3))
                            {
                                return false;
                            }
                            const auto slot = indirect_ ? head : head / 3;
                            auto& item = lane.slots[slot];
                            const auto expected = 1 + item.request.out.size();
                            const auto status = load(lane.queue->packets[slot].status);
                            if (!item.pending || !length || length > expected || status > 2
                                || (!status && length != expected))
                            {
                                return false;
                            }
                            if (status)
                            {
                                ++stats_.errors;
                                item.finish(
                                    status == 2 ? Status::unsupported("Virtio request unsupported")
                                                : Status::fault("Virtio request failed")
                                );
                            }
                            else
                            {
                                item.finish();
                            }
                            ++lane.used;
                        }
                        // Arm before the final sample. An intervening used entry
                        // may have been posted against the old suppression index.
                        arm(lane);
                        if (load(ring.used.index) == lane.used)
                        {
                            return true;
                        }
                    }
                }
            );
            if (!valid)
            {
                retire("invalid Virtio block completion");
                return;
            }
        }
        if (consumed && !irq_.bound())
        {
            transport_.acknowledge();
        }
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
    Queue* queues_{};
    u64 bus_{};
#if defined(OK_NATIVE_MODULE_BUILD)
    NativeModuleContext context_{};
    DmaCoherentBuffer allocation_{};
#endif
    Lane lanes_[max_queues]{};
    usize bytes_{transfer_size}, depth_{}, outstanding_{};
    u64 generation_{};
    u16 count_{1};
    bool event_{}, indirect_{}, fenced_{};
    detail::DeviceSignal signalled_{};
    using RequestGate = smp::ServingGate<smp::LockRank::block_request>;
    interrupt::DeviceIrq<interrupt::DeviceWait::block> irq_{*this, &VirtioBlock::serve_interrupt};
    u64 capacity_{};
    bool writable_{}, flush_{}, ready_{}, shutdown_started_{}, shutdown_finished_{};
    Status shutdown_status_{};
    driver::BlockIoStats stats_{};
};

#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
using NativeDisk = VirtioBlock<MmioTransport>;
#else
using NativeDisk = VirtioBlock<PciTransport>;
#endif
alignas(NativeDisk) std::byte peer_storage[sizeof(NativeDisk)];

NativeDisk* peer{};
bool peer_attempted{};
NativeDisk* candidate{};
alignas(NativeDisk) std::byte disk_storage[sizeof(NativeDisk)];
NativeDisk* disk{};
#if !defined(OK_NATIVE_MODULE_BUILD)
Queue native_queues[max_queues]{}, peer_queues[max_queues]{};
Queue& native_queue = native_queues[0];
#endif
bool disk_probe_attempted{};
Status disk_probe_result{};
} // namespace

Result<driver::BlockDevice*> probe_virtio_block([[maybe_unused]] const NativeModuleContext* context)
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
#if defined(OK_NATIVE_MODULE_BUILD)
    if (!context)
    {
        return Status::invalid_argument("missing Virtio DMA owner");
    }
    candidate = new (disk_storage) NativeDisk(*context);
#else
    candidate = new (disk_storage) NativeDisk(native_queue);
#endif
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
#if defined(OK_NATIVE_MODULE_BUILD)
    auto* next = new (peer_storage) NativeDisk(disk->owner());
#else
    auto* next = new (peer_storage) NativeDisk(peer_queues[0]);
#endif
    if (auto status = next->initialize(); !status)
    {
        if (auto cleanup = next->abort_probe(); !cleanup)
        {
            return cleanup;
        }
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
