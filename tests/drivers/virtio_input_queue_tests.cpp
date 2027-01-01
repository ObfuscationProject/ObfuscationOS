// Hosted tests of the Virtio input event queue bookkeeping
// (drivers/input/virtio_input_queue.hpp), with a model device that takes a
// posted buffer per event and drops events that find none, as QEMU does.
#include "drivers/input/loss.hpp"
#include "drivers/input/virtio_input_queue.hpp"

#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace ok;
using namespace os::drivers::input_detail;

namespace
{
usize checks{};

void check(bool passed, int line)
{
    ++checks;
    if (!passed)
    {
        std::fprintf(stderr, "INPUT_QUEUE_FAIL line=%d check=%zu\n", line, checks);
        std::abort();
    }
}

#define CHECK(x) check((x), __LINE__)

constexpr u16 size = 64;

struct Descriptor
{
    u64 address;
    u32 length;
    u16 flags;
    u16 next;
};

struct UsedElement
{
    u32 id;
    u32 length;
};

struct Ring
{
    Descriptor descriptors[size]{};

    struct
    {
        u16 flags;
        u16 index;
        u16 ring[size];
        u16 used_event;
    } available{};

    struct
    {
        u16 flags;
        u16 index;
        UsedElement ring[size];
        u16 available_event;
    } used{};
};

// The device side: consumes posted buffers in order, writes one event each.
struct Device
{
    Ring ring{};
    Event buffers[size]{};
    u16 taken{0};     // available entries the device consumed
    u16 completed{0}; // used entries it produced
    usize dropped{0};
    u16 driver_used{0}, driver_available{0};

    Device()
    {
        for (u16 index = 0; index < size; ++index)
        {
            ring.available.ring[index] = little(index);
        }
        driver_available = size;
        ring.available.index = little(driver_available);
    }

    void send(u16 type, u16 code, i32 value)
    {
        if (taken == little(ring.available.index))
        {
            ++dropped; // no posted buffer: the event is lost
            return;
        }
        const u16 id = little(ring.available.ring[taken % size]);
        ++taken;
        buffers[id] = {little(type), little(code), little(static_cast<u32>(value))};
        ring.used.ring[completed % size] = {little(u32{id}), little(u32{sizeof(Event)})};
        ++completed;
        ring.used.index = little(completed);
    }

    // The device and the harvester share this thread; the staging ring is
    // the cross-thread part (the last scenario), so a compiler barrier serves.
    template <usize Capacity>
    Harvest harvest(Staging<Capacity>& staging, display::InputOrigin origin = display::InputOrigin::interrupt)
    {
        return os::drivers::input_detail::harvest<size>(
            ring,
            buffers,
            driver_used,
            driver_available,
            staging,
            origin,
            []
            {
                asm volatile("" ::: "memory");
            }
        );
    }
};

// Key event `n` of a sequence: alternating press and release of key codes
// 2..61, then a SYN report, as a keyboard sends them.
void send_key(Device& device, u32 n)
{
    device.send(1, static_cast<u16>(2 + (n / 2) % 60), static_cast<i32>((n + 1) % 2));
    device.send(0, 0, 0);
}

template <usize Capacity>
std::vector<Staged> drain(Staging<Capacity>& staging)
{
    std::vector<Staged> out;
    Staged event{};
    while (staging.pop(event))
    {
        out.push_back(event);
    }
    return out;
}

bool in_order(const std::vector<Staged>& events, u32 keys)
{
    u32 key = 0;
    for (const auto& event : events)
    {
        if (event.record.type == 0)
        {
            continue;
        }
        if (event.record.type != 1 || event.record.code != 2 + (key / 2) % 60
            || event.record.value != static_cast<i32>((key + 1) % 2))
        {
            return false;
        }
        ++key;
    }
    return key == keys;
}
} // namespace

