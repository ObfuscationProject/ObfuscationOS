#pragma once

// Virtio 1.2, sections 2.7 and 5.14. Only message-based PCM output.
#include <ok/audio/device.hpp>
#include "../virtio/transport.hpp"

namespace os::drivers::sound
{
namespace vio = virtio;
using ok::Status;
using ok::u16;
using ok::u32;
using ok::u64;
using ok::u8;
using ok::usize;
using vio::little;
namespace audio = ok::audio;

constexpr u16 queue_size = 64;
constexpr u16 event_depth = queue_size / 2;
constexpr u16 control_heads = queue_size / 3;
constexpr u16 tx_banks = queue_size / (3 * audio::periods);
static_assert(tx_banks > 1);

enum Queue : u16
{
    control,
    events,
    tx,
    rx,
    queues
};

enum Command : u32
{
    info = 0x100,
    parameters,
    prepare,
    release,
    start,
    stop
};

constexpr u32 success = 0x8000, xrun = 0x1101, xrun_feature = 1u << 4;
constexpr u8 s16 = 5, hz48000 = 7;
constexpr u32 max_streams = 64;

struct Query
{
    u32 code, first, count, size;
};

struct Parameters
{
    u32 code, stream, buffer, period, features;
    u8 channels, format, rate, padding;
};

struct Stream
{
    u32 node, features;
    u64 formats, rates;
    u8 direction, minimum, maximum, padding[5];

    bool valid() const
    {
        return direction <= 1 && minimum && minimum <= maximum && formats && rates;
    }

    bool supported() const
    {
        return direction == 0 && minimum && minimum <= 2 && maximum >= 2 && (little(formats) & (1u << s16))
               && (little(rates) & (1u << hz48000));
    }
};

struct Event
{
    u32 code, data;
};

struct Response
{
    u32 status, latency;
};

struct Period
{
    u32 stream;
    std::byte pcm[audio::period_bytes];
    Response result[tx_banks];
};

static_assert(sizeof(Stream) == 32 && sizeof(Query) == 16 && sizeof(Parameters) == 24);
static_assert(sizeof(Event) == 8 && sizeof(Response) == 8 && sizeof(Period) == 4 + audio::period_bytes + 8 * tx_banks);
static_assert(3 * audio::periods <= queue_size);

using Ring = vio::Ring<queue_size>;

struct Buffers
{
    Ring rings[queues];
    Query query;
    Parameters request;
    u32 status[control_heads];
    Stream streams[max_streams];
    Event event[queue_size];
    Period periods[audio::periods];
};

// Track heads outside DMA memory. Never follow a returned descriptor chain.
class SplitQueue
{
public:
    template <typename Bus>
    Status setup(Bus& bus, Queue number, Buffers& buffers, u64 base)
    {
        control_ = number == control;
        base_ = base;
        cpu_ = reinterpret_cast<ok::uptr>(&buffers);
        ring_ = &buffers.rings[number];
        ring_->available.flags = little(u16{1});
        return bus.setup_dma(
            number,
            queue_size,
            address(ring_->descriptors),
            address(&ring_->available),
            address(&ring_->used)
        );
    }

    template <typename T>
    void describe(u16 index, T& object, u16 flags, u32 bytes = sizeof(T))
    {
        ring_->descriptors[index] = {
            little(address(&object)),
            little(bytes),
            little(flags),
            little(static_cast<u16>(flags & vio::descriptor_next ? index + 1 : 0))
        };
    }

    void publish(u16 head)
    {
        owned_[head] = true;
        ring_->available.ring[available_ % queue_size] = little(head);
        vio::barrier();
        ring_->available.index = little(++available_);
        vio::barrier();
    }

    [[nodiscard]] u16 pending() const
    {
        return static_cast<u16>(available_ - used_);
    }

    [[nodiscard]] u16 ready() const
    {
        const volatile auto& used = ring_->used;
        const u16 count = static_cast<u16>(little(used.index) - used_);
        if (count)
        {
            vio::barrier();
        }
        return count;
    }

    // A replacement can complete ahead of the last old head.
    [[nodiscard]] bool exhausted_before(u16 replacement) const
    {
        const u16 count = ready();
        if (count != pending() - 1)
        {
            return count >= pending();
        }
        for (u16 i = 0; i < count; ++i)
        {
            if (little(ring_->used.ring[(used_ + i) % queue_size].id) == replacement)
            {
                return false;
            }
        }
        return true;
    }

    // Consume one snapshot so a device cannot prolong the pass by refilling it.
    template <typename Consume>
    bool take(u32 bytes, Consume consume)
    {
        const auto count = ready();
        if (count > pending())
        {
            return false;
        }
        for (u16 i = 0; i < count; ++i)
        {
            const auto& entry = ring_->used.ring[used_ % queue_size];
            const auto head = little(entry.id);
            // Some control devices count only the status descriptor in used.len.
            const auto length = little(entry.length);
            if (head >= queue_size || !owned_[head] || length > bytes || length < (control_ ? sizeof(u32) : bytes))
            {
                return false;
            }
            owned_[head] = false;
            ++used_;
            if (!consume(static_cast<u16>(head)))
            {
                return false;
            }
        }
        return true;
    }

    void enable_interrupts()
    {
        ring_->available.flags = 0;
        vio::barrier();
    }

private:
    u64 address(const void* object) const
    {
        return base_ + (reinterpret_cast<ok::uptr>(object) - cpu_);
    }

    u64 base_{};
    ok::uptr cpu_{};
    Ring* ring_{};
    u16 available_{}, used_{};
    bool control_{};
    bool owned_[queue_size]{};
};
} // namespace os::drivers::sound
