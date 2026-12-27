#pragma once
// The Virtio input event queue's bookkeeping (drivers/input/virtio_input.cpp),
// separate from device access so tests/drivers/virtio_input_queue_tests.cpp
// can drive it on the host.
//
// The device writes one event per posted buffer and needs a free buffer for
// each event it reports; without one, QEMU drops the event. The harvester
// moves every completed event into a staging ring and gives its buffer back
// to the device at once. With an interrupt line the interrupt handler normally
// harvests, so the device's buffers are refilled when the events
// arrive, not when seat0 is next serviced; without a line poll() harvests.
// seat0 consumes the staging ring through poll(). Normal traffic has one
// producer and one consumer. Inserting a loss marker excludes the harvester.

#include <ok/core/types.hpp>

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

// A decoded event in host order.
struct Staged
{
    u16 type, code;
    i32 value;
};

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

    // Deepest backlog seen, and events dropped because the ring was full.
    [[nodiscard]] u32 peak() const
    {
        return peak_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] u32 dropped() const
    {
        return dropped_.load(std::memory_order_relaxed);
    }

    void count_drop(u32 count = 1)
    {
        dropped_.store(dropped_.load(std::memory_order_relaxed) + count, std::memory_order_relaxed);
    }

private:
    Staged events_[Capacity]{};
    std::atomic<u32> head_{0}, tail_{0}, peak_{0}, dropped_{0};
};

// Moves completed events from the used ring into `staging` and reposts their
// buffers to the available ring, up to one ring per lock hold. A buffer is
// always reposted, so the device never runs out; an event that finds the
// staging ring full is dropped and counted (seat0 itself drops beyond its
// own queue). `used` and `available` are the driver's running indices. Notify the
// device for moved descriptors and the seat for added records. `Ring` is
// a split virtqueue (drivers/virtio/transport.hpp's Ring<Size>); `barrier`
// orders the ring accesses as the transport's barrier does.
struct Harvest
{
    usize moved{}, added{};
};

template <u16 Size, typename Ring, usize Capacity, typename Barrier>
Harvest harvest(
    Ring& ring,
    const Event* buffers,
    u16& used,
    u16& available,
    Staging<Capacity>& staging,
    Barrier&& barrier
)
{
    Harvest result{};
    while (result.moved < Size)
    {
        barrier();
        if (little(*reinterpret_cast<volatile u16*>(&ring.used.index)) == used)
        {
            break;
        }
        barrier(); // The used index publishes both the element and its event.
        const auto element = ring.used.ring[used % Size];
        ++used;
        const auto id = static_cast<u16>(little(element.id) % Size);
        const auto& event = buffers[id];
        if (staging.full())
        {
            staging.count_drop();
        }
        else
        {
            ++result.added;
            staging.push({little(event.type), little(event.code), static_cast<i32>(little(event.value))});
        }
        ring.available.ring[available % Size] = little(id);
        barrier();
        *reinterpret_cast<volatile u16*>(&ring.available.index) = little(++available);
        ++result.moved;
    }
    return result;
}
} // namespace os::drivers::input_detail
