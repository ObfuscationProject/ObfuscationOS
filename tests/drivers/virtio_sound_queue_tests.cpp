#include "drivers/audio/virtio_sound_queue.hpp"

#include <cassert>

using namespace os::drivers::sound;

namespace
{
Buffers dma{};
constexpr u64 base = 0x123456780000ull;

struct Device
{
    Status setup_dma(u16 number, u16 size, u64 desc, u64 available, u64 used)
    {
        assert(number == tx && size == 64 && desc == base + sizeof(Ring) * tx);
        assert(available == desc + 1024 && used == desc + 4096);
        return {};
    }
} bus;

void put(u32 head, u32 bytes = 8)
{
    auto& used = dma.rings[tx].used;
    const u16 index = little(used.index);
    used.ring[index % 64] = {little(head), little(bytes)};
    used.index = little(static_cast<u16>(index + 1));
}

void batch()
{
    SplitQueue q;
    assert(q.setup(bus, tx, dma, base));
    auto& ring = dma.rings[tx];
    q.describe(0, dma.periods[0].stream, 1);
    assert(little(ring.descriptors[0].address) == base + offsetof(Buffers, periods));
    assert(little(ring.available.flags) == 1);
    q.enable_interrupts();
    assert(ring.available.flags == 0);
    for (unsigned i = 0; i < 33000; ++i)
    {
        q.publish(0);
        q.publish(3);
        put(3);
        put(0);
        assert(q.ready() == 2 && q.pending() == 2);
        unsigned calls = 0;
        assert(q.take(8, [&](u16 head) { return head == (calls++ ? 0 : 3); }));
        assert(calls == 2 && !q.pending() && !q.ready());
    }
}

void malformed(u32 first, u32 bytes, u32 second)
{
    dma.rings[tx].used.index = 0;
    SplitQueue q;
    assert(q.setup(bus, tx, dma, base));
    q.publish(0);
    q.publish(3);
    put(first, bytes);
    put(second);
    assert(!q.take(8, [](u16) { return true; }));
}
} // namespace

int main()
{
    batch();
    malformed(0, 8, 0);
    malformed(0, 7, 3);
    malformed(0, 9, 3);
    malformed(0, 8, 1);
    malformed(0, 8, 65539);
    malformed(~u32{}, 8, 3);
    SplitQueue q;
    assert(q.setup(bus, tx, dma, base));
    q.publish(0);
    assert(!q.take(8, [](u16) { return true; }));
    Stream stream{};
    stream.formats = little(u64{1} << 5);
    stream.rates = little(u64{1} << 7);
    stream.minimum = 1;
    stream.maximum = 2;
    assert(stream.supported());
    stream.direction = 1;
    assert(!stream.supported());
    stream.direction = 0;
    stream.maximum = 1;
    assert(!stream.supported());
    stream.maximum = 2;
    stream.formats = 0;
    assert(!stream.supported());
}
