#pragma once
// The Virtio input event queue's bookkeeping (drivers/input/virtio_input.cpp),
// separate from device access so tests/drivers/virtio_input_queue_tests.cpp
// can drive it on the host.
//
// The device writes one event per posted buffer and needs a free buffer for
// each event it reports; without one, QEMU drops the event. The harvester
// moves every completed event into a staging ring and gives its buffer back
// to the device at once. With an interrupt line the interrupt handler
// refills buffers on arrival. poll() also harvests, in case the device
// completed a buffer without its interrupt being served. seat0 consumes the
// staging ring through poll(). The harvester and poll share a lock so a loss
// can invalidate the entire unread backlog.

#include <ok/display/device.hpp>

#include <atomic>
#include <cstddef>

namespace os::drivers::input_detail
{
using namespace ok;

template <typename T>
constexpr T little(T value)
{
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    if constexpr (sizeof(T) == 2)
    {
        return __builtin_bswap16(value);
    }
    if constexpr (sizeof(T) == 4)
    {
        return __builtin_bswap32(value);
    }
#endif
    return value;
}

// One event as the device writes it (little-endian evdev type/code/value).
struct Event
{
    u16 type, code;
    u32 value;
};

static_assert(sizeof(Event) == 8);

using Staged = display::InputSample;

template <usize Capacity>
class Staging
{
    static_assert(Capacity && (Capacity & (Capacity - 1)) == 0);

public:
    // Producer side (the harvester).
    [[nodiscard]] bool full() const
    {
        return head_.load(std::memory_order_relaxed) - tail_.load(std::memory_order_acquire) == Capacity;
    }

    void push(const Staged& event)
    {
        const u32 head = head_.load(std::memory_order_relaxed);
        events_[head % Capacity] = event;
        head_.store(head + 1, std::memory_order_release);
        const u32 depth = head + 1 - tail_.load(std::memory_order_acquire);
        if (depth > peak_.load(std::memory_order_relaxed))
        {
            peak_.store(depth, std::memory_order_relaxed);
        }
    }

    // Lease boundary, with the producer excluded.
    void discard()
    {
        tail_.store(head_.load(std::memory_order_relaxed), std::memory_order_release);
    }

    // Consumer side (poll).
    [[nodiscard]] bool pop(Staged& out)
    {
        const u32 tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire))
        {
            return false;
        }
        out = events_[tail % Capacity];
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] u32 size() const
    {
        return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire);
    }

    // Deepest backlog seen, and records invalidated by loss.
    [[nodiscard]] u32 peak() const
    {
        return peak_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] u32 dropped() const
    {
        return dropped_.load(std::memory_order_relaxed);
    }

    // Both sides are excluded while the gap replaces the unread backlog.
    void lose_event(u32 count = 1)
    {
        dropped_.store(dropped() + size() + count, std::memory_order_relaxed);
        discard();
    }

    void retire()
    {
        lose_event();
        retired_ = true;
    }

    [[nodiscard]] bool retired() const
    {
        return retired_;
    }

    // The device was reset and has a new queue.
    void restart()
    {
        discard();
        retired_ = false;
    }

private:
    bool retired_{};
    Staged events_[Capacity]{};
    std::atomic<u32> head_{0}, tail_{0}, peak_{0}, dropped_{0};
};

// Buffers given back, and records poll() can now deliver. A loss counts as
// the one record that tells of it: the backlog it replaced is gone.
struct Harvest
{
    usize moved{}, added{};
};

// Moves completed events from the used ring into `staging` and gives their
// buffers back. The reposts are published together, only after validating one
// used snapshot. `used` and `available` are the driver's running indices.
// Notify the device for moved buffers and the seat for added records. `Ring`
// is a split virtqueue (drivers/virtio/transport.hpp's Ring<Size>); `barrier`
// orders the ring accesses as the transport's barrier does.
template <u16 Size, typename Ring, usize Capacity, typename Barrier>
Harvest harvest(
    Ring& ring,
    const Event* buffers,
    u16& used,
    u16& available,
    Staging<Capacity>& staging,
    display::InputOrigin origin,
    Barrier&& barrier
)
{
    if (staging.retired())
    {
        return {};
    }
    barrier();
    const u16 end = little(*reinterpret_cast<volatile u16*>(&ring.used.index));
    const u16 count = static_cast<u16>(end - used);
    if (!count)
    {
        return {};
    }
    const u16 outstanding = static_cast<u16>(available - used);
    if (count > outstanding || outstanding > Size)
    {
        staging.retire();
        return {0, 1};
    }
    // The device publishes the elements and payloads before the index.
    barrier();
    usize added = 0;
    // The backend may have dropped releases after consuming its last buffer.
    const bool exhausted = count == outstanding;
    if (exhausted)
    {
        staging.lose_event(count);
        added = 1;
    }
    bool seen[Size]{};
    for (u16 index = 0; index < count; ++index)
    {
        const auto element = ring.used.ring[used % Size];
        ++used;
        const auto id = little(element.id);
        if (id >= Size || seen[id])
        {
            staging.retire();
            return {0, 1};
        }
        seen[id] = true;
        ring.available.ring[(available + index) % Size] = little(static_cast<u16>(id));
        if (exhausted)
        {
            continue;
        }
        if (little(element.length) != sizeof(Event) || staging.full())
        {
            staging.lose_event();
            added = 1;
        }
        else
        {
            const auto& event = buffers[id];
            staging.push({{little(event.type), little(event.code), static_cast<i32>(little(event.value))}, origin});
            ++added;
        }
    }
    available += count;
    barrier();
    *reinterpret_cast<volatile u16*>(&ring.available.index) = little(available);
    return {count, added};
}
} // namespace os::drivers::input_detail