int main()
{
    {
        Device device;
        Staging<2> staging;
        auto check_counts = [&](usize moved, usize added)
        {
            auto result = device.harvest(staging);
            CHECK(result.moved == moved && result.added == added);
        };
        check_counts(0, 0);
        device.send(1, 1, 1);
        check_counts(1, 1);
        send_key(device, 0);
        check_counts(2, 1);
        CHECK(staging.dropped() == 3 && !staging.size());
        send_key(device, 1); // Fits after the loss.
        check_counts(2, 2);
        send_key(device, 2); // Both lost, the second after a fresh gap.
        check_counts(2, 2);
        CHECK(staging.dropped() == 6 && staging.size() == 1);
    }
    {
        Device device;
        Staging<2> staging;
        device.send(1, 29, 1);
        device.harvest(staging);
        device.send(1, 29, 0);
        device.harvest(staging, display::InputOrigin::poll);
        Staged sample{};
        CHECK(staging.pop(sample) && sample.record.value == 1 && sample.origin == display::InputOrigin::interrupt);
        CHECK(staging.pop(sample) && !sample.record.value && sample.origin == display::InputOrigin::poll);
    }
    {
        using enum display::InputOrigin;
        Loss loss;
        Staged samples[5]{};
        loss.note(0, interrupt);
        CHECK(loss.emit(1, {samples, 1}) == 1 && samples[0].origin == interrupt);
        loss.note(1, poll);
        CHECK(loss.emit(2, {samples, 4}) == 4);
        for (unsigned i = 0; i < 4; ++i)
        {
            CHECK(samples[i].origin == interrupt && samples[i].record.type == OK_INPUT_TYPE_KEY);
        }
        CHECK(loss.emit(2, samples) == 5 && samples[0].record.value == 2);
        for (const auto& sample : samples)
        {
            CHECK(sample.origin == poll);
        }
    }
    // The device makes the completion visible first, then its payload.
    {
        Device device;
        Staging<256> staging;
        unsigned fences = 0;
        auto barrier = [&]
        {
            if (++fences == 1)
            {
                device.ring.used.index = little(u16{1});
            }
            if (fences == 2)
            {
                device.ring.used.ring[0] = {little(u32{7}), little(u32{sizeof(Event)})};
                device.buffers[7] = {little(u16{1}), little(u16{30}), little(u32{1})};
            }
        };
        harvest<size>(
            device.ring,
            device.buffers,
            device.driver_used,
            device.driver_available,
            staging,
            display::InputOrigin::poll,
            barrier
        );
        Staged event{};
        CHECK(staging.pop(event) && event.record.type == 1 && event.record.code == 30 && event.record.value == 1);
        CHECK(little(device.ring.available.ring[0]) == 7);
    }
    // A burst of 100 key events (200 records with their SYN reports) with an
    // interrupt per event: every buffer is reposted at once, nothing is lost,
    // the order holds, and seat0 can read them all later.
    {
        Device device;
        Staging<256> staging;
        for (u32 n = 0; n < 100; ++n)
        {
            send_key(device, n);
            device.harvest(staging);
        }
        CHECK(device.dropped == 0 && staging.dropped() == 0 && staging.size() == 200 && staging.peak() == 200);
        CHECK(in_order(drain(staging), 100));
    }
    // The busy reader can leave an entire 180-key burst staged. Keep
    // harvesting in small batches so the device itself never runs dry.
    {
        Device device;
        DeviceStaging staging;
        for (u32 n = 0; n < 180; ++n)
        {
            send_key(device, n);
            if (n % 20 == 19)
            {
                device.harvest(staging);
            }
        }
        CHECK(device.dropped == 0 && staging.dropped() == 0);
        CHECK(staging.size() == 360 && in_order(drain(staging), 180));
    }
    // The old behaviour, harvested only when seat0 is serviced: a burst of
    // more records than the device has buffers loses events at the device.
    {
        Device device;
        Staging<256> staging;
        for (u32 n = 0; n < 100; ++n)
        {
            send_key(device, n);
        }
        CHECK(device.dropped == 200 - size);
        device.harvest(staging);
        CHECK(!staging.size() && staging.dropped() == size);
        send_key(device, 0);
        CHECK(device.harvest(staging).added == 2 && in_order(drain(staging), 1));
    }
    // Interrupts that coalesce: a harvest every 20 records never runs the
    // device dry (64 buffers), and seat0 consuming meanwhile keeps the order.
    {
        Device device;
        Staging<256> staging;
        std::vector<Staged> read;
        for (u32 n = 0; n < 1000; ++n)
        {
            send_key(device, n);
            if (n % 10 == 9)
            {
                device.harvest(staging);
            }
            if (n % 37 == 0)
            {
                for (auto& event : drain(staging))
                {
                    read.push_back(event);
                }
            }
        }
        device.harvest(staging);
        for (auto& event : drain(staging))
        {
            read.push_back(event);
        }
        CHECK(device.dropped == 0 && staging.dropped() == 0 && in_order(read, 1000));
    }
    // An overflow invalidates the unread backlog but still reposts
    // every buffer, so the device is never left without one.
    {
        Device device;
        Staging<256> staging;
        for (u32 n = 0; n < 150; ++n)
        {
            send_key(device, n);
            device.harvest(staging);
        }
        CHECK(device.dropped == 0 && staging.size() == 43 && staging.dropped() == 257);
        CHECK(!staging.retired());
        CHECK(drain(staging).size() == 43);
        send_key(device, 0);
        device.harvest(staging);
        CHECK(device.dropped == 0 && staging.size() == 2);
    }
    // At wrap, the index is visible a barrier before the element and payload.
    {
        Device device;
        Staging<8> staging;
        device.driver_used = 65535;
        device.driver_available = size - 1;
        device.ring.available.index = little(device.driver_available);
        device.ring.used.index = little(u16{65535});
        unsigned fences = 0;
        const auto result = harvest<size>(
            device.ring,
            device.buffers,
            device.driver_used,
            device.driver_available,
            staging,
            display::InputOrigin::poll,
            [&]
            {
                if (++fences == 1)
                {
                    device.ring.used.index = 0;
                }
                else if (fences == 2)
                {
                    device.ring.used.ring[size - 1] = {little(u32{7}), little(u32{8})};
                    device.buffers[7] = {little(u16{1}), little(u16{29}), little(u32{1})};
                }
                else if (fences == 3)
                {
                    CHECK(
                        little(device.ring.available.ring[size - 1]) == 7
                        && little(device.ring.available.index) == size - 1
                    );
                }
            }
        );
        Staged event{};
        CHECK(result.moved == 1 && device.driver_used == 0 && staging.pop(event) && event.record.code == 29);
    }
    for (auto malformed : {UsedElement{65537, 8}, UsedElement{size, 8}, UsedElement{0, 7}, UsedElement{0, 9}})
    {
        Device device;
        Staging<8> staging;
        device.send(1, 29, 0);
        device.ring.used.ring[0] = {little(malformed.id), little(malformed.length)};
        CHECK(device.harvest(staging).added == 1);
        CHECK(device.driver_used == 1 && !staging.size() && staging.dropped() == 1);
        CHECK(device.driver_available == size + (malformed.id < size));
    }
    // Ambiguous ownership retires the queue without returning any credits.
    for (u16 progress : {u16{2}, u16{size + 1}, u16{65535}})
    {
        Device device;
        Staging<8> staging;
        device.send(1, 29, 1);
        device.send(1, 56, 1);
        device.ring.used.ring[1].id = 0;
        device.ring.used.index = little(progress);
        const auto lost = device.harvest(staging);
        CHECK(!lost.moved && lost.added == 1 && staging.retired() && !staging.size());
        const auto dropped = staging.dropped();
        device.ring.used.index = little(u16{1});
        const auto after = device.harvest(staging);
        CHECK(!after.moved && !after.added && device.driver_available == size && staging.dropped() == dropped);
    }
    // A completion arriving after the snapshot waits for another harvest.
    {
        Device device;
        Staging<8> staging;
        device.send(1, 29, 1);
        unsigned fences{};
        CHECK(
            harvest<size>(
                device.ring,
                device.buffers,
                device.driver_used,
                device.driver_available,
                staging,
                display::InputOrigin::poll,
                [&]
                {
                    if (++fences == 2)
                    {
                        device.send(1, 56, 1);
                    }
                }
            ).moved
            == 1
        );
        CHECK(device.harvest(staging).moved == 1 && staging.size() == 2);
    }
    // More than 2^16 events exercise the u16 ring indices.
    {
        Device device;
        Staging<256> staging;
        std::vector<Staged> read;
        read.reserve(140000);
        for (u32 n = 0; n < 70000; ++n)
        {
            send_key(device, n);
            auto result = device.harvest(staging);
            CHECK(result.moved == 2 && result.added == 2);
            if (n % 50 == 49)
            {
                for (auto& event : drain(staging))
                {
                    read.push_back(event);
                }
            }
        }
        for (auto& event : drain(staging))
        {
            read.push_back(event);
        }
        CHECK(device.dropped == 0 && staging.dropped() == 0 && in_order(read, 70000));
    }
    // One producer (the interrupt handler) and one consumer (seat0's poll)
    // on two threads: nothing lost or reordered.
    {
        Device device;
        Staging<256> staging;
        std::atomic<bool> done{false};
        std::vector<Staged> read;
        read.reserve(400000);
        std::thread consumer(
            [&]
            {
                Staged event{};
                while (!done.load(std::memory_order_acquire) || staging.size())
                {
                    if (staging.pop(event))
                    {
                        read.push_back(event);
                    }
                }
            }
        );
        u32 sent = 0;
        for (u32 n = 0; n < 200000; ++n)
        {
            // Keep the device fed: wait while staging is nearly full.
            while (staging.size() > 200)
            {
                std::this_thread::yield();
            }
            send_key(device, n);
            device.harvest(staging);
            ++sent;
        }
        done.store(true, std::memory_order_release);
        consumer.join();
        CHECK(device.dropped == 0 && staging.dropped() == 0 && in_order(read, sent));
    }
    std::printf("virtio input queue: %zu checks passed\n", checks);
    return 0;
}
