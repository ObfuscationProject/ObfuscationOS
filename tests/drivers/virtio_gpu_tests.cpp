// Drive the real control queue with a transport that withholds one completion.
#include "drivers/virtio/transport.hpp"

#include <cassert>
#include <cstring>

namespace os::drivers::virtio
{
struct TestGpu
{
    inline static bool stall{}, stuck_reset{};
    inline static unsigned submissions{};
    u8 state{};
    Ring<8>* ring{};

    u8 status() const
    {
        return state;
    }

    void status(u8 value)
    {
        if (value || !stuck_reset)
        {
            state = value;
        }
    }

    ok::Status setup(u16, u16, const void* descriptors, const void*, const void*)
    {
        ring = reinterpret_cast<Ring<8>*>(const_cast<void*>(descriptors));
        return ok::Status::success();
    }

    void notify(u16)
    {
        ++submissions;
        if (!stall)
        {
            const u32 answer = little(u32{little(ring->descriptors[1].length) == 408 ? 0x1101u : 0x1100u});
            std::memcpy(reinterpret_cast<void*>(little(ring->descriptors[1].address)), &answer, sizeof(answer));
            ring->used.index = ring->available.index;
        }
    }

    void acknowledge()
    {
    }
};

ok::Status discover(TestGpu&, u32, usize)
{
    return ok::Status::success();
}

ok::Status negotiate(TestGpu&)
{
    return ok::Status::success();
}
} // namespace os::drivers::virtio

namespace ok::arch
{
bool fail_clock{};

Status initialize_clock()
{
    return Status::success();
}

Result<u64> monotonic_nanoseconds()
{
    static u64 ticks{};
    if (fail_clock)
    {
        return Status::io_error("clock");
    }
    return ticks += 3'000'000'000;
}
} // namespace ok::arch

#define Transport TestGpu
#include "drivers/display/virtio_gpu.cpp"
#undef Transport

int main()
{
    using Device = vio::TestGpu;
    assert(gpu.initialize());
    Device::stall = true;
    assert(!gpu.flush(0, 0, 1, 1));
    auto count = Device::submissions;
    auto request = memory_.request;
    memory_.control.used.index = memory_.control.available.index;
    Device::stall = false;
    assert(!gpu.deactivate());
    assert(!gpu.activate() && !gpu.set_mode(1));
    assert(count == Device::submissions && request == memory_.request);
    Device::stuck_reset = true;
    assert(!gpu.reset());
    assert(!gpu.initialize());
    Device::stuck_reset = false;
    assert(gpu.reset() && gpu.initialize());
    ok::arch::fail_clock = true;
    assert(!gpu.activate());
    ok::arch::fail_clock = false;
    assert(!gpu.deactivate());
}
