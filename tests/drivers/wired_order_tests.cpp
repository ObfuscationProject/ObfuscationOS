#include <ok/arch/dma.hpp>

// Run the production PCI word conversion as a big-endian CPU would.
#pragma push_macro("__BYTE_ORDER__")
#undef __BYTE_ORDER__
#define __BYTE_ORDER__ __ORDER_BIG_ENDIAN__
#include "drivers/virtio/io.hpp"
#pragma pop_macro("__BYTE_ORDER__")
#include "drivers/net/wired/rings.hpp"

#include <cassert>

namespace
{
using namespace os::drivers::wired;
Pool pool{};
std::byte frame[60]{};
constexpr u64 base = 0x1122334455660000;
enum class Phase
{
    initialize,
    tx,
    rx
};
Phase phase;
unsigned step{};

void observe()
{
    if (phase == Phase::tx)
    {
        // First publish the payload and both halves of the address, then OWN.
        assert(pool.output[0][0] == std::byte{1});
        assert(pool.tx[0].words[2] == __builtin_bswap32(static_cast<u32>(base + offsetof(Pool, output))));
        assert(pool.tx[0].words[3] == 0x44332211);
        assert(pool.tx[0].words[0] == (step == 0 ? 0 : 0x3c0000b0));
        ++step;
    }
    if (phase == Phase::rx)
    {
        if (step == 0)
        {
            // The completion flag can arrive before the payload is visible here.
            assert(frame[0] == std::byte{1});
            pool.input[0][0] = std::byte{2};
        }
        else
        {
            assert(frame[0] == std::byte{2});
        }
        assert(pool.rx[0].words[0] == (step == 3 ? 0x00080080 : 0x40000030));
        ++step;
    }
}

struct Doorbell
{
    void kick(u32 tail)
    {
        assert(tail == 1 && step == 2);
    }

    void release(u32 index)
    {
        assert(index == 0 && step == 4);
    }
};
} // namespace

int main()
{
    Rings<Family::rtl8168, observe> ring;
    ring.initialize(pool, base);
    Statistics stats{};
    Doorbell device;
    phase = Phase::tx;
    frame[0] = std::byte{1};
    assert(ring.submit(device, frame));
    phase = Phase::rx;
    step = 0;
    pool.rx[0].words[0] = 0x40000030;
    assert(ring.receive(device, frame, stats).value() == 60);
    phase = Phase::initialize;
    assert(ring.reap(1, stats).value() == 0);
    pool.tx[0].words[0] = 0x30;
    assert(ring.reap(1, stats).value() == 1);
    Rings<Family::igb> advanced;
    advanced.initialize(pool, base);
    phase = Phase::initialize;
    step = 2;
    assert(advanced.submit(device, frame));
    assert(pool.tx[0].words[2] == 0x3c00302b && pool.tx[0].words[3] == 0x00000f00);
    pool.tx[0].words[3] = 0x01000f00;
    assert(advanced.reap(1, stats).value() == 1);
}
